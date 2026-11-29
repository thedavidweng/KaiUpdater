"""Offline refresh tests with GitHub fixtures and the real host NRO inspector."""

from contextlib import redirect_stderr
from dataclasses import replace
from datetime import datetime, timedelta, timezone
import hashlib
import io
import json
from pathlib import Path
import stat
import struct
import tempfile
import unittest
from unittest.mock import Mock
from urllib.error import HTTPError
from urllib.request import Request
import zipfile

from test_nro_inspect import synthetic_nro
from tools.catalog.github_api import (
    API, ASSET_HOSTS, AllowedRedirects, Asset, GitHubClient, GitHubError, Release,
    Repository, decode_asset_id,
)
from tools.catalog.refresh import (
    Inspector, KAIHEN_REPO_ID, KAIHEN_SLUG, catalog_document, refresh,
)

NOW = datetime(2026, 11, 28, 21, 0, tzinfo=timezone.utc)
PUBLISHED = "2026-11-28T12:00:00Z"
SLUG = "Example/Example"
GITHUB_URL = f"https://github.com/{SLUG}"
SOURCE = {"package_id": "example", "github_repo_id": 42, "repo_slug": SLUG,
          "canonical_repo_url": GITHUB_URL, "added_at": PUBLISHED}
SOURCES = {"schema_version": 1, "sources": [SOURCE]}
KAIHEN = Repository(KAIHEN_REPO_ID, KAIHEN_SLUG, f"https://github.com/{KAIHEN_SLUG}", False, False, [])
MEMBER = "switch/example.nro"
ZIP_OVERRIDE = {"install_type": "single_nro_zip", "zip_nro_member": MEMBER,
                "default_target_rel": MEMBER}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def artifact(name, data, *, asset_id=10, digest=True):
    return Asset(asset_id, name, len(data), f"sha256:{sha(data)}" if digest else None,
                 f"{GITHUB_URL}/releases/download/v1/{name}", PUBLISHED)


def release(*assets, release_id=8, tag="v1", draft=False, prerelease=False):
    return Release(release_id, tag, tag, draft, prerelease, PUBLISHED, list(assets))


def repo(*releases):
    return Repository(42, SLUG, GITHUB_URL, False, False, list(releases))


def zip_bytes(entries):
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, data in entries:
            archive.writestr(name, data)
    return buffer.getvalue()


class Response(io.BytesIO):
    def __init__(self, body, headers=None):
        super().__init__(body)
        self.headers = headers or {}


