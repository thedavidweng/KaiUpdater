#include "kaiupdater/catalog_client.hpp"
#include "kaiupdater/fs_utils.hpp"
#include "kaiupdater/kaihen_diagnostics.hpp"
#include "kaiupdater/sha256.hpp"
#include "yyjson.h"

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Matched, "20261128.1 match");
        expect(got.detected_layout == KaihenLayout::SdcardPrefixed, "prefixed layout");
        expect_tags(got, {"20261128.1"});
        expect(got.upstream_comparison == KaihenUpstreamComparison::UpToDate, "latest is current");
        expect(got.hbmenu_status == HbmenuStatus::OfficialMatch, "official hbmenu");
        expect(got.hbmenu_rel_path == "hbmenu.nro", "hbmenu path");
        expect(got.hbmenu_matched_tags == std::vector<std::string>{"20261128.1"}, "hbmenu tag");
        expect(got.system_json_status == SystemJsonStatus::Missing, "no system.json");
    }
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261128"}, false);
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Matched, "20261128 match");
        expect_tags(got, {"20261128"});
        expect(got.upstream_comparison == KaihenUpstreamComparison::NewerUpstreamAvailable,
               "20261128 is behind 20261128.1");
        expect(got.latest_upstream_tag == "20261128.1", "latest tag");
        expect(got.hbmenu_status == HbmenuStatus::Missing, "hbmenu missing on 20261128");
    }
}

void test_hbmenu_never_narrows_ambiguous_core(const CatalogSnapshot& catalog) {
    // Both 20261127.1 + 20261127 and 20261117.1 + 20261117b share identical core fingerprints.
    // Even when hbmenu.nro matches only .1, core verdict MUST remain Ambiguous with both tags!
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261127.1"}, true);
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Ambiguous,
               "hbmenu must never narrow ambiguous core release candidates");
        expect_tags(got, {"20261127.1", "20261127"});
        expect(got.hbmenu_status == HbmenuStatus::OfficialMatch, "hbmenu still reported independently");
        expect(got.hbmenu_matched_tags == std::vector<std::string>{"20261127.1"}, "hbmenu release tag");
    }
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261117.1"}, true);
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.detected_layout == KaihenLayout::FlatLegacy, "flat legacy layout");
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Ambiguous, "legacy identical core stays ambiguous");
        expect_tags(got, {"20261117.1", "20261117b"});
        expect(got.upstream_comparison == KaihenUpstreamComparison::NewerUpstreamAvailable, "legacy is older");
        expect(got.hbmenu_status == HbmenuStatus::OfficialMatch, "legacy official hbmenu");
        expect(got.hbmenu_matched_tags == std::vector<std::string>{"20261117.1"}, "legacy hbmenu tag");
    }
}

void test_independently_replaced_and_missing_hbmenu(const CatalogSnapshot& catalog) {
    {
        // Missing hbmenu.nro keeps single core match intact.
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261128.1"}, false);
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Matched, "missing hbmenu still matches");
        expect_tags(got, {"20261128.1"});
        expect(got.hbmenu_status == HbmenuStatus::Missing, "hbmenu missing");
        expect(got.upstream_comparison == KaihenUpstreamComparison::UpToDate, "still current");
    }
    {
        // Core is 20261128.1, while hbmenu.nro on SD is from older official release 20261127.1!
        ScratchDirectory sd;
        auto meta = planted_catalog(catalog, sd.path, {"20261128.1"}, false);
        for (auto& rel : meta.releases) {
            if (rel.tag == "20261127.1") {
                write_bytes(sd.path / "hbmenu.nro", "hbmenu-from-20261127.1");
                rel.optional_files["hbmenu.nro"] = sha256_hex("hbmenu-from-20261127.1");
            }
        }
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Matched, "core still matches 20261128.1");
        expect_tags(got, {"20261128.1"});
        expect(got.hbmenu_status == HbmenuStatus::OfficialMatch, "older official hbmenu recognized");
        expect(got.hbmenu_matched_tags == std::vector<std::string>{"20261127.1"}, "independent hbmenu provenance");
    }
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261127"}, false);
        write_bytes(sd.path / "hbmenu.nro", "custom-homebrew-menu");
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Ambiguous, "custom hbmenu ambiguous");
        expect_tags(got, {"20261127.1", "20261127"});
        expect(got.hbmenu_status == HbmenuStatus::CustomOrReplaced, "custom hbmenu");
        expect(got.hbmenu_rel_path == "hbmenu.nro", "custom path");
    }
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261127"}, false);
        write_bytes(sd.path / "switch" / "hbmenu.nro", "custom-under-switch");
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Ambiguous, "switch hbmenu ambiguous");
        expect(got.hbmenu_status == HbmenuStatus::CustomOrReplaced, "switch hbmenu custom");
        expect(got.hbmenu_rel_path == "switch/hbmenu.nro", "switch hbmenu path");
    }
}

