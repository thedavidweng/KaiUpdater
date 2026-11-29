"""Offline tests for Track A discovery and the repository trust boundary."""

from __future__ import annotations

import json
import struct
import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.catalog.discover import (  # noqa: E402
    ReleaseAsset,
    ReleaseSummary,
    RepoMetadata,
    discover,
    normalize_github_url,
    parse_feed_markdown,
    reconcile_pr_state,
)
from tools.catalog.schema_validator import validate_sources  # noqa: E402

WHEN = "2026-11-28T00:00:00Z"
NRO_INSPECT = REPO_ROOT / "build-host" / "nro-inspect"

HBLIST = """
# List
| Name | Open Source | Download | Category | Author | Type |
|---|---|---|---|---|---|
| OunceShell | [Yes](https://github.com/kurumuz/ounceshell/) | Bundled | Tools | kurumuz | Application |
| FTPD Plugin | [Yes](https://github.com/NerdsMcGee/kaihen-ftpd-plugin) | GitHub | Tools | NerdsMcGee | Plugin |
| Moonlight | [Yes](https://gitlab.com/Azkali/moonlight-nx2) | GitLab | Streaming | Azkali | Application |
| Checkpoint | [Yes](https://github.com/wowilookgood/Checkpoint/) | GitHub | Tools | FlagBrew | Application |
| RetroArch | [Yes](https://github.com/NerdsMcGee/retroarch-s2) | GitHub | Emulation | libretro | Application |
| OpenRCT2 | [Yes](https://github.com/souldbminerr/OpenRCT2-Switch) | GitHub | Games | Souldbminer | Application |
| Donut | [Yes](https://github.com/Rix565/ouncedonut/) | GitHub | Fun | Rix565 | Application |
| KaiHEN | [Yes](https://github.com/ouncebrew/kaihen) | GitHub | Tools | ouncebrew | Application |
| Blocked App | [Yes](https://github.com/example/blocked-app) | GitHub | Tools | Example | Application |
| Bad Link | [Yes](http://github.com/example/insecure) | GitHub | Tools | Example | Application |
"""


def _nro_bytes() -> bytes:
    nro_size = 0x10000
    aset_size = 0x38
    nacp_size = 0x4000
    data = bytearray(nro_size + aset_size + nacp_size)
    struct.pack_into("<I", data, 4, 0x80)
    struct.pack_into("<4sII", data, 0x10, b"NRO0", 0, nro_size)
    struct.pack_into("<4s", data, 0x80, b"MOD0")
    struct.pack_into(
        "<4sII4sII4sII",
        data,
        0x9C,
        b"EXT0",
        0,
        0,
        b"OUN0",
        2,
        1,
        b"LNY2",
        2,
        0,
    )
    struct.pack_into("<4sI6Q", data, nro_size, b"ASET", 0, 0, 0, aset_size, nacp_size, 0, 0)
    return bytes(data)


class FakeProvider:
    def __init__(self) -> None:
        self.repos: dict[str, RepoMetadata] = {}
        self.by_id: dict[int, RepoMetadata] = {}
        self.release_map: dict[str, list[ReleaseSummary]] = {}
        self.members: dict[str, list[str] | None] = {}
        self.blobs: dict[str, bytes] = {}

    def add(self, repo_id: int, full_name: str, *, archived: bool = False, disabled: bool = False) -> RepoMetadata:
        metadata = RepoMetadata(
            github_repo_id=repo_id,
            full_name=full_name,
            html_url=f"https://github.com/{full_name}",
            archived=archived,
            disabled=disabled,
        )
        self.repos[full_name.lower()] = metadata
        self.by_id[repo_id] = metadata
        return metadata

    def repo_by_slug(self, owner: str, repo: str) -> RepoMetadata | None:
        return self.repos.get(f"{owner}/{repo}".lower())

    def repo_by_id(self, github_repo_id: int) -> RepoMetadata | None:
        return self.by_id.get(github_repo_id)

    def releases(self, owner: str, repo: str) -> list[ReleaseSummary]:
        return list(self.release_map.get(f"{owner}/{repo}".lower(), []))

    def zip_members(self, asset: ReleaseAsset) -> list[str] | None:
        return self.members.get(asset.name)

    def download(self, url: str, dest: Path, limit: int) -> None:
        blob = self.blobs[url]
        if len(blob) > limit:
            raise AssertionError("download over limit")
        dest.write_bytes(blob)


def _asset(name: str, url: str = "https://github.com/example/app/releases/download/v1/app.nro") -> ReleaseAsset:
    return ReleaseAsset(name=name, download_url=url, size=4096)


def _release(*assets: ReleaseAsset, draft: bool = False) -> ReleaseSummary:
    return ReleaseSummary(release_id=7, tag="v1.0.0", draft=draft, prerelease=False, assets=tuple(assets))


