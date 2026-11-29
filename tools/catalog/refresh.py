"""Inspect reviewed GitHub release assets and publish the static v1 catalog."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from fnmatch import fnmatchcase
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
import threading
import zipfile
import zlib

from tools.catalog import eligibility, schema_validator
from tools.catalog.github_api import (
    ASSET_HOSTS, CHUNK_SIZE, MAX_ARTIFACT_BYTES, Asset, GitHubClient, GitHubError,
    Release, Repository, require_https_host,
)

MAX_DIGESTLESS_REVALIDATE_SECONDS = 86400
MAX_ZIP_ENTRIES = 512
MAX_ZIP_BYTES = 512 * 1024 * 1024
MAX_MANIFEST_BYTES = 1024 * 1024
KAIHEN_SLUG = "ouncebrew/kaihen"
KAIHEN_REPO_ID = 1456836355
CORE_COMPONENTS = {"ro/main", "hen/main", "game/main"}
HEX_SHA256 = re.compile(r"[0-9a-fA-F]{64}")


class InvalidArtifact(ValueError):
    pass


def canonical_hash(value) -> str:
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def timestamp(now: datetime) -> str:
    return now.strftime("%Y-%m-%dT%H:%M:%SZ")


def upstream_sha256(asset: Asset) -> str:
    if not asset.digest:
        return ""
    algorithm, _, digest = asset.digest.partition(":")
    if algorithm != "sha256" or not HEX_SHA256.fullmatch(digest):
        raise InvalidArtifact("invalid upstream SHA-256")
    return digest.lower()


def verify_repo(repo: Repository | GitHubError, slug: str, repo_id: int) -> Repository:
    if isinstance(repo, GitHubError):
        raise repo
    if repo.database_id != repo_id or repo.full_name.lower() != slug.lower():
        raise InvalidArtifact(f"reviewed identity mismatch (upstream {repo.full_name}, ID {repo.database_id})")
    if repo.disabled:
        raise InvalidArtifact("repository is disabled")
    return repo


def eligible_releases(repo: Repository, channel: str):
    for release in repo.releases:
        if not release.draft and release.published_at and (channel != "stable" or not release.prerelease):
            yield release


def select_asset(release: Release, override: dict) -> Asset | None:
    suffix = ".zip" if override.get("install_type") == "single_nro_zip" else ".nro"
    pattern = override.get("asset_glob")
    assets = [asset for asset in release.assets
              if asset.name.lower().endswith(suffix)
              and (pattern is None or fnmatchcase(asset.name, pattern))]
    if len(assets) > 1:
        raise InvalidArtifact(f"ambiguous {suffix} assets")
    return assets[0] if assets else None


def checksum_assets(release: Release, asset: Asset) -> list[Asset]:
    release_names = {item.name.lower() for item in release.assets}
    matches = []
    for item in release.assets:
        name = item.name.lower()
        if name == "sha256sums" or (name.endswith(".sha256")
                                  and (name == asset.name.lower() + ".sha256"
                                       or name[:-7] not in release_names)):
            matches.append(item)
    return sorted(matches, key=lambda item: item.id)


def manifest_hashes(text: str, manifest: Asset, asset: Asset) -> set[str]:
    hashes = set()
    for line in text.splitlines():
        line = line.strip()
        gnu = re.fullmatch(r"([a-fA-F0-9]{64})\s+\*?(.+)", line)
        bsd = re.fullmatch(r"SHA256\s*\((.+)\)\s*=\s*([a-fA-F0-9]{64})", line)
        if gnu and gnu[2].removeprefix("./") == asset.name:
            hashes.add(gnu[1].lower())
        elif bsd and bsd[1].removeprefix("./") == asset.name:
            hashes.add(bsd[2].lower())
        elif manifest.name.lower() == asset.name.lower() + ".sha256" and HEX_SHA256.fullmatch(line):
            hashes.add(line.lower())
    if manifest.name.lower() == asset.name.lower() + ".sha256" and not hashes:
        raise InvalidArtifact("asset checksum file has no valid SHA-256")
    return hashes


def verified_download(client: GitHubClient, asset: Asset, path: Path, expected: set[str],
                      *, manifest: bool = False) -> tuple[int, str]:
    limit = MAX_MANIFEST_BYTES if manifest else MAX_ARTIFACT_BYTES
    if not 0 < asset.size <= limit:
        raise InvalidArtifact("asset size is outside the allowed range")
    size, digest = client.download(asset.download_url, path, asset.size, manifest=manifest)
    if size != asset.size:
        raise GitHubError("downloaded size differs from release metadata", transient=True)
    if expected and expected != {digest}:
        raise InvalidArtifact("downloaded SHA-256 conflicts with upstream checksum")
    return size, digest


def member_hash(archive: zipfile.ZipFile, info: zipfile.ZipInfo, output=None) -> str:
    digest = hashlib.sha256()
    size = 0
    with archive.open(info) as member:
        while chunk := member.read(CHUNK_SIZE):
            size += len(chunk)
            if size > info.file_size or size > MAX_ZIP_BYTES:
                raise InvalidArtifact("ZIP member exceeds its allowed size")
            digest.update(chunk)
            if output is not None:
                output.write(chunk)
    if size != info.file_size:
        raise InvalidArtifact("incomplete ZIP member")
    return digest.hexdigest()


def regular_zip_members(archive: zipfile.ZipFile) -> dict[str, zipfile.ZipInfo]:
    entries = archive.infolist()
    if len(entries) > MAX_ZIP_ENTRIES or sum(info.file_size for info in entries) > MAX_ZIP_BYTES:
        raise InvalidArtifact("ZIP exceeds entry count or uncompressed size limit")
    seen = set()
    files = {}
    for info in entries:
        raw_path = info.orig_filename
        path = raw_path.removesuffix("/")
        mode = stat.S_IFMT(info.external_attr >> 16)
        if (info.flag_bits & 1 or mode not in (0, stat.S_IFREG, stat.S_IFDIR)
                or any(part in ("", ".", "..") for part in path.split("/"))
                or any(char in "\\:" or ord(char) < 32 or ord(char) == 127 for char in path)
                or path.casefold() in seen):
            raise InvalidArtifact("ZIP contains an unsafe or colliding path or entry")
        seen.add(path.casefold())
        if not info.is_dir() and mode != stat.S_IFDIR:
            files[path] = info
    return files


def extract_nro(path: Path, member: str, destination: Path) -> tuple[int, str]:
    with zipfile.ZipFile(path) as archive:
        files = regular_zip_members(archive)
        if member not in files:
            raise InvalidArtifact("configured NRO member is missing")
        for extra in files.keys() - {member}:
            name = extra.rsplit("/", 1)[-1].lower()
            if not re.fullmatch(r"(readme|licen[cs]e|copying|changelog|notice)(\.(md|txt))?", name):
                raise InvalidArtifact("single-NRO ZIP contains additional payload files")
        info = files[member]
        with destination.open("wb") as output:
            digest = member_hash(archive, info, output)
        return info.file_size, digest


def fingerprint_zip(path: Path) -> dict:
    with zipfile.ZipFile(path) as archive:
        members = regular_zip_members(archive)
        paths = [info.filename for info in archive.infolist()]
        roots = {name.split("/", 1)[0] for name in paths}
        if len(roots) == 1:
            root = next(iter(roots))
            if root not in members and root not in {"sdcard", "ro", "hen", "game", "programs"}:
                members = {name.split("/", 1)[1]: info for name, info in members.items()}
                paths = [name.removeprefix(f"{root}/") for name in paths]

        prefixed = any(name.startswith("sdcard/") for name in paths)
        if prefixed:
            members = {name.removeprefix("sdcard/"): info for name, info in members.items()
                       if name.startswith("sdcard/")}
            expected_core = {f"kaihen/bin/{path}" for path in CORE_COMPONENTS}
        else:
            expected_core = set(CORE_COMPONENTS)

        missing_core = sorted(expected_core - members.keys())
        if missing_core:
            raise InvalidArtifact(f"kaiHEN ZIP missing required core runtime components: {', '.join(missing_core)}")
        required = {name: member_hash(archive, members[name]) for name in sorted(expected_core)}
        optional = {"hbmenu.nro": member_hash(archive, members["hbmenu.nro"])} if "hbmenu.nro" in members else {}
        return {"layout": "sdcard_prefixed" if prefixed else "flat_legacy",
                "required_files": required, "optional_files": optional}


class Inspector:
    def __init__(self, client: GitHubClient, binary: Path, cache: dict, directory: Path, now: datetime,
                 *, cache_path: Path | None = None):
        self.client = client
        self.binary = binary.resolve()
        self.cache = cache
        self.cache_path = cache_path
        self.directory = directory
        self.now = now
        self._lock = threading.Lock()
        self._scratch_seq = 0
        version = subprocess.run([self.binary, "--version"], check=True, capture_output=True, timeout=10)
        self.parser_version = json.loads(version.stdout)["parser_version"]

    def _scratch_dir(self) -> Path:
        with self._lock:
            self._scratch_seq += 1
            scratch = self.directory / f"work-{self._scratch_seq}"
        scratch.mkdir(parents=True, exist_ok=True)
        return scratch

    def _cached(self, cache: dict, key: str, digest: str):
        item = cache.get(key)
        if item is None:
            return None
        if digest:
            return item
        age = self.now - datetime.fromisoformat(item["verified_at"].replace("Z", "+00:00"))
        if 0 <= age.total_seconds() < MAX_DIGESTLESS_REVALIDATE_SECONDS:
            return item
        return None

    def inspect_asset(self, repo_id: int, release: Release, asset: Asset, override: dict) -> dict:
        upstream = upstream_sha256(asset)
        require_https_host(asset.download_url, ASSET_HOSTS)
        key = canonical_hash([repo_id, release.id, asset.id, asset.name, asset.size,
                              asset.updated_at, upstream, self.parser_version, canonical_hash(override)])
        manifests = checksum_assets(release, asset)
        manifest_key = [[item.id, item.name, item.size, item.updated_at, upstream_sha256(item)]
                        for item in manifests]
        with self._lock:
            cache = self.cache.setdefault("inspections", {})
            cached = self._cached(cache, key, upstream)

        expected = {upstream} if upstream else set()
        if cached is not None and cached.get("manifests") == manifest_key and all(item[-1] for item in manifest_key):
            return cached["value"]
        scratch = self._scratch_dir()
        try:
            for index, manifest in enumerate(manifests):
                digest = upstream_sha256(manifest)
                manifest_path = scratch / f"checksums-{index}"
                verified_download(self.client, manifest, manifest_path, {digest} if digest else set(), manifest=True)
                expected.update(manifest_hashes(manifest_path.read_text(encoding="utf-8-sig"), manifest, asset))
            if len(expected) > 1 or (expected and cached is not None and expected != {cached["value"]["sha256"]}):
                raise InvalidArtifact("conflicting upstream checksums")
            if cached is not None:
                with self._lock:
                    cached["manifests"] = manifest_key
                    cached["value"]["upstream_digest_verified"] = bool(expected)
                return cached["value"]

            member = override.get("zip_nro_member")
            path = scratch / ("asset.zip" if member else "asset.nro")
            _, sha256 = verified_download(self.client, asset, path, expected)
            inspection = {"sha256": sha256, "upstream_digest_verified": bool(expected)}
            size, nro_digest = asset.size, sha256
            if member:
                nro_path = scratch / "member.nro"
                size, nro_digest = extract_nro(path, member, nro_path)
                path = nro_path
                inspection["zip_nro"] = {"member_path": member, "size": size, "sha256": nro_digest}

            result = subprocess.run([self.binary, path], capture_output=True, timeout=30)
            meta = json.loads(result.stdout)
            if (result.returncode or not all(meta[field] is True for field in ("valid_nro", "valid_aset", "valid_nacp"))
                    or meta["platform"] != "switch2" or not meta["display_version"].strip()
                    or meta["file_size"] != size or meta["sha256"] != nro_digest
                    or meta["parser_version"] != self.parser_version):
                raise InvalidArtifact(f"NRO failed Switch 2 inspection ({meta['platform']}, {meta['error_code']})")
            inspection["metadata"] = meta
            with self._lock:
                cache[key] = {"verified_at": timestamp(self.now), "value": inspection, "manifests": manifest_key}
                if self.cache_path is not None:
                    write_json_atomic(self.cache_path, self.cache)
            return inspection
        finally:
            for item in scratch.glob("*"):
                item.unlink(missing_ok=True)
            scratch.rmdir()

    def fingerprint(self, release: Release, asset: Asset) -> dict:
        upstream = upstream_sha256(asset)
        require_https_host(asset.download_url, ASSET_HOSTS)
        key = canonical_hash([release.id, asset.id, upstream])
        cache = self.cache.setdefault("kaihen", {})
        cached = self._cached(cache, key, upstream)
        if cached is None:
            path = self.directory / "kaihen.zip"
            verified_download(self.client, asset, path, {upstream} if upstream else set())
            cached = {"verified_at": timestamp(self.now), "value": fingerprint_zip(path)}
            cache[key] = cached
        return {"tag": release.tag, "published_at": release.published_at, **cached["value"]}


def package_record(source: dict, override: dict, release: Release, asset: Asset,
                   inspector: Inspector) -> dict:
    install_type = override.get("install_type", "nro")
    member = override.get("zip_nro_member", "")
    filename = (member or asset.name).rsplit("/", 1)[-1]
    target = override.get("default_target_rel", f"switch/{filename[:-4]}.nro")
    ok, reason = eligibility.check_repo_and_asset_eligibility(
        source["repo_slug"], asset.name, target, member,
    )
    if not ok:
        raise InvalidArtifact(reason)
    inspection = inspector.inspect_asset(source["github_repo_id"], release, asset, override)
    meta = inspection["metadata"]
    record = {key: source[key] for key in ("package_id", "github_repo_id", "repo_slug", "canonical_repo_url")}
    record.update({key: meta[key] for key in ("title", "author", "normalized_title", "normalized_author",
                                             "nacp_lang_slot", "platform", "oun0_version", "abi_revision")})
    record.update(nacp_version=meta["display_version"], release_id=release.id, release_tag=release.tag,
                  release_title=release.title, published_at=release.published_at,
                  channel=override.get("channel", "stable"), install_type=install_type,
                  default_target_rel=target, last_verified_at=timestamp(inspector.now),
                  asset={"id": asset.id, "name": asset.name, "size": asset.size,
                         "download_url": asset.download_url, "updated_at": asset.updated_at,
                         "sha256": inspection["sha256"],
                         "upstream_digest_verified": inspection["upstream_digest_verified"]})
    if member:
        record["zip_nro"] = inspection["zip_nro"]
    if "identity_aliases" in override:
        record["identity_aliases"] = override["identity_aliases"]
    return record


def report(label: str, error) -> None:
    print(f"{label}: {error}", file=sys.stderr)


ARTIFACT_ERRORS = (InvalidArtifact, zipfile.BadZipFile, NotImplementedError, UnicodeError,
                   zlib.error, EOFError)


def refresh_package(source: dict, override: dict, repo: Repository | GitHubError,
                    previous: dict | None, inspector: Inspector) -> dict | None:
    slug = source["repo_slug"]
    channel = override.get("channel", "stable")
    install_type = override.get("install_type", "nro")
    try:
        if install_type == "managed_resource_zip" or (
            (install_type == "single_nro_zip") != bool(override.get("zip_nro_member"))
        ):
            raise InvalidArtifact("unsupported or incomplete install contract")
        repo = verify_repo(repo, slug, source["github_repo_id"])
        for release in eligible_releases(repo, channel):
            try:
                asset = select_asset(release, override)
                if asset is not None:
                    record = package_record(source, override, release, asset, inspector)
                    require_valid(schema_validator.validate_catalog(catalog_document(inspector.now, [record], [])))
                    return record
            except GitHubError as exc:
                if exc.transient:
                    raise
                report(f"{slug} {release.tag}", exc)
            except ARTIFACT_ERRORS as exc:
                report(f"{slug} {release.tag}", exc)
            if channel != "stable":
                break
        report(slug, "no eligible release")
    except InvalidArtifact as exc:
        report(slug, exc)
    except GitHubError as exc:
        report(slug, exc)
        if exc.transient and previous is not None and (
            previous["github_repo_id"] == source["github_repo_id"]
            and previous["repo_slug"].lower() == slug.lower()
        ):
            return previous
    return None


def refresh_kaihen(repo: Repository | GitHubError, previous: list, inspector: Inspector) -> list:
    try:
        repo = verify_repo(repo, KAIHEN_SLUG, KAIHEN_REPO_ID)
    except (GitHubError, InvalidArtifact) as exc:
        report(KAIHEN_SLUG, exc)
        return previous if isinstance(exc, GitHubError) and exc.transient else []

    fingerprints = []
    old = {(entry["tag"], entry["published_at"]): entry for entry in previous}
    examined = 0
    for release in eligible_releases(repo, "prerelease"):
        try:
            asset = select_asset(release, {"install_type": "single_nro_zip", "asset_glob": "kaiHEN-*.zip"})
            if asset is not None:
                examined += 1
                fingerprints.append(inspector.fingerprint(release, asset))
        except GitHubError as exc:
            report(f"{KAIHEN_SLUG} {release.tag}", exc)
            old_fingerprint = old.get((release.tag, release.published_at))
            if exc.transient and old_fingerprint is not None:
                fingerprints.append(old_fingerprint)
        except ARTIFACT_ERRORS as exc:
            report(f"{KAIHEN_SLUG} {release.tag}", exc)
        if examined == 6:
            break
    return fingerprints


def require_valid(errors: list[str]) -> None:
    if errors:
        raise InvalidArtifact("\n".join(errors))


def catalog_document(now: datetime, packages: list, fingerprints: list) -> dict:
    return {"schema_version": 1, "generated_at": timestamp(now), "packages": packages,
            "kaihen": {"repo_slug": KAIHEN_SLUG, "github_repo_id": KAIHEN_REPO_ID,
                       "canonical_repo_url": f"https://github.com/{KAIHEN_SLUG}", "releases": fingerprints}}


def refresh(sources: dict, rules: dict, previous: dict, inspector: Inspector, *, workers: int = 1) -> dict:
    overrides = rules["overrides"]
    approved = []
    for source in sources["sources"]:
        slug = source["repo_slug"].lower()
        override = {**overrides.get(slug, {}), **overrides.get(source["package_id"], {})}
        if slug not in rules.get("excluded_repos", {}) and not override.get("excluded", False):
            approved.append((source, override))
    slugs = list(dict.fromkeys(source["repo_slug"] for source, _ in approved))
    repos = inspector.client.repositories([*slugs, KAIHEN_SLUG])
    previous_packages = {record["package_id"]: record for record in previous.get("packages", [])}

    def inspect_one(item: tuple[dict, dict]) -> dict | None:
        source, override = item
        return refresh_package(source, override, repos[source["repo_slug"]],
                               previous_packages.get(source["package_id"]), inspector)

    if workers > 1 and len(approved) > 1:
        with ThreadPoolExecutor(max_workers=min(workers, len(approved))) as pool:
            results = list(pool.map(inspect_one, approved))
    else:
        results = [inspect_one(item) for item in approved]
    packages = [record for record in results if record is not None]
    previous_kaihen = previous.get("kaihen", {})
    fingerprints = refresh_kaihen(
        repos[KAIHEN_SLUG],
        previous_kaihen.get("releases", []) if previous_kaihen.get("github_repo_id") == KAIHEN_REPO_ID else [],
        inspector,
    )
    catalog = catalog_document(inspector.now, packages, fingerprints)
    require_valid(schema_validator.validate_catalog(catalog))
    return catalog


def read_json(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def write_json_atomic(path: Path, obj: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as output:
        temp_path = Path(output.name)
        try:
            json.dump(obj, output, sort_keys=True, indent=2)
            output.write("\n")
            output.close()
            os.replace(temp_path, path)
        finally:
            temp_path.unlink(missing_ok=True)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sources", type=Path, default=Path("catalog/sources.json"))
    parser.add_argument("--overrides", type=Path, default=Path("catalog/overrides.json"))
    parser.add_argument("--previous-catalog", type=Path)
    parser.add_argument("--cache-file", type=Path, default=Path("build-host/catalog-inspection.json"))
    parser.add_argument("--nro-inspect-bin", type=Path, default=Path("build-host/nro-inspect"))
    parser.add_argument("--output", type=Path, default=Path("catalog/v1/catalog.json"))
    parser.add_argument("--workers", type=int, default=6)
    parser.add_argument("--use-gh-auth", action="store_true")
    args = parser.parse_args(argv)

    cache: dict | None = None
    try:
        inputs = {args.sources.resolve(), args.overrides.resolve()}
        outputs = {args.cache_file.resolve(), args.output.resolve()}
        if inputs & outputs or len(outputs) != 2:
            raise InvalidArtifact("catalog output and cache must be separate from each other and the review inputs")
        if args.workers < 1:
            raise InvalidArtifact("--workers must be >= 1")
        sources, rules = read_json(args.sources), read_json(args.overrides)
        require_valid(schema_validator.validate_sources(sources))
        require_valid(schema_validator.validate_overrides(rules, {item["package_id"] for item in sources["sources"]}))
        previous = read_json(args.previous_catalog) if args.previous_catalog else {}
        if args.previous_catalog:
            require_valid(schema_validator.validate_catalog(previous))
        cache = read_json(args.cache_file) if args.cache_file.exists() else {}
        token = os.environ.get("GITHUB_TOKEN")
        if not token and args.use_gh_auth:
            token = subprocess.run(["gh", "auth", "token"], check=True, capture_output=True,
                                   text=True, timeout=10).stdout.strip()
        client = GitHubClient(token, cache.setdefault("rest", {}))
        with tempfile.TemporaryDirectory(prefix="catalog-refresh-") as directory:
            inspector = Inspector(client, args.nro_inspect_bin, cache, Path(directory), datetime.now(timezone.utc),
                                  cache_path=args.cache_file)
            catalog = refresh(sources, rules, previous, inspector, workers=args.workers)
        write_json_atomic(args.output, catalog)
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        report("catalog refresh failed", exc)
        return 1
    finally:
        if cache is not None:
            try:
                write_json_atomic(args.cache_file, cache)
            except OSError:
                pass

    print(f"{len(catalog['packages'])} packages, {len(catalog['kaihen']['releases'])} kaiHEN fingerprints, "
          f"{client.binary_downloads} binary downloads, {client.manifest_downloads} checksum downloads")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