class GitHubTests(unittest.TestCase):
    def test_decodes_live_graphql_id_to_rest_asset_id(self):
        # KaiLocale v0.1.1 KaiLocale.nro from GraphQL and REST /releases, 2026-11-28.
        self.assertEqual(decode_asset_id("RA_kwDOV7BeiM4vHqTf", 1471176328), 790537439)
        with self.assertRaises(ValueError):
            decode_asset_id("RA_kwDOV7BeiM4vHqTf", 42)
        with self.assertRaises(ValueError):
            decode_asset_id("RA_kwA", 1471176328)

    def test_batched_graphql_paginates_assets_and_releases_and_falls_back_per_repo(self):
        def connection(nodes, cursor=None):
            return {"nodes": nodes, "pageInfo": {"hasNextPage": bool(cursor), "endCursor": cursor}}

        def node(release_id, assets):
            return {"id": "RE_example", "databaseId": release_id, "tagName": f"v{release_id}",
                    "name": f"Release {release_id}", "isDraft": False, "isPrerelease": False,
                    "publishedAt": PUBLISHED, "releaseAssets": assets}

        def graphql_asset(node_id, name):
            return {"id": node_id, "name": name, "size": 100, "digest": None,
                    "downloadUrl": f"{GITHUB_URL}/{name}", "url": "unused", "updatedAt": PUBLISHED}

        asset = graphql_asset("RA_kwDOV7BeiM4vHqTf", "KaiLocale.nro")
        extra = graphql_asset("RA_kwDOV7BeiM4vHqTd", "SHA256SUMS")
        first = node(8, connection([asset], "asset-cursor"))
        second = node(7, connection([]))
        client = GitHubClient("test-token", {})
        client._graphql = Mock(side_effect=[
            {"data": {"repo0": {"databaseId": 1471176328, "nameWithOwner": "thedavidweng/kailocale",
                                "url": "https://github.com/thedavidweng/kailocale", "isArchived": False,
                                "isDisabled": False, "releases": connection([first], "release-cursor")},
                      "repo1": None},
             "errors": [{"path": ["repo1", "releases"], "message": "rate limit"}]},
            {"data": {"repository": {"releases": connection([second])}}},
            {"data": {"node": {"releaseAssets": connection([extra])}}},
        ])
        client._rest_repository = Mock(return_value=repo())
        result = client.repositories(["thedavidweng/kailocale", SLUG])
        parsed = result["thedavidweng/kailocale"]
        self.assertEqual([r.id for r in parsed.releases], [8, 7])
        self.assertEqual([a.id for a in parsed.releases[0].assets], [790537439, 790537437])
        self.assertIn("repo1:", client._graphql.call_args_list[0].args[0])
        self.assertEqual(client._graphql.call_args_list[1].args[1]["cursor"], "release-cursor")
        self.assertEqual(client._graphql.call_args_list[2].args[1]["cursor"], "asset-cursor")
        client._rest_repository.assert_called_once_with(SLUG)

    def test_graphql_batch_limit(self):
        client = GitHubClient("test-token", {})
        client._graphql = Mock(return_value={"data": {}})
        client._rest_repository = Mock(return_value=repo())
        client.repositories([f"org/repo{i}" for i in range(16)])
        self.assertEqual([call.args[0].count(": repository(") for call in client._graphql.call_args_list], [15, 1])

    def test_http_failure_falls_back_to_rest_pagination_and_conditional_requests(self):
        repo_url = f"{API}/repos/{SLUG}"
        first = f"{repo_url}/releases?per_page=20"
        second = f"{first}&page=2"
        raw_repo = {"id": 42, "full_name": SLUG, "html_url": GITHUB_URL, "archived": False, "disabled": False}
        raw_asset = {"id": 10, "name": "example.nro", "size": 200,
                     "browser_download_url": f"{GITHUB_URL}/example.nro", "updated_at": PUBLISHED}
        raw_release = {"id": 8, "tag_name": "v1", "name": None, "draft": False, "prerelease": False,
                       "created_at": PUBLISHED, "published_at": PUBLISHED, "assets": [raw_asset]}
        pages = {repo_url: raw_repo, first: [{**raw_release, "id": 7, "created_at": "2026-11-27T12:00:00Z"}],
                 second: [raw_release]}
        client = GitHubClient("test-token", {})
        conditional = []

        def open_page(request, timeout):
            url = request.full_url
            if url.endswith("/graphql"):
                raise HTTPError(url, 502, "bad gateway", {}, io.BytesIO())
            if request.get_header("If-none-match"):
                conditional.append(url)
                raise HTTPError(url, 304, "not modified", {}, io.BytesIO())
            headers = {"ETag": '"etag"'}
            if url == first:
                headers["Link"] = f'<{second}>; rel="next"'
            return Response(json.dumps(pages[url]).encode(), headers)

        client.api_opener.open = Mock(side_effect=open_page)
        result = client.repositories([SLUG])[SLUG]
        self.assertEqual([r.id for r in result.releases], [8, 7])
        self.assertEqual(result.releases[0].assets[0].id, 10)
        self.assertEqual(client.repositories([SLUG])[SLUG], result)
        self.assertEqual(conditional, [repo_url, first, second])

    def test_rest_classifies_unavailable_and_missing_repos(self):
        client = GitHubClient(None, {})
        for status, headers, transient in [(404, {}, False), (503, {}, True),
                                           (403, {"X-RateLimit-Remaining": "0"}, True),
                                           (429, {}, True)]:
            with self.subTest(status=status):
                client.api_opener.open = Mock(side_effect=HTTPError(
                    f"{API}/repos/{SLUG}", status, "", headers, io.BytesIO()))
                error = client.repositories([SLUG])[SLUG]
                self.assertIsInstance(error, GitHubError)
                self.assertEqual(error.transient, transient)
                self.assertEqual(client.api_opener.open.call_args.args[0].full_url, f"{API}/repos/{SLUG}")

    def test_downloader_rejects_redirects_and_caps_unadvertised_bytes(self):
        redirect = AllowedRedirects(ASSET_HOSTS)
        request = Request(GITHUB_URL, headers={"Authorization": "test-secret"})
        allowed = redirect.redirect_request(request, None, 302, "found", {},
                                            "https://release-assets.githubusercontent.com/path")
        self.assertIsNone(allowed.get_header("Authorization"))
        for url in ["http://github.com/path", "https://example.com/path", "https://github.com@evil.test/path"]:
            with self.subTest(url=url), self.assertRaises(GitHubError):
                redirect.redirect_request(request, None, 302, "found", {}, url)
        client = GitHubClient("test-token", {})
        client.asset_opener.open = Mock(return_value=Response(b"5byte"))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "artifact"
            with self.assertRaisesRegex(GitHubError, "allowed HTTPS hosts"):
                client.download("https://example.com/path", path)
            client.asset_opener.open.assert_not_called()
            with self.assertRaisesRegex(GitHubError, "byte cap"):
                client.download(GITHUB_URL, path, max_bytes=4)
            self.assertIsNone(client.asset_opener.open.call_args.args[0].get_header("Authorization"))