def _sources(*entries: dict) -> dict:
    return {"schema_version": 1, "sources": list(entries)}


def _overrides(excluded: dict[str, str] | None = None) -> dict:
    document: dict = {"schema_version": 1, "overrides": {}}
    if excluded:
        document["excluded_repos"] = {key: {"reason": value} for key, value in excluded.items()}
    return document


def _source(package_id: str, repo_id: int, slug: str) -> dict:
    return {
        "package_id": package_id,
        "github_repo_id": repo_id,
        "repo_slug": slug,
        "canonical_repo_url": f"https://github.com/{slug}",
        "added_at": WHEN,
    }


class NormalizeTests(unittest.TestCase):
    def test_strips_tail_and_rejects_other_hosts(self) -> None:
        ref = normalize_github_url("https://github.com/Rix565/ouncedonut/")
        self.assertIsNotNone(ref)
        assert ref is not None
        self.assertEqual(ref.repo_slug, "Rix565/ouncedonut")
        self.assertEqual(ref.canonical_repo_url, "https://github.com/Rix565/ouncedonut")
        git_suffix = normalize_github_url("https://github.com/Rix565/ouncedonut.git")
        self.assertIsNotNone(git_suffix)
        assert git_suffix is not None
        self.assertEqual(git_suffix.repo_slug, "Rix565/ouncedonut")
        self.assertEqual(
            normalize_github_url("https://github.com/Rix565/ouncedonut/releases/tag/v1").repo_slug
            if normalize_github_url("https://github.com/Rix565/ouncedonut/releases/tag/v1")
            else "",
            "Rix565/ouncedonut",
        )
        self.assertIsNone(normalize_github_url("https://gitlab.com/Azkali/moonlight-nx2"))
        self.assertIsNone(normalize_github_url("http://github.com/example/insecure"))
        self.assertIsNone(normalize_github_url("https://github.com/only-owner"))


class FeedDiscoveryTests(unittest.TestCase):
    def test_hblist_filters_and_manual_review(self) -> None:
        provider = FakeProvider()
        provider.add(1, "kurumuz/ounceshell")
        provider.add(2, "wowilookgood/Checkpoint")
        provider.add(3, "NerdsMcGee/retroarch-s2")
        provider.add(4, "souldbminerr/OpenRCT2-Switch")
        provider.add(5, "Rix565/ouncedonut")
        provider.add(6, "example/blocked-app")
        provider.release_map["kurumuz/ounceshell"] = []
        provider.release_map["wowilookgood/checkpoint"] = [_release(_asset("bootstrap.bin"))]
        provider.release_map["nerdsmcgee/retroarch-s2"] = [
            _release(_asset("retroarch.zip", "https://github.com/NerdsMcGee/retroarch-s2/releases/download/v1/retroarch.zip"))
        ]
        provider.members["retroarch.zip"] = ["retroarch.nro", "assets/font.ttf", "info/retroarch.info"]
        provider.release_map["souldbminerr/openrct2-switch"] = [
            _release(_asset("openrct2.zip", "https://github.com/souldbminerr/OpenRCT2-Switch/releases/download/v1/openrct2.zip"))
        ]
        provider.members["openrct2.zip"] = ["openrct2.nro", "openrct2/data.park"]
        provider.release_map["rix565/ouncedonut"] = [_release(_asset("Donut.nro"))]
        provider.release_map["example/blocked-app"] = [_release(_asset("Blocked.nro"))]

        from datetime import datetime, timezone

        document, report = discover(
            sources=_sources(),
            overrides=_overrides({"example/blocked-app": "maintainer excluded"}),
            markdown=HBLIST,
            provider=provider,
            now=datetime(2026, 11, 28, tzinfo=timezone.utc),
        )

        non_github = {item["name"] for item in report.skipped_non_github}
        self.assertIn("Moonlight", non_github)
        self.assertIn("Bad Link", non_github)
        reasons = {item["repo_slug"]: item["reason"] for item in report.skipped}
        self.assertIn("Plugin", reasons["NerdsMcGee/kaihen-ftpd-plugin"])
        self.assertIn("protected", reasons["ouncebrew/kaihen"])
        self.assertEqual(reasons["example/blocked-app"], "maintainer excluded")
        self.assertIn("no non-draft releases", reasons["kurumuz/ounceshell"])
        self.assertIn("no eligible", reasons["wowilookgood/Checkpoint"])
        manual = {item["repo_slug"] for item in report.manual_override_candidates}
        self.assertIn("NerdsMcGee/retroarch-s2", manual)
        self.assertIn("souldbminerr/OpenRCT2-Switch", manual)
        self.assertEqual([item["package_id"] for item in document["sources"]], ["donut"])
        self.assertEqual(document["sources"][0]["github_repo_id"], 5)
        self.assertEqual(validate_sources(document), [])

    def test_eligible_nro_is_sorted_and_keeps_repo_id(self) -> None:
        provider = FakeProvider()
        provider.add(20, "Rix565/ouncedonut")
        provider.add(10, "ave/zeta-app")
        provider.add(15, "Example/Middle")
        provider.release_map["rix565/ouncedonut"] = [_release(_asset("Donut.nro"))]
        provider.release_map["ave/zeta-app"] = [_release(_asset("Zeta.nro"))]
        markdown = """
| Name | Open Source | Download | Category | Author | Type |
|---|---|---|---|---|---|
| Donut | [Yes](https://github.com/Rix565/ouncedonut) | GitHub | Fun | Rix | Application |
| Zeta | [Yes](https://github.com/ave/zeta-app) | GitHub | Tools | Ave | Application |
"""
        document, report = discover(
            sources=_sources(_source("middle", 15, "Example/Middle")),
            overrides=_overrides(),
            markdown=markdown,
            provider=provider,
        )
        provider.by_id[15] = RepoMetadata(15, "Example/Middle", "https://github.com/Example/Middle", False, False)
        ids = [item["package_id"] for item in document["sources"]]
        self.assertEqual(ids, ["donut", "middle", "zeta"])
        added = {item["package_id"]: item["github_repo_id"] for item in report.proposed_additions}
        self.assertEqual(added, {"donut": 20, "zeta": 10})
        self.assertEqual(validate_sources(document), [])


