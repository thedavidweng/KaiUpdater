#include "kaiupdater/catalog_client.hpp"
#include "kaiupdater/kaihen_diagnostics.hpp"
#include "kaiupdater/sha256.hpp"

#include <algorithm>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <random>
#include <string>
#include <utility>
#include <vector>
#include <string_view>

using namespace kaiupdater;

namespace {

struct ScratchDirectory {
    std::filesystem::path path;

    ScratchDirectory()
        : path(std::filesystem::temp_directory_path() /
               ("kaihen-diag-" + std::to_string(std::random_device{}()))) {
        assert(std::filesystem::create_directory(path));
    }

    ~ScratchDirectory() { std::filesystem::remove_all(path); }
};

void write_bytes(const std::filesystem::path& path, std::string_view bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    assert(file);
}

CatalogSnapshot load_embedded() {
    CatalogSnapshot snapshot;
    std::string error;
    assert(parse_and_validate_catalog_json(embedded_catalog_json_bytes(), snapshot, error));
    assert(snapshot.kaihen.releases.size() >= 6);
    assert(snapshot.kaihen.releases.front().tag == "20261128.1");
    return snapshot;
}

// Writes `marker` into each path and rewrites that release's expected digest
// to the resulting SHA-256. Paths shared with another release keep one body so
// identical catalog required_files stay identical on disk.
void plant(const std::filesystem::path& root,
           KaihenReleaseFingerprint& release,
           bool optional,
           std::string_view marker) {
    auto& files = optional ? release.optional_files : release.required_files;
    for (auto& [rel, digest] : files) {
        const std::string body = std::string(marker) + "\n" + rel + "\n";
        const auto path = root / std::filesystem::path(rel);
        if (!std::filesystem::exists(path)) write_bytes(path, body);
        std::string actual;
        std::string error;
        assert(sha256_file(path, actual, error));
        digest = actual;
    }
}

void copy_required_digests(KaihenMetadata& meta, std::string_view from_tag, std::string_view to_tag) {
    KaihenReleaseFingerprint* from = nullptr;
    KaihenReleaseFingerprint* to = nullptr;
    for (auto& release : meta.releases) {
        if (release.tag == from_tag) from = &release;
        if (release.tag == to_tag) to = &release;
    }
    assert(from && to);
    for (auto& [rel, digest] : to->required_files) {
        const auto it = from->required_files.find(rel);
        if (it != from->required_files.end()) digest = it->second;
    }
}

void expect(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << message << "\n";
        assert(false);
    }
}

void expect_tags(const KaihenSdDiagnostics& sd, std::initializer_list<std::string_view> tags) {
    expect(sd.matched_tags.size() == tags.size(), "matched tag count");
    std::size_t index = 0;
    for (const auto tag : tags) {
        expect(sd.matched_tags[index] == tag, "matched tag order");
        ++index;
    }
}

KaihenMetadata planted_catalog(const CatalogSnapshot& catalog, const std::filesystem::path& root,
                              std::initializer_list<std::string_view> tags, bool with_optional) {
    auto meta = catalog.kaihen;
    std::vector<std::string> planted_tags;
    for (const auto tag : tags) {
        for (auto& release : meta.releases) {
            if (release.tag != tag) continue;
            plant(root, release, false, "kaihen-required");
            if (with_optional) plant(root, release, true, "kaihen-optional-" + release.tag);
            planted_tags.emplace_back(tag);
        }
    }
    // These pairs share required_files in the embedded catalog. Copy hashes only
    // from the release whose files were actually written.
    const std::pair<std::string_view, std::string_view> shared[] = {
        {"20261127.1", "20261127"},
        {"20261117.1", "20261117b"},
    };
    for (const auto& [left, right] : shared) {
        const bool left_planted = std::ranges::find(planted_tags, left) != planted_tags.end();
        const bool right_planted = std::ranges::find(planted_tags, right) != planted_tags.end();
        if (left_planted) copy_required_digests(meta, left, right);
        if (right_planted) copy_required_digests(meta, right, left);
    }
    return meta;
}

