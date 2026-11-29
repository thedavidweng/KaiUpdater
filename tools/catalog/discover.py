"""Track A source discovery and trust-boundary audit.

External community lists such as ouncebrew/hblist are untrusted discovery
feeds, never trusted registries. This module proposes additions and rename
updates for catalog/sources.json. It never silently adopts a replacement
github_repo_id and never merges its own proposals.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Protocol
from urllib.parse import unquote, urlsplit

from tools.catalog.eligibility import check_repo_and_asset_eligibility
from tools.catalog.schema_validator import PACKAGE_ID, validate_overrides, validate_sources

DEFAULT_FEED_URL = "https://raw.githubusercontent.com/ouncebrew/hblist/main/docs/index.md"
GITHUB_API = "https://api.github.com"
MAX_DOWNLOAD_BYTES = 64 * 1024 * 1024
REQUEST_TIMEOUT_SECONDS = 30.0
USER_AGENT = "KaiUpdater-catalog-discovery"

_SLUG_CHARS = re.compile(r"[^a-z0-9._-]+")
_GITHUB_HOSTS = frozenset({"github.com", "www.github.com"})
_DIRECT_ASSET_SUFFIXES = (".nro", ".zip")
_PLUGIN_ENTRY_TYPES = frozenset({"plugin"})

# Header cells the hblist table uses, mapped to feed field names.
_HEADER_ALIASES = {
    "name": "name",
    "open source": "url",
    "url": "url",
    "repository": "url",
    "repo": "url",
    "download": "download_type",
    "download type": "download_type",
    "category": "category",
    "author": "author",
    "type": "entry_type",
    "entry type": "entry_type",
}


class DiscoveryError(Exception):
    """A discovery run cannot produce a trustworthy report."""


@dataclass(frozen=True)
class GithubRef:
    owner: str
    repo: str

    @property
    def repo_slug(self) -> str:
        return f"{self.owner}/{self.repo}"

    @property
    def canonical_repo_url(self) -> str:
        return f"https://github.com/{self.owner}/{self.repo}"


@dataclass(frozen=True)
class FeedEntry:
    name: str
    url: str
    download_type: str
    category: str
    author: str
    entry_type: str
    ref: GithubRef | None
    skip_reason: str


@dataclass(frozen=True)
class RepoMetadata:
    github_repo_id: int
    full_name: str
    html_url: str
    archived: bool
    disabled: bool


@dataclass(frozen=True)
class ReleaseAsset:
    name: str
    download_url: str
    size: int
    content_type: str = ""


@dataclass(frozen=True)
class ReleaseSummary:
    release_id: int
    tag: str
    draft: bool
    prerelease: bool
    assets: tuple[ReleaseAsset, ...]


@dataclass
class DiscoveryReport:
    proposed_additions: list[dict[str, Any]] = field(default_factory=list)
    proposed_renames: list[dict[str, Any]] = field(default_factory=list)
    trust_alerts: list[dict[str, Any]] = field(default_factory=list)
    manual_override_candidates: list[dict[str, Any]] = field(default_factory=list)
    skipped: list[dict[str, Any]] = field(default_factory=list)
    skipped_non_github: list[dict[str, Any]] = field(default_factory=list)
    warnings: list[dict[str, Any]] = field(default_factory=list)

    def to_dict(self) -> dict[str, Any]:
        return {
            "proposed_additions": self.proposed_additions,
            "proposed_renames": self.proposed_renames,
            "trust_alerts": self.trust_alerts,
            "manual_override_candidates": self.manual_override_candidates,
            "skipped": self.skipped,
            "skipped_non_github": self.skipped_non_github,
            "warnings": self.warnings,
        }


class RepoMetadataProvider(Protocol):
    """Injectable GitHub view used by the auditor.

    Production uses GitHubHttpProvider. Tests pass a fake so discovery never
    needs the network.
    """

    def repo_by_slug(self, owner: str, repo: str) -> RepoMetadata | None:
        """Metadata for owner/repo, or None when the slug is missing or inaccessible."""

    def repo_by_id(self, github_repo_id: int) -> RepoMetadata | None:
        """Metadata for an immutable repository id, or None when inaccessible."""

    def releases(self, owner: str, repo: str) -> list[ReleaseSummary]:
        """Up to five newest releases, drafts included so the caller can skip them."""

    def download(self, url: str, dest: Path, limit: int) -> None:
        """Write at most `limit` bytes of a release asset to dest."""


def normalize_github_url(raw_url: str) -> GithubRef | None:
    """Reduce a GitHub repository URL to (owner, repo), or None when it is not one.

    Accepts https://github.com/owner/repo with a trailing slash, a .git suffix,
    and a /releases... or /tree/... tail. Rejects other hosts, non-HTTPS URLs,
    and slugs that are not a single owner/repo pair.
    """
    if not isinstance(raw_url, str):
        return None
    text = raw_url.strip()
    if not text:
        return None
    split = urlsplit(text)
    if split.scheme.lower() != "https" or split.username or split.password:
        return None
    host = split.hostname or ""
    if host.lower() not in _GITHUB_HOSTS:
        return None
    parts = [unquote(part) for part in split.path.split("/") if part]
    if len(parts) < 2:
        return None
    owner, repo = parts[0], parts[1]
    if repo.endswith(".git"):
        repo = repo[: -len(".git")]
    ref = GithubRef(owner, repo)
    if not _slug_ok(ref.repo_slug):
        return None
    return ref


def _slug_ok(slug: str) -> bool:
    from tools.catalog.schema_validator import REPO_SLUG

    return REPO_SLUG.fullmatch(slug) is not None


def parse_feed_markdown(markdown: str) -> list[FeedEntry]:
    """Extract hblist-style Markdown table rows.

    A row is a candidate only when its cells include a GitHub repository URL.
    Non-GitHub links and malformed slugs are returned with skip_reason set so
    the caller can record them under skipped_non_github.
    """
    entries: list[FeedEntry] = []
    headers: list[str] | None = None
    for raw_line in markdown.splitlines():
        line = raw_line.strip()
        if not line.startswith("|"):
            headers = None
            continue
        cells = _split_row(line)
        if not cells or _is_separator(cells):
            continue
        if headers is None:
            headers = [_header_key(cell) for cell in cells]
            continue
        if len(cells) < len(headers):
            cells = cells + [""] * (len(headers) - len(cells))
        fields = {headers[index]: cells[index].strip() for index in range(len(headers))}
        url = _first_link(fields.get("url", "")) or fields.get("url", "")
        ref = normalize_github_url(url)
        skip = ""
        if url and ref is None:
            skip = "non-github or malformed repository URL"
        entries.append(
            FeedEntry(
                name=_strip_markup(fields.get("name", "")),
                url=url,
                download_type=_strip_markup(fields.get("download_type", "")),
                category=_strip_markup(fields.get("category", "")),
                author=_strip_markup(fields.get("author", "")),
                entry_type=_strip_markup(fields.get("entry_type", "")),
                ref=ref,
                skip_reason=skip,
            )
        )
    return entries


def _split_row(line: str) -> list[str]:
    text = line.strip()
    if text.startswith("|"):
        text = text[1:]
    if text.endswith("|"):
        text = text[:-1]
    return [cell.strip() for cell in text.split("|")]


def _is_separator(cells: list[str]) -> bool:
    return all(re.fullmatch(r":?-{3,}:?", cell.replace(" ", "")) is not None for cell in cells if cell)


def _header_key(cell: str) -> str:
    label = re.sub(r"\s+", " ", _strip_markup(cell)).strip().lower()
    return _HEADER_ALIASES.get(label, label)


def _first_link(cell: str) -> str:
    match = re.search(r"\[[^\]]*\]\(([^)]+)\)", cell)
    if match is None:
        return ""
    return match.group(1).strip()


def _strip_markup(value: str) -> str:
    text = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", value)
    return re.sub(r"\s+", " ", text).strip()


def package_id_for(name: str, repo: str, taken: set[str]) -> str:
    """Deterministic lowercase package id, disambiguated on collision."""
    base = _SLUG_CHARS.sub("-", name.lower()).strip("-._")
    base = re.sub(r"-{2,}", "-", base)
    if not base or PACKAGE_ID.fullmatch(base[:64]) is None:
        base = _SLUG_CHARS.sub("-", repo.lower()).strip("-._")
        base = re.sub(r"-{2,}", "-", base)
    base = base[:64]
    if not base or PACKAGE_ID.fullmatch(base) is None:
        base = "package"
    candidate = base
    suffix = 2
    while candidate in taken or PACKAGE_ID.fullmatch(candidate) is None:
        tail = f"-{suffix}"
        candidate = base[: 64 - len(tail)] + tail
        suffix += 1
    return candidate


class GitHubHttpProvider:
    """GitHub REST metadata with a bounded timeout and rate-limit awareness.

    Uses GITHUB_TOKEN when the environment provides one. A 403 or 429 with a
    rate-limit header, or an exhausted remaining budget, aborts the run instead
    of treating a throttled repository as missing.
    """

    def __init__(self, token: str = "", timeout: float = REQUEST_TIMEOUT_SECONDS) -> None:
        self._token = token
        self._timeout = timeout

    def repo_by_slug(self, owner: str, repo: str) -> RepoMetadata | None:
        payload = self._get_json(f"/repos/{owner}/{repo}", missing_ok=True)
        if payload is None:
            return None
        return _metadata_from_payload(payload)

    def repo_by_id(self, github_repo_id: int) -> RepoMetadata | None:
        payload = self._get_json(f"/repositories/{github_repo_id}", missing_ok=True)
        if payload is None:
            return None
        return _metadata_from_payload(payload)

    def releases(self, owner: str, repo: str) -> list[ReleaseSummary]:
        payload = self._get_json(f"/repos/{owner}/{repo}/releases?per_page=5", missing_ok=True)
        if not isinstance(payload, list):
            return []
        summaries: list[ReleaseSummary] = []
        for item in payload:
            if not isinstance(item, dict):
                continue
            assets: list[ReleaseAsset] = []
            raw_assets = item.get("assets")
            if isinstance(raw_assets, list):
                for asset in raw_assets:
                    if not isinstance(asset, dict):
                        continue
                    name = asset.get("name")
                    url = asset.get("browser_download_url")
                    size = asset.get("size")
                    if not isinstance(name, str) or not isinstance(url, str):
                        continue
                    if not isinstance(size, int) or isinstance(size, bool):
                        size = 0
                    content_type = asset.get("content_type")
                    assets.append(
                        ReleaseAsset(
                            name=name,
                            download_url=url,
                            size=size,
                            content_type=content_type if isinstance(content_type, str) else "",
                        )
                    )
            release_id = item.get("id")
            tag = item.get("tag_name")
            summaries.append(
                ReleaseSummary(
                    release_id=release_id if isinstance(release_id, int) and not isinstance(release_id, bool) else 0,
                    tag=tag if isinstance(tag, str) else "",
                    draft=bool(item.get("draft")),
                    prerelease=bool(item.get("prerelease")),
                    assets=tuple(assets),
                )
            )
        return summaries

    def zip_members(self, asset: ReleaseAsset) -> list[str] | None:
        with tempfile.TemporaryDirectory(prefix="kaiupdater-zip-") as directory:
            dest = Path(directory) / "asset.zip"
            try:
                self.download(asset.download_url, dest, MAX_DOWNLOAD_BYTES)
            except DiscoveryError:
                return None
            return _zip_member_names(dest)

    def download(self, url: str, dest: Path, limit: int) -> None:
        split = urlsplit(url)
        if split.scheme.lower() != "https":
            raise DiscoveryError(f"refusing non-HTTPS asset URL: {url}")
        request = urllib.request.Request(url, headers=self._headers(accept="application/octet-stream"))
        try:
            with urllib.request.urlopen(request, timeout=self._timeout) as response:
                _note_rate_limit(response.headers)
                _write_bounded(response, dest, limit, url)
        except urllib.error.HTTPError as exc:
            _note_rate_limit(exc.headers)
            raise DiscoveryError(f"asset download failed ({exc.code}): {url}") from exc
        except urllib.error.URLError as exc:
            raise DiscoveryError(f"asset download failed: {url}") from exc

    def _get_json(self, path: str, missing_ok: bool) -> Any:
        request = urllib.request.Request(GITHUB_API + path, headers=self._headers())
        try:
            with urllib.request.urlopen(request, timeout=self._timeout) as response:
                _note_rate_limit(response.headers)
                body = response.read()
        except urllib.error.HTTPError as exc:
            _note_rate_limit(exc.headers)
            if missing_ok and exc.code in (404, 451):
                return None
            if exc.code in (403, 429):
                raise DiscoveryError(f"GitHub API rate limited or forbidden for {path} ({exc.code})") from exc
            raise DiscoveryError(f"GitHub API request failed for {path} ({exc.code})") from exc
        except urllib.error.URLError as exc:
            raise DiscoveryError(f"GitHub API request failed for {path}") from exc
        try:
            return json.loads(body.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise DiscoveryError(f"GitHub API returned invalid JSON for {path}") from exc

    def _headers(self, accept: str = "application/vnd.github+json") -> dict[str, str]:
        headers = {
            "Accept": accept,
            "User-Agent": USER_AGENT,
            "X-GitHub-Api-Version": "2022-11-28",
        }
        if self._token:
            headers["Authorization"] = f"Bearer {self._token}"
        return headers


def _metadata_from_payload(payload: Any) -> RepoMetadata | None:
    if not isinstance(payload, dict):
        return None
    repo_id = payload.get("id")
    full_name = payload.get("full_name")
    html_url = payload.get("html_url")
    if not isinstance(repo_id, int) or isinstance(repo_id, bool) or repo_id < 1:
        return None
    if not isinstance(full_name, str) or not isinstance(html_url, str):
        return None
    return RepoMetadata(
        github_repo_id=repo_id,
        full_name=full_name,
        html_url=html_url,
        archived=bool(payload.get("archived")),
        disabled=bool(payload.get("disabled")),
    )


def _write_bounded(response: Any, dest: Path, limit: int, url: str) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    remaining = limit
    with dest.open("wb") as handle:
        while remaining > 0:
            chunk = response.read(min(64 * 1024, remaining))
            if not chunk:
                break
            handle.write(chunk)
            remaining -= len(chunk)
        extra = response.read(1)
    if extra:
        raise DiscoveryError(f"asset exceeded {limit} bytes: {url}")


def _zip_member_names(path: Path) -> list[str] | None:
    try:
        with zipfile.ZipFile(path) as handle:
            return [info.filename for info in handle.infolist() if not info.is_dir()]
    except (zipfile.BadZipFile, OSError):
        return None


def _note_rate_limit(headers: Any) -> None:
    if headers is None:
        return
    remaining = headers.get("X-RateLimit-Remaining") if hasattr(headers, "get") else None
    if remaining is None:
        return
    try:
        left = int(remaining)
    except (TypeError, ValueError):
        return
    if left <= 0:
        raise DiscoveryError("GitHub API rate limit exhausted")


def load_sources(path: Path) -> dict[str, Any]:
    document = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(document, dict) or not isinstance(document.get("sources"), list):
        raise DiscoveryError(f"{path} is not a source registry")
    return document


def load_overrides(path: Path) -> dict[str, Any]:
    document = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(document, dict):
        raise DiscoveryError(f"{path} is not an override document")
    return document


def excluded_slugs(overrides: dict[str, Any]) -> dict[str, str]:
    """Lowercase slugs refused by excluded_repos or overrides.excluded = true."""
    found: dict[str, str] = {}
    excluded = overrides.get("excluded_repos")
    if isinstance(excluded, dict):
        for key, value in excluded.items():
            if not isinstance(key, str):
                continue
            reason = ""
            if isinstance(value, dict) and isinstance(value.get("reason"), str):
                reason = value["reason"]
            found[key.lower()] = reason or "listed in excluded_repos"
    packages = overrides.get("overrides")
    if isinstance(packages, dict):
        for key, value in packages.items():
            if not isinstance(value, dict) or value.get("excluded") is not True:
                continue
            if not isinstance(key, str) or "/" not in key:
                continue
            reason = value.get("exclusion_reason")
            found[key.lower()] = reason if isinstance(reason, str) and reason else "excluded override"
    return found


def reconcile_pr_state(
    *,
    main_sources: dict[str, Any],
    main_overrides: dict[str, Any],
    base_sources: dict[str, Any],
    base_overrides: dict[str, Any],
    pr_sources: dict[str, Any],
    pr_overrides: dict[str, Any],
) -> tuple[dict[str, Any], dict[str, Any]]:
    """Reconcile an open Track A review branch onto main without losing human edits.

    Human edits on the open PR branch (customized package_id/notes in sources.json,
    overrides or rejections in overrides.json, or removals) carry forward while
    concurrent approvals and rejections merged to main take effect cleanly.
    """
    merged_overrides: dict[str, Any] = {"schema_version": main_overrides.get("schema_version", 1)}
    for section in ("overrides", "excluded_repos"):
        base_map = dict(base_overrides.get(section) or {})
        main_map = dict(main_overrides.get(section) or {})
        pr_map = dict(pr_overrides.get(section) or {})
        out_map = {key: json.loads(json.dumps(val)) for key, val in main_map.items()}
        for key, pr_val in pr_map.items():
            if pr_val != base_map.get(key) and main_map.get(key) == base_map.get(key):
                out_map[key] = json.loads(json.dumps(pr_val))
        for key in base_map:
            if key not in pr_map and key in out_map and main_map.get(key) == base_map.get(key):
                del out_map[key]
        if section in main_overrides or section in pr_overrides or out_map:
            merged_overrides[section] = dict(sorted(out_map.items()))

    def by_repo_id(doc: dict[str, Any]) -> dict[int, dict[str, Any]]:
        result: dict[int, dict[str, Any]] = {}
        for item in doc.get("sources", []):
            if isinstance(item, dict) and isinstance(item.get("github_repo_id"), int):
                result[item["github_repo_id"]] = item
        return result

    base_by_id = by_repo_id(base_sources)
    main_by_id = by_repo_id(main_sources)
    pr_by_id = by_repo_id(pr_sources)
    blocked = excluded_slugs(merged_overrides)

    reconciled_entries: list[dict[str, Any]] = []
    taken_ids: set[str] = set()
    known_slugs: set[str] = set()

    for main_item in main_sources.get("sources", []):
        if not isinstance(main_item, dict) or not isinstance(main_item.get("github_repo_id"), int):
            continue
        rid = main_item["github_repo_id"]
        if rid in base_by_id and rid not in pr_by_id and main_item == base_by_id[rid]:
            continue
        chosen = dict(main_item)
        if rid in pr_by_id and pr_by_id[rid] != base_by_id.get(rid) and main_item == base_by_id.get(rid):
            chosen = dict(pr_by_id[rid])
        slug = str(chosen.get("repo_slug", ""))
        if slug.lower() in blocked:
            continue
        pkg_id = str(chosen.get("package_id", ""))
        if pkg_id in taken_ids:
            pkg_id = package_id_for(pkg_id, slug.partition("/")[2] or pkg_id, taken_ids)
            chosen["package_id"] = pkg_id
        taken_ids.add(pkg_id)
        known_slugs.add(slug.lower())
        reconciled_entries.append(chosen)

    for rid, pr_item in pr_by_id.items():
        if rid in base_by_id or rid in main_by_id:
            continue
        slug = str(pr_item.get("repo_slug", ""))
        if slug.lower() in blocked or slug.lower() in known_slugs:
            continue
        chosen = dict(pr_item)
        pkg_id = str(chosen.get("package_id", ""))
        if pkg_id in taken_ids or PACKAGE_ID.fullmatch(pkg_id) is None:
            pkg_id = package_id_for(pkg_id or slug, slug.partition("/")[2] or "package", taken_ids)
            chosen["package_id"] = pkg_id
        taken_ids.add(pkg_id)
        known_slugs.add(slug.lower())
        reconciled_entries.append(chosen)

    reconciled_entries.sort(key=lambda item: item.get("package_id", ""))
    merged_sources = {
        "schema_version": main_sources.get("schema_version", 1),
        "sources": reconciled_entries,
    }
    return merged_sources, merged_overrides


def discover(
    *,
    sources: dict[str, Any],
    overrides: dict[str, Any],
    markdown: str,
    provider: RepoMetadataProvider,
    nro_inspect_bin: Path | None = None,
    now: datetime | None = None,
    base_sources: dict[str, Any] | None = None,
) -> tuple[dict[str, Any], DiscoveryReport]:
    """Audit the existing registry and propose eligible new sources.

    Returns the updated source document (additions and reviewed renames applied)
    and the structured report. github_repo_id is never overwritten on mismatch.
    When `base_sources` (main) is provided, report.proposed_additions and
    report.proposed_renames reflect cumulative net proposals against `base_sources`.
    """
    report = DiscoveryReport()
    stamp = (now or datetime.now(timezone.utc)).strftime("%Y-%m-%dT%H:%M:%SZ")
    blocked = excluded_slugs(overrides)
    entries = [
        entry
        for entry in sources.get("sources", [])
        if not (
            isinstance(entry, dict)
            and isinstance(entry.get("repo_slug"), str)
            and entry["repo_slug"].lower() in blocked
        )
    ]
    updated: list[dict[str, Any]] = []

    for entry in entries:
        if not isinstance(entry, dict):
            updated.append(entry)
            continue
        audited = _audit_existing(entry, provider, report)
        if isinstance(audited.get("repo_slug"), str) and audited["repo_slug"].lower() in blocked:
            continue
        updated.append(audited)

    known_ids = {
        item["github_repo_id"]
        for item in updated
        if isinstance(item, dict) and isinstance(item.get("github_repo_id"), int)
    }
    known_slugs = {
        item["repo_slug"].lower()
        for item in updated
        if isinstance(item, dict) and isinstance(item.get("repo_slug"), str)
    }
    taken_ids = {
        item["package_id"]
        for item in updated
        if isinstance(item, dict) and isinstance(item.get("package_id"), str)
    }

    for feed in parse_feed_markdown(markdown):
        _consider_feed(
            feed,
            provider,
            nro_inspect_bin,
            blocked,
            known_ids,
            known_slugs,
            taken_ids,
            stamp,
            report,
        )

    additions = list(report.proposed_additions)
    merged = [item for item in updated if isinstance(item, dict)]
    merged.extend(additions)
    merged.sort(key=lambda item: item.get("package_id", ""))
    document = {"schema_version": sources.get("schema_version", 1), "sources": merged}
    errors = validate_sources(document)
    if errors:
        raise DiscoveryError("proposed sources.json failed validation: " + "; ".join(errors))

    if base_sources is not None:
        base_by_id = {
            item["github_repo_id"]: item
            for item in base_sources.get("sources", [])
            if isinstance(item, dict) and isinstance(item.get("github_repo_id"), int)
        }
        report.proposed_additions = [
            dict(item) for item in merged if item["github_repo_id"] not in base_by_id
        ]
        report.proposed_renames = [
            {
                "package_id": item["package_id"],
                "github_repo_id": item["github_repo_id"],
                "from_repo_slug": base_by_id[item["github_repo_id"]]["repo_slug"],
                "to_repo_slug": item["repo_slug"],
                "to_canonical_repo_url": item["canonical_repo_url"],
                "kind": "repo_renamed_or_transferred",
                "review": "human review required; do not auto-merge",
            }
            for item in merged
            if item["github_repo_id"] in base_by_id
            and item["repo_slug"].lower() != str(base_by_id[item["github_repo_id"]].get("repo_slug", "")).lower()
        ]
    return document, report


def _audit_existing(
    entry: dict[str, Any],
    provider: RepoMetadataProvider,
    report: DiscoveryReport,
) -> dict[str, Any]:
    slug = entry.get("repo_slug")
    repo_id = entry.get("github_repo_id")
    if not isinstance(slug, str) or not isinstance(repo_id, int):
        report.warnings.append({"package_id": entry.get("package_id"), "reason": "source entry is missing identity"})
        return entry
    owner, _, repo = slug.partition("/")
    by_slug = provider.repo_by_slug(owner, repo)
    by_id = provider.repo_by_id(repo_id)

    if by_slug is not None and by_slug.github_repo_id != repo_id:
        report.trust_alerts.append(
            {
                "severity": "high",
                "kind": "repo_id_mismatch",
                "package_id": entry.get("package_id"),
                "repo_slug": slug,
                "expected_github_repo_id": repo_id,
                "observed_github_repo_id": by_slug.github_repo_id,
                "observed_full_name": by_slug.full_name,
                "action": "refused to adopt the new github_repo_id; maintainer investigation required",
            }
        )

    if by_id is not None and by_id.github_repo_id == repo_id and by_id.full_name.lower() != slug.lower():
        new_ref = normalize_github_url(by_id.html_url) or _ref_from_full_name(by_id.full_name)
        if new_ref is not None:
            renamed = dict(entry)
            renamed["repo_slug"] = new_ref.repo_slug
            renamed["canonical_repo_url"] = new_ref.canonical_repo_url
            report.proposed_renames.append(
                {
                    "package_id": entry.get("package_id"),
                    "github_repo_id": repo_id,
                    "from_repo_slug": slug,
                    "to_repo_slug": new_ref.repo_slug,
                    "to_canonical_repo_url": new_ref.canonical_repo_url,
                    "kind": "repo_renamed_or_transferred",
                    "review": "human review required; do not auto-merge",
                }
            )
            entry = renamed
            slug = new_ref.repo_slug

    current = by_id if by_id is not None and by_id.github_repo_id == repo_id else None
    if current is None and (by_slug is None or by_slug.github_repo_id != repo_id):
        report.warnings.append(
            {
                "package_id": entry.get("package_id"),
                "repo_slug": slug,
                "github_repo_id": repo_id,
                "reason": "repository is missing or inaccessible; source kept for human review",
            }
        )
    elif current is not None and (current.archived or current.disabled):
        state = "archived" if current.archived else "disabled"
        report.warnings.append(
            {
                "package_id": entry.get("package_id"),
                "repo_slug": slug,
                "github_repo_id": repo_id,
                "reason": f"repository is {state}; source kept for human review",
            }
        )
    return entry


def _ref_from_full_name(full_name: str) -> GithubRef | None:
    owner, sep, repo = full_name.partition("/")
    if not sep:
        return None
    ref = GithubRef(owner, repo)
    if not _slug_ok(ref.repo_slug):
        return None
    return ref


def _consider_feed(
    feed: FeedEntry,
    provider: RepoMetadataProvider,
    nro_inspect_bin: Path | None,
    blocked: dict[str, str],
    known_ids: set[int],
    known_slugs: set[str],
    taken_ids: set[str],
    stamp: str,
    report: DiscoveryReport,
) -> None:
    if feed.ref is None:
        if feed.url or feed.skip_reason:
            report.skipped_non_github.append(
                {"name": feed.name, "url": feed.url, "reason": feed.skip_reason or "not a GitHub repository"}
            )
        return

    slug = feed.ref.repo_slug
    if feed.entry_type.lower() in _PLUGIN_ENTRY_TYPES:
        report.skipped.append({"name": feed.name, "repo_slug": slug, "reason": "entry_type is Plugin"})
        return

    ok, reason = check_repo_and_asset_eligibility(slug)
    if not ok:
        report.skipped.append({"name": feed.name, "repo_slug": slug, "reason": reason})
        return

    if slug.lower() in blocked:
        report.skipped.append({"name": feed.name, "repo_slug": slug, "reason": blocked[slug.lower()]})
        return

    if slug.lower() in known_slugs:
        return

    metadata = provider.repo_by_slug(feed.ref.owner, feed.ref.repo)
    if metadata is None:
        report.warnings.append({"name": feed.name, "repo_slug": slug, "reason": "repository metadata unavailable"})
        return
    if metadata.github_repo_id in known_ids:
        return
    if metadata.archived or metadata.disabled:
        state = "archived" if metadata.archived else "disabled"
        report.skipped.append({"name": feed.name, "repo_slug": slug, "reason": f"repository is {state}"})
        return

    releases = [item for item in provider.releases(feed.ref.owner, feed.ref.repo) if not item.draft]
    if not releases:
        report.skipped.append({"name": feed.name, "repo_slug": slug, "reason": "no non-draft releases"})
        return

    assets = [asset for release in releases for asset in release.assets]
    eligible = [asset for asset in assets if _asset_eligible(asset)]
    if not eligible:
        report.skipped.append(
            {"name": feed.name, "repo_slug": slug, "reason": "no eligible .nro or .zip release assets"}
        )
        return

    direct, uncertain = _partition_assets(provider, eligible)
    if uncertain and not direct:
        report.manual_override_candidates.append(
            {
                "name": feed.name,
                "repo_slug": slug,
                "github_repo_id": metadata.github_repo_id,
                "category": feed.category,
                "author": feed.author,
                "reason": "needs_manual_override_review",
                "assets": [asset.name for asset in uncertain],
            }
        )
        return
    if not direct:
        report.skipped.append(
            {"name": feed.name, "repo_slug": slug, "reason": "no direct .nro or single-nro zip asset"}
        )
        return

    chosen = direct[0]
    if nro_inspect_bin is not None:
        inspected = _inspect_asset(provider, nro_inspect_bin, chosen)
        if inspected is not True:
            report.skipped.append(
                {
                    "name": feed.name,
                    "repo_slug": slug,
                    "reason": "nro-inspect did not confirm a Switch 2 NRO" if inspected is False else str(inspected),
                }
            )
            return

    package_id = package_id_for(feed.name, feed.ref.repo, taken_ids)
    taken_ids.add(package_id)
    known_ids.add(metadata.github_repo_id)
    known_slugs.add(slug.lower())
    canonical = normalize_github_url(metadata.html_url)
    entry = {
        "package_id": package_id,
        "github_repo_id": metadata.github_repo_id,
        "repo_slug": canonical.repo_slug if canonical is not None else slug,
        "canonical_repo_url": canonical.canonical_repo_url if canonical is not None else feed.ref.canonical_repo_url,
        "added_at": stamp,
        "notes": f"Discovered from hblist as {feed.name}. Human review required.",
    }
    report.proposed_additions.append(entry)


def _asset_eligible(asset: ReleaseAsset) -> bool:
    lower = asset.name.lower()
    if not lower.endswith(_DIRECT_ASSET_SUFFIXES):
        return False
    ok, _reason = check_repo_and_asset_eligibility("example/example", asset_name=asset.name)
    return ok


def _partition_assets(
    provider: RepoMetadataProvider,
    assets: list[ReleaseAsset],
) -> tuple[list[ReleaseAsset], list[ReleaseAsset]]:
    """Split assets into direct packages and ones that need a reviewed override.

    A direct package is a `.nro`, or a `.zip` whose members are exactly one
    `.nro`. Anything else (RetroArch-style resource trees, or a zip we cannot
    open) is a manual override candidate rather than an automatic source.
    """
    direct: list[ReleaseAsset] = []
    uncertain: list[ReleaseAsset] = []
    for asset in assets:
        kind = _zip_kind(provider, asset)
        if kind == "direct":
            direct.append(asset)
        elif kind == "uncertain":
            uncertain.append(asset)
    return direct, uncertain


def _zip_kind(provider: RepoMetadataProvider, asset: ReleaseAsset) -> str:
    lower = asset.name.lower()
    if lower.endswith(".nro"):
        return "direct"
    if not lower.endswith(".zip"):
        return "ineligible"
    listing = getattr(provider, "zip_members", None)  # optional; GitHubHttpProvider and tests supply it
    if not callable(listing):
        # Without a member listing, a zip is not assumed to be a single NRO.
        return "uncertain"
    names = listing(asset)
    if names is None:
        return "uncertain"
    classified = classify_zip_names(names)
    if classified == "single_nro":
        return "direct"
    if classified == "resource_tree":
        return "uncertain"
    return "ineligible"


def classify_zip_names(names: list[str]) -> str:
    """Return 'single_nro', 'resource_tree', or 'ineligible' for archive member names."""
    nro_members = [name for name in names if name.lower().endswith(".nro") and not name.endswith("/")]
    extra = [name for name in names if name not in nro_members and name not in ("",) and not name.endswith("/")]
    if len(nro_members) == 1 and not extra:
        ok, _reason = check_repo_and_asset_eligibility("example/example", member_path=nro_members[0])
        if ok:
            return "single_nro"
        return "ineligible"
    if nro_members and extra:
        return "resource_tree"
    if len(nro_members) > 1:
        return "resource_tree"
    return "ineligible"


def _inspect_asset(provider: RepoMetadataProvider, binary: Path, asset: ReleaseAsset) -> bool | str:
    with tempfile.TemporaryDirectory(prefix="kaiupdater-discover-") as directory:
        dest = Path(directory) / "asset"
        try:
            provider.download(asset.download_url, dest, MAX_DOWNLOAD_BYTES)
        except DiscoveryError as exc:
            return str(exc)
        target = dest
        if asset.name.lower().endswith(".zip"):
            extracted = _extract_single_nro(dest, Path(directory))
            if extracted is None:
                return "zip is not a single-nro package"
            target = extracted
        return _nro_is_switch2(binary, target)


def _extract_single_nro(archive: Path, directory: Path) -> Path | None:
    try:
        with zipfile.ZipFile(archive) as handle:
            names = [info.filename for info in handle.infolist() if not info.is_dir()]
            if classify_zip_names(names) != "single_nro":
                return None
            member = next(name for name in names if name.lower().endswith(".nro"))
            destination = directory / "member.nro"
            with handle.open(member) as source, destination.open("wb") as output:
                output.write(source.read())
            return destination
    except (zipfile.BadZipFile, OSError):
        return None


def _nro_is_switch2(binary: Path, path: Path) -> bool:
    try:
        completed = subprocess.run(
            [str(binary), str(path)],
            check=False,
            capture_output=True,
            text=True,
            timeout=30,
        )
    except (OSError, subprocess.TimeoutExpired):
        return False
    if completed.returncode != 0:
        return False
    try:
        payload = json.loads(completed.stdout)
    except json.JSONDecodeError:
        return False
    return payload.get("valid_nro") is True and payload.get("platform") == "switch2"


def render_markdown(report: DiscoveryReport) -> str:
    """PR body. Human review is mandatory; this text must never be treated as approval."""
    sections = [
        "# Catalog discovery report",
        "",
        "Human review and merge are mandatory. "
        "A pull request opened with GITHUB_TOKEN does not auto-merge, and this workflow never merges itself.",
        "",
        "## Proposed Additions",
        _bullet_or_none(
            report.proposed_additions,
            lambda item: f"`{item['package_id']}` from `{item['repo_slug']}` (github_repo_id `{item['github_repo_id']}`)",
        ),
        "## Transfers/Renames",
        _bullet_or_none(
            report.proposed_renames,
            lambda item: (
                f"`{item['package_id']}` `{item['from_repo_slug']}` -> `{item['to_repo_slug']}` "
                f"(same github_repo_id `{item['github_repo_id']}`; human review required, not auto-merged)"
            ),
        ),
        "## High-Severity Trust Alerts",
        _bullet_or_none(
            report.trust_alerts,
            lambda item: (
                f"`{item['kind']}` for `{item.get('repo_slug')}`: "
                f"expected github_repo_id `{item.get('expected_github_repo_id')}`, "
                f"observed `{item.get('observed_github_repo_id')}` ({item.get('observed_full_name')}). "
                f"{item.get('action')}"
            ),
        ),
        "## Manual Override Candidates",
        _bullet_or_none(
            report.manual_override_candidates,
            lambda item: f"`{item['repo_slug']}` needs_manual_override_review ({', '.join(item.get('assets', []))})",
        ),
        "## Skipped Ineligible Feeds",
        _bullet_or_none(
            report.skipped + report.skipped_non_github,
            lambda item: f"{item.get('name') or item.get('repo_slug')}: {item.get('reason')}",
        ),
    ]
    if report.warnings:
        sections.extend(
            [
                "## Warnings",
                _bullet_or_none(
                    report.warnings,
                    lambda item: f"{item.get('repo_slug') or item.get('package_id')}: {item.get('reason')}",
                ),
            ]
        )
    return "\n".join(sections).rstrip() + "\n"


def _bullet_or_none(items: list[dict[str, Any]], render: Any) -> str:
    if not items:
        return "None.\n"
    return "\n".join(f"- {render(item)}" for item in items) + "\n"


def write_sources(path: Path, document: dict[str, Any]) -> None:
    path.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")


def write_overrides(path: Path, document: dict[str, Any]) -> None:
    path.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Discover Track A catalog sources and audit repository identity")
    parser.add_argument("--sources", type=Path, default=Path("catalog/sources.json"))
    parser.add_argument("--overrides", type=Path, default=Path("catalog/overrides.json"))
    parser.add_argument("--pr-base-sources", type=Path)
    parser.add_argument("--pr-sources", type=Path)
    parser.add_argument("--pr-base-overrides", type=Path)
    parser.add_argument("--pr-overrides", type=Path)
    parser.add_argument("--input-markdown", type=Path)
    parser.add_argument("--feed-url", default=DEFAULT_FEED_URL)
    parser.add_argument("--nro-inspect-bin", type=Path)
    parser.add_argument("--write-sources", type=Path)
    parser.add_argument("--write-overrides", type=Path)
    parser.add_argument("--report-markdown", type=Path)
    parser.add_argument("--report-json", type=Path)
    parser.add_argument("--offline", action="store_true", help="read only --input-markdown; do not fetch the feed")
    parser.add_argument("--token", default="", help="GitHub token (default: GITHUB_TOKEN)")
    args = parser.parse_args(argv)

    if args.offline and args.input_markdown is None:
        parser.error("--offline requires --input-markdown")
    pr_flags = [args.pr_base_sources, args.pr_sources, args.pr_base_overrides, args.pr_overrides]
    if any(flag is not None for flag in pr_flags) and not all(flag is not None for flag in pr_flags):
        parser.error("--pr-base-sources, --pr-sources, --pr-base-overrides, and --pr-overrides must be used together")

    try:
        main_sources = load_sources(args.sources)
        main_overrides = load_overrides(args.overrides)
        base_for_report: dict[str, Any] | None = None
        if args.pr_sources is not None:
            sources, overrides = reconcile_pr_state(
                main_sources=main_sources,
                main_overrides=main_overrides,
                base_sources=load_sources(args.pr_base_sources),
                base_overrides=load_overrides(args.pr_base_overrides),
                pr_sources=load_sources(args.pr_sources),
                pr_overrides=load_overrides(args.pr_overrides),
            )
            base_for_report = main_sources
        else:
            sources = main_sources
            overrides = main_overrides
        markdown = _read_markdown(args)
        token = args.token or _env_token()
        provider: RepoMetadataProvider = GitHubHttpProvider(token=token)
        document, report = discover(
            sources=sources,
            overrides=overrides,
            markdown=markdown,
            provider=provider,
            nro_inspect_bin=args.nro_inspect_bin,
            base_sources=base_for_report,
        )
        known_ids = {item["package_id"] for item in document["sources"]}
        override_errors = validate_overrides(overrides, known_package_ids=known_ids if known_ids else None)
        if override_errors:
            raise DiscoveryError("reconciled overrides.json failed validation: " + "; ".join(override_errors))
    except DiscoveryError as exc:
        print(str(exc), file=sys.stderr)
        return 1

    body = render_markdown(report)
    payload = report.to_dict()
    if args.write_sources is not None:
        write_sources(args.write_sources, document)
    if args.write_overrides is not None:
        write_overrides(args.write_overrides, overrides)
    if args.report_markdown is not None:
        args.report_markdown.write_text(body, encoding="utf-8")
    if args.report_json is not None:
        args.report_json.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    if args.report_markdown is None and args.report_json is None:
        sys.stdout.write(body)
    return 0


def _read_markdown(args: argparse.Namespace) -> str:
    if args.input_markdown is not None:
        return args.input_markdown.read_text(encoding="utf-8")
    if args.offline:
        raise DiscoveryError("--offline requires --input-markdown")
    request = urllib.request.Request(args.feed_url, headers={"User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(request, timeout=REQUEST_TIMEOUT_SECONDS) as response:
            return response.read().decode("utf-8")
    except (urllib.error.URLError, UnicodeDecodeError) as exc:
        raise DiscoveryError(f"failed to fetch discovery feed: {args.feed_url}") from exc


def _env_token() -> str:
    import os

    return os.environ.get("GITHUB_TOKEN", "")


if __name__ == "__main__":
    raise SystemExit(main())