class TrustBoundaryTests(unittest.TestCase):
    def test_rename_proposes_slug_update(self) -> None:
        provider = FakeProvider()
        provider.add(42, "new-org/renamed-app")
        document, report = discover(
            sources=_sources(_source("renamed-app", 42, "old-org/old-app")),
            overrides=_overrides(),
            markdown="",
            provider=provider,
        )
        self.assertEqual(len(report.proposed_renames), 1)
        proposal = report.proposed_renames[0]
        self.assertEqual(proposal["kind"], "repo_renamed_or_transferred")
        self.assertEqual(proposal["from_repo_slug"], "old-org/old-app")
        self.assertEqual(proposal["to_repo_slug"], "new-org/renamed-app")
        self.assertIn("not auto-merge", proposal["review"])
        self.assertEqual(document["sources"][0]["github_repo_id"], 42)
        self.assertEqual(document["sources"][0]["repo_slug"], "new-org/renamed-app")
        self.assertEqual(report.trust_alerts, [])

    def test_replacement_does_not_overwrite_repo_id(self) -> None:
        provider = FakeProvider()
        provider.repos["old-org/old-app"] = RepoMetadata(
            99,
            "old-org/old-app",
            "https://github.com/old-org/old-app",
            False,
            False,
        )
        document, report = discover(
            sources=_sources(_source("old-app", 42, "old-org/old-app")),
            overrides=_overrides(),
            markdown="",
            provider=provider,
        )
        self.assertEqual(len(report.trust_alerts), 1)
        alert = report.trust_alerts[0]
        self.assertEqual(alert["kind"], "repo_id_mismatch")
        self.assertEqual(alert["severity"], "high")
        self.assertEqual(alert["expected_github_repo_id"], 42)
        self.assertEqual(alert["observed_github_repo_id"], 99)
        self.assertEqual(document["sources"][0]["github_repo_id"], 42)
        self.assertEqual(document["sources"][0]["repo_slug"], "old-org/old-app")
        self.assertTrue(any("missing or inaccessible" in item["reason"] for item in report.warnings))


class InspectTests(unittest.TestCase):
    def test_nro_inspect_confirms_switch2(self) -> None:
        if not NRO_INSPECT.is_file():
            self.skipTest("build-host/nro-inspect is not built")
        provider = FakeProvider()
        provider.add(8, "Rix565/ouncedonut")
        url = "https://github.com/Rix565/ouncedonut/releases/download/v1/Donut.nro"
        provider.release_map["rix565/ouncedonut"] = [_release(_asset("Donut.nro", url))]
        provider.blobs[url] = _nro_bytes()
        markdown = """
| Name | Open Source | Type |
|---|---|---|
| Donut | [Yes](https://github.com/Rix565/ouncedonut) | Application |
"""
        document, report = discover(
            sources=_sources(),
            overrides=_overrides(),
            markdown=markdown,
            provider=provider,
            nro_inspect_bin=NRO_INSPECT,
        )
        self.assertEqual([item["package_id"] for item in report.proposed_additions], ["donut"])
        self.assertEqual(validate_sources(document), [])

        provider.blobs[url] = b"not an nro"
        document, report = discover(
            sources=_sources(),
            overrides=_overrides(),
            markdown=markdown,
            provider=provider,
            nro_inspect_bin=NRO_INSPECT,
        )
        self.assertEqual(document["sources"], [])
        self.assertTrue(report.skipped)