void test_missing_mixed_and_unknown_core_states(const CatalogSnapshot& catalog) {
    // 1. Unknown: all 3 core files exist, one has unrecognized modified bytes.
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261128.1"}, false);
        write_bytes(sd.path / "kaihen" / "bin" / "hen" / "main", "modified-hen-main");
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Unknown, "modified hen/main -> unknown");
        expect(got.detected_layout == KaihenLayout::SdcardPrefixed, "still prefixed");
        expect(got.matched_tags.empty(), "no tags");
        expect(got.upstream_comparison == KaihenUpstreamComparison::Unknown, "unknown upstream");
    }
    // 2. Mixed: all 3 core files exist, combining ro/main from 20261127.1 with hen/main from 20261128.1!
    {
        ScratchDirectory sd;
        auto meta = catalog.kaihen;
        write_bytes(sd.path / "kaihen/bin/game/main", "shared-game");
        write_bytes(sd.path / "kaihen/bin/ro/main", "ro-from-20261127.1");
        write_bytes(sd.path / "kaihen/bin/hen/main", "hen-from-20261128.1");
        for (auto& rel : meta.releases) {
            if (rel.tag == "20261128.1") {
                rel.required_files["kaihen/bin/game/main"] = sha256_hex("shared-game");
                rel.required_files["kaihen/bin/ro/main"] = sha256_hex("ro-from-20261128.1");
                rel.required_files["kaihen/bin/hen/main"] = sha256_hex("hen-from-20261128.1");
            } else if (rel.tag == "20261127.1") {
                rel.required_files["kaihen/bin/game/main"] = sha256_hex("shared-game");
                rel.required_files["kaihen/bin/ro/main"] = sha256_hex("ro-from-20261127.1");
                rel.required_files["kaihen/bin/hen/main"] = sha256_hex("hen-from-20261127.1");
            }
        }
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Mixed, "cross-release core -> mixed");
        expect(got.matched_tags.empty(), "mixed has no single matched tag");
    }
    // 3. Mixed: both sdcard_prefixed and flat_legacy core files present on SD simultaneously.
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261128.1"}, false);
        write_bytes(sd.path / "ro" / "main", "legacy-ro-leftover");
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Mixed, "dual layout -> mixed");
    }
    // 4. Missing required core component (partial SD core: game/main deleted).
    {
        ScratchDirectory sd;
        const auto meta = planted_catalog(catalog, sd.path, {"20261128.1"}, false);
        assert(std::filesystem::remove(sd.path / "kaihen/bin/game/main"));
        const auto got = inspect_kaihen_sd_diagnostics(meta, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Missing, "incomplete core -> missing");
        expect(got.missing_core_files == std::vector<std::string>{"kaihen/bin/game/main"}, "missing game/main listed");
    }
    // 5. Missing: empty SD card.
    {
        ScratchDirectory sd;
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.fingerprint_verdict == SdFingerprintVerdict::Missing, "empty sd");
        expect(!got.detected_layout.has_value(), "no layout");
        expect(got.hbmenu_status == HbmenuStatus::Missing, "empty hbmenu");
        expect(got.system_json_status == SystemJsonStatus::Missing, "empty system.json");
    }
}