class FixtureGitHub:
    def __init__(self):
        self.repos = {SLUG: repo(), KAIHEN_SLUG: KAIHEN}
        self.files = {}
        self.downloads = []

    def repositories(self, slugs):
        return {slug: self.repos[slug] for slug in slugs}

    def download(self, url, destination, max_bytes, *, manifest=False):
        self.downloads.append((url, manifest))
        payload = self.files[url]
        if isinstance(payload, GitHubError):
            raise payload
        if len(payload) > max_bytes:
            raise AssertionError("fixture exceeds max_bytes")
        destination.write_bytes(payload)
        return len(payload), sha(payload)


class RefreshTests(unittest.TestCase):
    def setUp(self):
        self.client = FixtureGitHub()
        self.cache = {}
        self.nro = bytes(synthetic_nro())
        self.asset = self.add_asset("example.nro", self.nro)
        self.client.repos[SLUG] = repo(release(self.asset))
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name)

    def add_asset(self, name, payload, **kwargs):
        result = artifact(name, payload, **kwargs)
        self.client.files[result.download_url] = payload
        return result

    def run_refresh(self, *, override=None, now=NOW, previous=None):
        inspector = Inspector(self.client, Path("build-host/nro-inspect"), self.cache, self.directory, now)
        with redirect_stderr(io.StringIO()):
            return refresh(SOURCES, {"overrides": {"example": override or {}}}, previous or {}, inspector)

    def test_incremental_cache_and_same_tag_asset_replacement(self):
        first = self.run_refresh(override={"channel": "rolling"})["packages"][0]
        self.assertEqual(len(self.client.downloads), 1)
        self.client.downloads.clear()
        second = self.run_refresh(override={"channel": "rolling"}, now=NOW + timedelta(hours=6))["packages"][0]
        self.assertEqual(self.client.downloads, [])
        self.assertEqual(first["asset"], second["asset"])
        self.assertGreater(second["last_verified_at"], first["last_verified_at"])

        new = self.add_asset("example.nro", self.nro + b"x", asset_id=11)
        self.client.repos[SLUG] = repo(release(new))
        third = self.run_refresh(override={"channel": "rolling"})["packages"][0]
        self.assertEqual(len(self.client.downloads), 1)
        self.assertEqual(first["release_tag"], third["release_tag"])
        self.assertEqual(third["asset"]["id"], 11)
        self.assertNotEqual(first["asset"]["sha256"], third["asset"]["sha256"])

    def test_digestless_revalidation_at_24_hours(self):
        self.client.repos[SLUG] = repo(release(replace(self.asset, digest=None)))
        first = self.run_refresh()["packages"][0]
        self.assertFalse(first["asset"]["upstream_digest_verified"])
        self.client.downloads.clear()
        self.run_refresh(now=NOW + timedelta(hours=24, seconds=-1))
        self.assertEqual(self.client.downloads, [])
        # Preserve all release metadata, including the size and timestamp.
        self.client.files[self.asset.download_url] = self.nro[:-1] + b"x"
        before = self.run_refresh(now=NOW + timedelta(hours=24))["packages"][0]
        self.assertEqual(len(self.client.downloads), 1)
        self.assertNotEqual(first["asset"]["sha256"], before["asset"]["sha256"])

    def test_rejects_upstream_file_mismatch_and_manifest_conflict(self):
        self.client.repos[SLUG] = repo(release(replace(self.asset, digest="sha256:" + "a" * 64)))
        self.assertEqual(self.run_refresh()["packages"], [])
        self.assertEqual(self.cache.get("inspections"), {})

        checksum = self.add_asset("SHA256SUMS", f"{'a' * 64}  {self.asset.name}\n".encode(), asset_id=11)
        self.client.repos[SLUG] = repo(release(self.asset, checksum))
        self.client.downloads.clear()
        self.assertEqual(self.run_refresh()["packages"], [])
        self.assertEqual(self.client.downloads, [(checksum.download_url, True)])

    def test_manifest_added_after_cached_inspection_is_verified(self):
        self.run_refresh()
        self.client.downloads.clear()
        checksum = self.add_asset("example.nro.sha256", f"{sha(self.nro)}\n".encode(), asset_id=11)
        self.client.repos[SLUG] = repo(release(self.asset, checksum))
        self.assertEqual(len(self.run_refresh()["packages"]), 1)
        self.assertEqual(self.client.downloads, [(checksum.download_url, True)])
        self.client.downloads.clear()
        self.assertEqual(len(self.run_refresh()["packages"]), 1)
        self.assertEqual(self.client.downloads, [])

    def test_rejects_replaced_or_renamed_repository(self):
        original = self.client.repos[SLUG]
        for changed in [replace(original, database_id=99), replace(original, full_name="New/Example")]:
            self.client.repos[SLUG] = changed
            self.assertEqual(self.run_refresh()["packages"], [])
        self.assertEqual(self.client.downloads, [])

    def test_release_selection_and_ambiguity(self):
        extra = self.add_asset("extra.nro", self.nro, asset_id=12)
        self.client.repos[SLUG] = repo(
            release(self.asset, tag="draft", release_id=15, draft=True),
            release(self.asset, tag="beta", release_id=14, prerelease=True),
            release(tag="assets-only", release_id=13),
            release(self.asset, extra, tag="ambiguous", release_id=12),
            release(self.asset, tag="stable", release_id=11),
        )
        self.assertEqual(self.run_refresh()["packages"][0]["release_tag"], "stable")
        for channel in ("prerelease", "rolling"):
            self.assertEqual(self.run_refresh(override={"channel": channel})["packages"][0]["release_tag"], "beta")
        self.assertEqual(self.run_refresh(override={"asset_glob": "example.nro"})["packages"][0]["release_tag"],
                         "ambiguous")
        self.client.repos[SLUG] = repo(release(tag="assets-only", release_id=20), release(self.asset))
        self.assertEqual(self.run_refresh(override={"channel": "prerelease"})["packages"], [])

    def test_single_nro_zip_records_extracted_identity(self):
        payload = zip_bytes([(MEMBER, self.nro), ("README.md", b"documentation")])
        archive = self.add_asset("example.zip", payload)
        self.client.repos[SLUG] = repo(release(archive))
        package = self.run_refresh(override={"install_type": "single_nro_zip", "zip_nro_member": MEMBER})["packages"][0]
        self.assertEqual(package["nacp_version"], "1.2.3")
        self.assertEqual(package["platform"], "switch2")
        self.assertEqual(package["default_target_rel"], MEMBER)
        self.assertEqual(package["asset"]["sha256"], sha(payload))
        self.assertEqual(package["zip_nro"], {"member_path": MEMBER, "size": len(self.nro), "sha256": sha(self.nro)})

    def test_rejects_malicious_zip_and_wrong_platform(self):
        symlink = zipfile.ZipInfo("switch/link")
        symlink.create_system = 3
        symlink.external_attr = (stat.S_IFLNK | 0o777) << 16
        switch1 = bytearray(self.nro)
        struct.pack_into("<I", switch1, 0xAC, 1)
        cases = {
            "traversal": [(MEMBER, self.nro), ("switch/../README.md", b"bad")],
            "symlink": [(MEMBER, self.nro), (symlink, b"example.nro")],
            "collision": [(MEMBER, self.nro), (MEMBER.upper(), b"bad")],
            "switch1": [(MEMBER, switch1)],
            "resources": [(MEMBER, self.nro), ("switch/resources/data.bin", b"bad")],
        }
        for label, entries in cases.items():
            with self.subTest(label=label):
                archive = self.add_asset("example.zip", zip_bytes(entries))
                self.client.repos[SLUG] = repo(release(archive))
                self.assertEqual(self.run_refresh(override=ZIP_OVERRIDE)["packages"], [])
                self.assertEqual(self.cache["inspections"], {})

    def test_transient_failure_retains_last_verified_record_verbatim(self):
        previous = self.run_refresh()
        for error in (GitHubError("GitHub HTTP 503", transient=True),
                      GitHubError("GitHub HTTP 429 (rate limit)", transient=True)):
            self.client.repos[SLUG] = error
            result = self.run_refresh(previous=previous, now=NOW + timedelta(hours=6))
            self.assertEqual(result["packages"], previous["packages"])
            self.assertGreater(result["generated_at"], previous["generated_at"])
        reuploaded = self.add_asset("example.nro", self.nro, asset_id=11)
        self.client.repos[SLUG] = repo(release(reuploaded))
        self.client.files[reuploaded.download_url] = GitHubError("download timed out", transient=True)
        self.assertEqual(self.run_refresh(previous=previous)["packages"], previous["packages"])
        self.client.repos[SLUG] = GitHubError("GitHub HTTP 404")
        self.assertEqual(self.run_refresh(previous=previous)["packages"], [])
        self.client.repos[SLUG] = replace(repo(), database_id=99)
        self.assertEqual(self.run_refresh(previous=previous)["packages"], [])

    def test_kaihen_fingerprints_layouts_and_reuses_cache(self):
        prefixed = self.add_asset("kaiHEN-current.zip", zip_bytes([
            ("wrapper/sdcard/kaihen/bin/game/main", b"current-game"),
            ("wrapper/sdcard/kaihen/bin/hen/main", b"current-hen"),
            ("wrapper/sdcard/kaihen/bin/ro/main", b"current-ro"),
            ("wrapper/sdcard/kaihen/system.json", b"user-editable"),
            ("wrapper/sdcard/hbmenu.nro", b"menu"),
            ("wrapper/hbmenu.nro", b"wrong menu"),
            ("wrapper/sdcard/switch/ounceshell/ounceshell.nro", b"example"),
            ("wrapper/bootstrap.bin", b"bootstrap"),
        ]), asset_id=42)
        flat = self.add_asset("kaiHEN-legacy.zip", zip_bytes([
            ("game/main", b"legacy-game"),
            ("hen/main", b"legacy-hen"),
            ("ro/main", b"legacy-ro"),
            ("hbmenu.nro", b"old menu"),
            ("programs/ounceshell.nro", b"sample"),
            ("bootstrap.bin", b"bootstrap"),
        ]), asset_id=43)
        incomplete = self.add_asset("kaiHEN-incomplete.zip", zip_bytes([
            ("wrapper/sdcard/kaihen/bin/ro/main", b"only-ro"),
            ("wrapper/sdcard/kaihen/bin/hen/main", b"only-hen"),
            ("wrapper/sdcard/hbmenu.nro", b"menu"),
        ]), asset_id=44)
        self.client.repos[KAIHEN_SLUG] = replace(KAIHEN, releases=[
            release(prefixed, release_id=3, tag="20261128.1"),
            release(incomplete, release_id=2, tag="20261125-broken"),
            release(flat, release_id=1, tag="20261117.1"),
        ])
        first = self.run_refresh()["kaihen"]["releases"]
        expected = [
            {"tag": "20261128.1", "published_at": PUBLISHED, "layout": "sdcard_prefixed",
             "required_files": {
                 "kaihen/bin/game/main": sha(b"current-game"),
                 "kaihen/bin/hen/main": sha(b"current-hen"),
                 "kaihen/bin/ro/main": sha(b"current-ro"),
             },
             "optional_files": {"hbmenu.nro": sha(b"menu")}},
            {"tag": "20261117.1", "published_at": PUBLISHED, "layout": "flat_legacy",
             "required_files": {
                 "game/main": sha(b"legacy-game"),
                 "hen/main": sha(b"legacy-hen"),
                 "ro/main": sha(b"legacy-ro"),
             },
             "optional_files": {"hbmenu.nro": sha(b"old menu")}},
        ]
        self.assertEqual(first, expected)
        self.client.downloads.clear()
        self.assertEqual(self.run_refresh()["kaihen"]["releases"], first)
        # Only the rejected incomplete archive is re-attempted (valid ones hit cache, never fabricated).
        self.assertEqual(self.client.downloads, [(incomplete.download_url, False)])

        self.client.repos[KAIHEN_SLUG] = GitHubError("connection timed out", transient=True)
        previous = catalog_document(NOW, [], first)
        self.assertEqual(self.run_refresh(previous=previous)["kaihen"]["releases"], first)