class ParseShapeTests(unittest.TestCase):
    def test_rows_carry_table_metadata(self) -> None:
        entries = parse_feed_markdown(HBLIST)
        by_name = {item.name: item for item in entries}
        self.assertEqual(by_name["Checkpoint"].category, "Tools")
        self.assertEqual(by_name["Checkpoint"].author, "FlagBrew")
        self.assertEqual(by_name["Checkpoint"].download_type, "GitHub")
        self.assertEqual(by_name["Checkpoint"].ref.repo_slug if by_name["Checkpoint"].ref else "", "wowilookgood/Checkpoint")
        self.assertIsNone(by_name["Moonlight"].ref)
        dumped = json.dumps([entry.name for entry in entries])
        self.assertNotIn("\\u2014", dumped)


class RepeatedRunReconciliationTests(unittest.TestCase):
    def test_repeated_runs_preserve_human_edits_rejections_and_main_approvals(self) -> None:
        provider = FakeProvider()
        provider.add(8, "Rix565/ouncedonut")
        provider.add(9, "souldbminerr/bad-apple-switch")
        provider.add(10, "example/concurrent-main")
        donut_url = "https://github.com/Rix565/ouncedonut/releases/download/v1/Donut.nro"
        apple_url = "https://github.com/souldbminerr/bad-apple-switch/releases/download/v1/bad-apple.nro"
        provider.release_map["rix565/ouncedonut"] = [_release(_asset("Donut.nro", donut_url))]
        provider.release_map["souldbminerr/bad-apple-switch"] = [_release(_asset("bad-apple.nro", apple_url))]
        feed_md = """
| Name | Open Source | Type |
|---|---|---|
| Donut | [Yes](https://github.com/Rix565/ouncedonut) | Application |
| Bad Apple! | [Yes](https://github.com/souldbminerr/bad-apple-switch) | Application |
"""
        base_sources = _sources()
        base_overrides = _overrides()

        # Run 1 opens the PR proposing donut + bad-apple.
        pr_sources_run1, report_run1 = discover(
            sources=base_sources,
            overrides=base_overrides,
            markdown=feed_md,
            provider=provider,
        )
        self.assertEqual([item["package_id"] for item in report_run1.proposed_additions], ["donut", "bad-apple"])

        # Human edits the open PR branch:
        # 1. Renames package_id "donut" -> "ouncedonut", customizes notes, and adds an override.
        # 2. Rejects souldbminerr/bad-apple-switch via excluded_repos and removes it from sources.json.
        pr_sources_edited = _sources(
            {
                "package_id": "ouncedonut",
                "github_repo_id": 8,
                "repo_slug": "Rix565/ouncedonut",
                "canonical_repo_url": "https://github.com/Rix565/ouncedonut",
                "added_at": WHEN,
                "notes": "Reviewed by maintainer: keep package_id ouncedonut.",
            }
        )
        pr_overrides_edited = {
            "schema_version": 1,
            "overrides": {
                "ouncedonut": {
                    "default_target_rel": "switch/ouncedonut/Donut.nro",
                },
            },
            "excluded_repos": {
                **base_overrides.get("excluded_repos", {}),
                "souldbminerr/bad-apple-switch": {
                    "reason": "Maintainer declined demo package on PR.",
                },
            },
        }

        # Meanwhile on main, another package (concurrent-main) was approved and merged.
        main_sources = _sources(_source("concurrent-main", 10, "example/concurrent-main"))
        main_overrides = _overrides()

        reconciled_sources, reconciled_overrides = reconcile_pr_state(
            main_sources=main_sources,
            main_overrides=main_overrides,
            base_sources=base_sources,
            base_overrides=base_overrides,
            pr_sources=pr_sources_edited,
            pr_overrides=pr_overrides_edited,
        )

        # Run 2 executes against the reconciled state and computes report vs main_sources.
        final_sources, report_run2 = discover(
            sources=reconciled_sources,
            overrides=reconciled_overrides,
            markdown=feed_md,
            provider=provider,
            base_sources=main_sources,
        )

        self.assertEqual([item["package_id"] for item in final_sources["sources"]], ["concurrent-main", "ouncedonut"])
        ouncedonut = next(item for item in final_sources["sources"] if item["package_id"] == "ouncedonut")
        self.assertEqual(ouncedonut["notes"], "Reviewed by maintainer: keep package_id ouncedonut.")
        self.assertEqual(ouncedonut["added_at"], WHEN)
        self.assertIn("souldbminerr/bad-apple-switch", reconciled_overrides["excluded_repos"])
        self.assertIn("ouncedonut", reconciled_overrides["overrides"])
        self.assertEqual([item["package_id"] for item in report_run2.proposed_additions], ["ouncedonut"])


if __name__ == "__main__":
    unittest.main()