void test_official_20261128_1_system_json_fixture(const CatalogSnapshot& catalog) {
    std::string raw_fixture;
    std::string err;
    assert(read_file_bounded("tests/fixtures/kaihen_20261128_1_system.json", 65536, raw_fixture, err));

    // 1. Verbatim upstream 20261128.1 system.json parses cleanly; with absent .so files -> ChecksumMismatch.
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen/system.json", raw_fixture);
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::ChecksumMismatch, "verbatim fixture missing libs");
        expect(got.system_json_version == "20261128.1", "official version");
        expect(got.declared_components.size() == 2, "libounce + ouncevk");
        expect(got.declared_components[0].name == "libounce" && got.declared_components[0].version == "20261127-1",
               "libounce component");
        expect(got.declared_components[1].name == "ouncevk" && got.declared_components[1].version == "20261123.1-1",
               "ouncevk component");
        expect(got.declared_shared_libraries.size() == 8, "8 declared shared libs");
        expect(got.missing_shared_libraries.size() == 8, "all 8 missing when disk empty");
    }

    // 2. Populate all 8 declared paths from the upstream 20261128.1 fixture structure and verify Verified,
    //    then test SHA-256 mismatch, size mismatch, missing file, unsupported schema, and malformed cases.
    {
        ScratchDirectory sd;
        std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
            yyjson_read(raw_fixture.data(), raw_fixture.size(), 0), yyjson_doc_free);
        assert(doc);
        std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> mut(
            yyjson_doc_mut_copy(doc.get(), nullptr), yyjson_mut_doc_free);
        auto* root = yyjson_mut_doc_get_root(mut.get());
        auto* comps = yyjson_mut_obj_get(root, "components");
        std::size_t ci, cc;
        yyjson_mut_val* comp;
        yyjson_mut_arr_foreach(comps, ci, cc, comp) {
            auto* files = yyjson_mut_obj_get(comp, "files");
            std::size_t fi, fc;
            yyjson_mut_val* fobj;
            yyjson_mut_arr_foreach(files, fi, fc, fobj) {
                const std::string rel(yyjson_mut_get_str(yyjson_mut_obj_get(fobj, "path")));
                const std::string payload = "elf-shared-object:" + rel;
                write_bytes(sd.path / rel, payload);
                const std::string hex = sha256_hex(payload);
                yyjson_mut_obj_replace(fobj, yyjson_mut_str(mut.get(), "sha256"),
                                       yyjson_mut_strcpy(mut.get(), hex.c_str()));
                yyjson_mut_obj_replace(fobj, yyjson_mut_str(mut.get(), "size"),
                                       yyjson_mut_uint(mut.get(), payload.size()));
            }
        }
        std::size_t json_len = 0;
        std::unique_ptr<char, decltype(&std::free)> serialized(
            yyjson_mut_write(mut.get(), YYJSON_WRITE_PRETTY, &json_len), std::free);
        assert(serialized);
        const std::string populated_json(serialized.get(), json_len);
        write_bytes(sd.path / "kaihen/system.json", populated_json);
        write_bytes(sd.path / "kaihen/plugins/ftpd.nso", "plugin");

        const auto verified = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(verified.system_json_status == SystemJsonStatus::Verified, "all 8 libs verified");
        expect(verified.missing_shared_libraries.empty(), "0 missing");
        expect(verified.mismatched_shared_libraries.empty(), "0 mismatched");
        expect(verified.present_lib_files.size() == 8, "8 present lib files");
        expect(verified.present_plugin_files == std::vector<std::string>{"ftpd.nso"}, "plugin listed");
        expect(verified.fingerprint_verdict == SdFingerprintVerdict::Missing, "libs alone do not fake core");

        // Same-size 1-byte corruption in libouncevk-gl.so.1 -> ChecksumMismatch
        std::string corrupted = "elf-shared-object:kaihen/lib/libouncevk-gl.so.1";
        corrupted.back() = 'X';
        write_bytes(sd.path / "kaihen/lib/libouncevk-gl.so.1", corrupted);
        const auto sha_bad = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(sha_bad.system_json_status == SystemJsonStatus::ChecksumMismatch, "1-byte corruption detected");
        expect(sha_bad.mismatched_shared_libraries == std::vector<std::string>{"kaihen/lib/libouncevk-gl.so.1"},
               "mismatched file pinpointed");

        // Remove libEGL.so.1 -> ChecksumMismatch with both missing and mismatched tracked
        assert(std::filesystem::remove(sd.path / "kaihen/lib/libEGL.so.1"));
        const auto missing_one = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(missing_one.system_json_status == SystemJsonStatus::ChecksumMismatch, "missing + mismatch");
        expect(missing_one.missing_shared_libraries == std::vector<std::string>{"kaihen/lib/libEGL.so.1"},
               "missing libEGL.so.1");
    }

    // 3. Unsupported schema is reported as Unverified, NEVER Verified!
    for (const std::string_view unsupported : {
             std::string_view{R"({})"},
             std::string_view{R"({"libraries":["libounce.so.1"]})"},
             std::string_view{R"({"schema_version":2,"entries":[]})"},
         }) {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen/lib/libounce.so.1", "ounce-lib");
        write_bytes(sd.path / "kaihen/system.json", unsupported);
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::Unverified, "unsupported schema -> unverified");
        expect(got.system_json_status != SystemJsonStatus::Verified, "never marked verified");
    }

    // 4. Malformed JSON, non-object root, empty components, bad sha256, unsafe traversal path
    for (const std::string_view bad : {
             std::string_view{"{ not json"},
             std::string_view{"[1,2,3]"},
             std::string_view{R"({"version":"20261128.1","components":[]})"},
             std::string_view{R"({"version":"20261128.1","components":[{"name":"x","version":"1","files":[{"path":"kaihen/lib/a.so","sha256":"short"}]}]})"},
             std::string_view{R"({"version":"20261128.1","components":[{"name":"x","version":"1","files":[{"path":"kaihen/lib/../evil.so","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}]})"},
             std::string_view{R"({"version":"20261128.1","components":[{"name":"x","version":"1","files":[{"path":"switch/app.nro","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}]})"},
         }) {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen/system.json", bad);
        const auto got = inspect_kaihen_sd_diagnostics(catalog.kaihen, sd.path);
        expect(got.system_json_status == SystemJsonStatus::Malformed, "malformed system.json");
    }
}