void test_latest_and_previous(const CatalogSnapshot& catalog) {
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261128.1"}, true);
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::MatchedRelease, "20261128.1 match");
        expect(got.detected_layout == KaihenLayout::SdcardPrefixed, "prefixed layout");
        expect_tags(got, {"20261128.1"});
        expect(got.upstream_comparison == KaihenUpstreamComparison::UpToDate, "latest is current");
        expect(got.hbmenu_status == HbmenuStatus::OfficialMatch, "official hbmenu");
        expect(got.hbmenu_rel_path == "hbmenu.nro", "hbmenu path");
        expect(got.system_json_status == SystemJsonStatus::Absent, "no system.json");
    }
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261128"}, false);
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::MatchedRelease, "20261128 match");
        expect_tags(got, {"20261128"});
        expect(got.upstream_comparison == KaihenUpstreamComparison::NewerUpstreamAvailable,
               "20261128 is behind 20261128.1");
        expect(got.latest_upstream_tag == "20261128.1", "latest tag");
        expect(got.hbmenu_status == HbmenuStatus::Missing, "hbmenu missing on 20261128");
    }
}

void test_legacy(const CatalogSnapshot& catalog) {
    ScratchDirectory sd;
    // 20261117.1 and 20261117b share required_files. Official hbmenu selects .1.
    const auto meta = planted_catalog(catalog, sd.path, {"20261117.1"}, true);
    const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
    expect(got.detected_layout == KaihenLayout::FlatLegacy, "flat legacy layout");
    expect(got.fingerprint_verdict == SdFingerprintVerdict::MatchedRelease, "legacy match");
    expect_tags(got, {"20261117.1"});
    expect(got.upstream_comparison == KaihenUpstreamComparison::NewerUpstreamAvailable, "legacy is older");
    expect(got.hbmenu_status == HbmenuStatus::OfficialMatch, "legacy official hbmenu");
}

void test_missing_hbmenu_stays_matched(const CatalogSnapshot& catalog) {
    ScratchDirectory sd;
    const auto meta = planted_catalog(catalog, sd.path, {"20261128.1"}, false);
    const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
    expect(got.fingerprint_verdict == SdFingerprintVerdict::MatchedRelease, "missing hbmenu still matches");
    expect(got.fingerprint_verdict != SdFingerprintVerdict::ModifiedOrUnknown, "not modified");
    expect_tags(got, {"20261128.1"});
    expect(got.hbmenu_status == HbmenuStatus::Missing, "hbmenu missing");
    expect(got.upstream_comparison == KaihenUpstreamComparison::UpToDate, "still current");
}

void test_hbmenu_disambiguates(const CatalogSnapshot& catalog) {
    ScratchDirectory sd;
    const auto meta = planted_catalog(catalog, sd.path, {"20261127.1"}, true);
    const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
    expect(got.fingerprint_verdict == SdFingerprintVerdict::MatchedRelease, "hbmenu narrows to .1");
    expect_tags(got, {"20261127.1"});
    expect(got.hbmenu_status == HbmenuStatus::OfficialMatch, "official 20261127.1 hbmenu");
}

void test_ambiguous_without_official_hbmenu(const CatalogSnapshot& catalog) {
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261127.1"}, false);
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::AmbiguousReleaseSet, "missing hbmenu ambiguous");
        expect_tags(got, {"20261127.1", "20261127"});
        expect(got.hbmenu_status == HbmenuStatus::Missing, "ambiguous missing hbmenu");
    }
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261127"}, false);
        write_bytes(sd.path / "hbmenu.nro", "custom-homebrew-menu");
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::AmbiguousReleaseSet, "custom hbmenu ambiguous");
        expect_tags(got, {"20261127.1", "20261127"});
        expect(got.hbmenu_status == HbmenuStatus::CustomOrReplaced, "custom hbmenu");
        expect(got.hbmenu_rel_path == "hbmenu.nro", "custom path");
    }
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261127"}, false);
        write_bytes(sd.path / "switch" / "hbmenu.nro", "custom-under-switch");
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::AmbiguousReleaseSet, "switch hbmenu ambiguous");
        expect(got.hbmenu_status == HbmenuStatus::CustomOrReplaced, "switch hbmenu custom");
        expect(got.hbmenu_rel_path == "switch/hbmenu.nro", "switch hbmenu path");
    }
}

void test_modified_and_empty(const CatalogSnapshot& catalog) {
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261128.1"}, false);
        write_bytes(sd.path / "kaihen" / "bin" / "hen" / "main", "modified-hen-main");
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::ModifiedOrUnknown, "modified hen/main");
        expect(got.detected_layout == KaihenLayout::SdcardPrefixed, "still prefixed");
        expect(got.matched_tags.empty(), "no tags");
        expect(got.upstream_comparison == KaihenUpstreamComparison::Unknown, "unknown upstream");
    }
    {
        ScratchDirectory sd;
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::NotFoundOnSd, "empty sd");
        expect(!got.detected_layout.has_value(), "no layout");
        expect(got.hbmenu_status == HbmenuStatus::Missing, "empty hbmenu");
        expect(got.system_json_status == SystemJsonStatus::Absent, "empty system.json");
    }
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "notes.txt", "not kaihen");
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::NotFoundOnSd, "unrelated files");
    }
}

void test_system_json(const CatalogSnapshot& catalog) {
    {
        ScratchDirectory sd;
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::Absent, "absent");
    }
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen" / "lib" / "libounce.so.1", "ounce-lib");
        write_bytes(sd.path / "kaihen" / "lib" / "libstdc++.so.6", "std-lib");
        write_bytes(sd.path / "kaihen" / "lib" / "readme.txt", "ignored-dir-listing");
        std::filesystem::create_directory(sd.path / "kaihen" / "lib" / "not-a-file");
        write_bytes(sd.path / "kaihen" / "plugins" / "ftpd.nro", "plugin");
        write_bytes(sd.path / "kaihen" / "system.json",
                    R"({"libraries":["libounce.so.1","sdmc:/kaihen/lib/libstdc++.so.6"]})");
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::Valid, "valid libraries");
        expect(got.declared_shared_libraries.size() == 2, "declared count");
        expect(got.missing_shared_libraries.empty(), "none missing");
        expect(got.present_lib_files.size() == 3, "lib listing");
        expect(got.present_lib_files[0] == "libounce.so.1", "sorted lib 0");
        expect(got.present_lib_files[1] == "libstdc++.so.6", "sorted lib 1");
        expect(got.present_plugin_files.size() == 1 && got.present_plugin_files[0] == "ftpd.nro", "plugin");
        expect(got.fingerprint_verdict == SdFingerprintVerdict::NotFoundOnSd, "libs are not a layout");
    }
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen" / "lib" / "libounce.so.1", "ounce-lib");
        write_bytes(sd.path / "kaihen" / "lib" / "libstdc++.so.6", "");
        write_bytes(sd.path / "kaihen" / "system.json",
                    R"({"shared_libraries":["libounce.so.1","libstdc++.so.6"]})");
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::MissingLibraries, "empty library");
        expect(got.missing_shared_libraries.size() == 1, "one empty");
        expect(got.missing_shared_libraries.front() == "libstdc++.so.6", "empty name");
    }
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen" / "lib" / "libounce.so.1", "ounce-lib");
        write_bytes(sd.path / "kaihen" / "system.json",
                    R"({"preload":["libounce.so.1",{"path":"kaihen/lib/missing.so"}]})");
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::MissingLibraries, "missing path object");
        expect(got.missing_shared_libraries.size() == 1, "one missing");
        expect(got.missing_shared_libraries.front() == "kaihen/lib/missing.so", "missing path");
    }
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen" / "lib" / "libounce.so.1", "ounce-lib");
        write_bytes(sd.path / "kaihen" / "system.json",
                    R"({"libraries":["../libounce.so.1"]})");
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::MissingLibraries, "dotdot rejected");
        expect(got.missing_shared_libraries.front() == "../libounce.so.1", "dotdot recorded");
    }
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen" / "system.json", "{ not json");
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::MalformedJson, "bad json");
        expect(!got.system_json_error.empty(), "json error");
    }
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen" / "system.json", "[1,2,3]");
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::MalformedJson, "array root");
    }
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen" / "system.json", R"({"libraries":[1]})");
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::MalformedJson, "number entry");
    }
}