void test_runtime_and_unverified_default_formatting() {
    KaihenDiagnosticsReport uninspected;
    expect(uninspected.sd.system_json_status == SystemJsonStatus::Unverified, "default unverified");
    expect(uninspected.format_system_json_summary().find("unverified") != std::string::npos, "unverified label");

    KaihenDiagnosticsReport report;
    report.runtime.queried = true;
    report.runtime.ro_session_available = true;
    report.runtime.hen_session_available = true;
    report.runtime.protocol_version = 13;
    report.runtime.compiled_protocol_version = 7;
    report.runtime.published_plugins = {"ftpd", "sys-clk"};
    report.sd.inspected = true;
    report.sd.fingerprint_verdict = SdFingerprintVerdict::Matched;
    report.sd.matched_tags = {"20261128.1"};
    report.sd.latest_upstream_tag = "20261128.1";
    report.sd.upstream_comparison = KaihenUpstreamComparison::UpToDate;
    report.sd.hbmenu_status = HbmenuStatus::OfficialMatch;
    report.sd.hbmenu_rel_path = "hbmenu.nro";
    report.sd.hbmenu_matched_tags = {"20261128.1"};
    report.sd.system_json_status = SystemJsonStatus::Verified;
    report.sd.system_json_version = "20261128.1";
    report.sd.declared_components = {{"libounce", "20261127-1"}};
    report.sd.declared_shared_libraries = {"kaihen/lib/libounce.so.1"};

    const auto runtime = report.format_runtime_summary();
    expect(runtime.find("active") != std::string::npos, "active");
    expect(runtime.find("protocol 13") != std::string::npos, "protocol");
    expect(runtime.find("compiled 7") != std::string::npos, "compiled");
    expect(runtime.find("ftpd, sys-clk") != std::string::npos, "plugins");
    expect(runtime.find('\xE2') == std::string::npos, "no em dash bytes");

    const auto matched = report.format_matched_release_summary();
    expect(matched.find("matched (20261128.1)") != std::string::npos, "summary tag");
    expect(matched.find("official match (hbmenu.nro, release 20261128.1)") != std::string::npos, "summary hbmenu");
    expect(report.format_system_json_summary().find("verified (version 20261128.1)") != std::string::npos,
           "verified summary");

    report.runtime.ro_session_available = false;
    expect(report.format_runtime_summary().find("ldr:ro unavailable") != std::string::npos, "no ro");

    report.runtime.ro_session_available = true;
    report.runtime.initialization_result = 0x4a2;
    expect(report.format_runtime_summary().find("initialization failed") != std::string::npos, "init");
    expect(report.format_runtime_summary().find("1186") != std::string::npos, "init code");
}

void test_incomplete_release_and_bootstrap_rejected() {
    ScratchDirectory sd;
    write_bytes(sd.path / "kaihen/bin/game/main", "g");
    write_bytes(sd.path / "kaihen/bin/hen/main", "h");
    write_bytes(sd.path / "kaihen/bin/ro/main", "r");
    write_bytes(sd.path / "bootstrap.bin", "do-not-care");

    KaihenMetadata empty;
    const auto got = inspect_kaihen_sd_diagnostics(empty, sd.path);
    expect(got.fingerprint_verdict == SdFingerprintVerdict::Unknown, "empty catalog -> unknown");
    expect(got.detected_layout == KaihenLayout::SdcardPrefixed, "prefixed layout");

    // Incomplete release fingerprint (only hen/main) or bootstrap.bin must never match.
    KaihenMetadata bad_meta;
    KaihenReleaseFingerprint partial;
    partial.tag = "20261128.1";
    partial.layout = KaihenLayout::SdcardPrefixed;
    partial.required_files.emplace("kaihen/bin/hen/main", sha256_hex("h"));
    bad_meta.releases.push_back(partial);

    KaihenReleaseFingerprint with_boot = partial;
    with_boot.required_files.emplace("kaihen/bin/game/main", sha256_hex("g"));
    with_boot.required_files.emplace("bootstrap.bin", sha256_hex("do-not-care"));
    bad_meta.releases.push_back(with_boot);

    const auto rejected = inspect_kaihen_sd_diagnostics(bad_meta, sd.path);
    expect(rejected.fingerprint_verdict == SdFingerprintVerdict::Unknown,
           "partial or bootstrap fingerprints never match");
}

} // namespace

int main() {
    const auto catalog = load_embedded();
    test_latest_and_previous(catalog);
    test_hbmenu_never_narrows_ambiguous_core(catalog);
    test_independently_replaced_and_missing_hbmenu(catalog);
    test_missing_mixed_and_unknown_core_states(catalog);
    test_official_20261128_1_system_json_fixture(catalog);
    test_runtime_and_unverified_default_formatting();
    test_incomplete_release_and_bootstrap_rejected();
    std::cout << "kaiHEN diagnostics tests passed.\n";
    return 0;
}