void test_runtime_formatting() {
    KaihenDiagnosticsReport report;
    report.runtime.queried = true;
    report.runtime.ro_session_available = true;
    report.runtime.hen_session_available = true;
    report.runtime.protocol_version = 13;
    report.runtime.compiled_protocol_version = 7;
    report.runtime.published_plugins = {"ftpd", "sys-clk"};
    report.sd.fingerprint_verdict = SdFingerprintVerdict::MatchedRelease;
    report.sd.matched_tags = {"20261128.1"};
    report.sd.latest_upstream_tag = "20261128.1";
    report.sd.upstream_comparison = KaihenUpstreamComparison::UpToDate;
    report.sd.hbmenu_status = HbmenuStatus::OfficialMatch;
    report.sd.hbmenu_rel_path = "hbmenu.nro";
    report.sd.system_json_status = SystemJsonStatus::Valid;
    report.sd.declared_shared_libraries = {"libounce.so.1", "libstdc++.so.6"};

    const auto runtime = report.format_runtime_summary();
    expect(runtime.find("active") != std::string::npos, "active");
    expect(runtime.find("protocol 13") != std::string::npos, "protocol");
    expect(runtime.find("compiled 7") != std::string::npos, "compiled");
    expect(runtime.find("ftpd, sys-clk") != std::string::npos, "plugins");
    expect(runtime.find('\xE2') == std::string::npos, "no em dash bytes");

    const auto matched = report.format_matched_release_summary();
    expect(matched.find("20261128.1") != std::string::npos, "summary tag");
    expect(matched.find("official match") != std::string::npos, "summary hbmenu");
    expect(report.format_system_json_summary().find("valid") != std::string::npos, "json summary");

    report.runtime.ro_session_available = false;
    expect(report.format_runtime_summary().find("ldr:ro unavailable") != std::string::npos, "no ro");

    report.runtime.ro_session_available = true;
    report.runtime.initialization_result = 0x4a2;
    expect(report.format_runtime_summary().find("initialization failed") != std::string::npos, "init");
    expect(report.format_runtime_summary().find("1186") != std::string::npos, "init code");

    KaihenDiagnosticsReport idle;
    expect(idle.format_runtime_summary().find("not queried") != std::string::npos, "idle");
}

void test_catalog_unavailable_and_bootstrap() {
    ScratchDirectory sd;
    write_bytes(sd.path / "kaihen" / "bin" / "hen" / "main", "something");
    write_bytes(sd.path / "bootstrap.bin", "do-not-care");
    KaihenMetadata empty;
    const auto got = inspect_kaihen_sd_diagnostics(empty, sd.path);
    expect(got.fingerprint_verdict == SdFingerprintVerdict::CatalogUnavailable, "empty catalog");
    expect(got.detected_layout == KaihenLayout::SdcardPrefixed, "bin dir counts");

    KaihenMetadata ignored_bootstrap;
    KaihenReleaseFingerprint release;
    release.tag = "20261128.1";
    release.layout = KaihenLayout::SdcardPrefixed;
    release.required_files.emplace("kaihen/bin/hen/main", sha256_hex("something"));
    release.required_files.emplace("bootstrap.bin", sha256_hex("do-not-care"));
    release.optional_files.emplace("hbmenu.nro", sha256_hex("menu"));
    ignored_bootstrap.releases.push_back(release);
    write_bytes(sd.path / "hbmenu.nro", "menu");
    const auto matched = inspect_kaihen_sd_diagnostics(ignored_bootstrap, sd.path);
    expect(matched.fingerprint_verdict == SdFingerprintVerdict::ModifiedOrUnknown,
           "bootstrap is never accepted as a required match");
}

} // namespace

int main() {
    const auto catalog = load_embedded();
    test_latest_and_previous(catalog);
    test_legacy(catalog);
    test_missing_hbmenu_stays_matched(catalog);
    test_hbmenu_disambiguates(catalog);
    test_ambiguous_without_official_hbmenu(catalog);
    test_modified_and_empty(catalog);
    test_system_json(catalog);
    test_runtime_formatting();
    test_catalog_unavailable_and_bootstrap();
    std::cout << "kaiHEN diagnostics tests passed.\n";
    return 0;
}
