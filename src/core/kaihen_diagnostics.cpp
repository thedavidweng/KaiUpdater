#include "kaiupdater/kaihen_diagnostics.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <utility>

#include "kaiupdater/fs_utils.hpp"
#include "kaiupdater/repo_config.hpp"
#include "kaiupdater/sha256.hpp"
#include "kaiupdater/version.hpp"
#include "yyjson.h"

namespace kaiupdater {
namespace {

constexpr std::size_t kMaxSystemJsonBytes = 256u * 1024u;
constexpr std::size_t kMaxSystemJsonComponents = 32;
constexpr std::size_t kMaxSystemJsonFiles = 128;

constexpr std::string_view kPrefixedCorePaths[] = {
    "kaihen/bin/game/main",
    "kaihen/bin/hen/main",
    "kaihen/bin/ro/main",
};

constexpr std::string_view kFlatLegacyCorePaths[] = {
    "game/main",
    "hen/main",
    "ro/main",
};

char ascii_lower(char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

std::string lower_ascii(std::string_view text) {
    std::string lower(text);
    std::ranges::transform(lower, lower.begin(), ascii_lower);
    return lower;
}

bool valid_hex64(std::string_view hex) {
    return hex.size() == 64 && std::ranges::all_of(hex, [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    });
}

bool hex_equal(std::string_view actual, std::string_view expected) {
    return actual.size() == expected.size() && lower_ascii(actual) == lower_ascii(expected);
}

bool regular_non_symlink_file(const std::filesystem::path& path) {
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    return !ec && !std::filesystem::is_symlink(status) && std::filesystem::is_regular_file(status);
}

bool directory_exists(const std::filesystem::path& path) {
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    return !ec && !std::filesystem::is_symlink(status) && std::filesystem::is_directory(status);
}

bool mentions_bootstrap(std::string_view rel) {
    return lower_ascii(rel).find("bootstrap.bin") != std::string::npos;
}

bool has_control_char(std::string_view text) {
    return std::ranges::any_of(text, [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; });
}

std::span<const std::string_view> core_paths_for_layout(KaihenLayout layout) {
    if (layout == KaihenLayout::SdcardPrefixed) {
        return std::span<const std::string_view>(kPrefixedCorePaths);
    }
    return std::span<const std::string_view>(kFlatLegacyCorePaths);
}

bool has_complete_core_set(const KaihenReleaseFingerprint& release) {
    const auto expected = core_paths_for_layout(release.layout);
    if (release.required_files.size() != expected.size()) return false;
    for (const auto path : expected) {
        const auto it = release.required_files.find(std::string(path));
        if (it == release.required_files.end() || mentions_bootstrap(it->first) || !valid_hex64(it->second)) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> sorted_regular_names(const std::filesystem::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    if (!directory_exists(dir)) return names;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        std::error_code entry_ec;
        const auto st = entry.symlink_status(entry_ec);
        if (entry_ec || std::filesystem::is_symlink(st) || !std::filesystem::is_regular_file(st)) continue;
        names.push_back(entry.path().filename().string());
    }
    std::ranges::sort(names);
    return names;
}

class DigestCache {
public:
    explicit DigestCache(std::filesystem::path root) : root_(std::move(root)) {}

    const std::string* get(std::string_view rel) {
        const auto inserted = cache_.try_emplace(std::string(rel), std::nullopt);
        auto& slot = inserted.first->second;
        if (!inserted.second) return slot ? &*slot : nullptr;
        if (mentions_bootstrap(rel)) return nullptr;

        const auto path = resolve_sdmc_path(rel, root_);
        if (!has_safe_sdmc_path(path, root_) || !regular_non_symlink_file(path)) return nullptr;
        std::string hex;
        std::string error;
        if (!sha256_file(path, hex, error)) return nullptr;
        slot = std::move(hex);
        return &*slot;
    }

private:
    std::filesystem::path root_;
    std::map<std::string, std::optional<std::string>> cache_;
};

bool required_match(const KaihenReleaseFingerprint& release, DigestCache& cache) {
    if (!has_complete_core_set(release)) return false;
    for (const auto& [rel, expected] : release.required_files) {
        const auto* actual = cache.get(rel);
        if (actual == nullptr || !hex_equal(*actual, expected)) return false;
    }
    return true;
}

std::string present_hbmenu(DigestCache& cache) {
    if (cache.get("hbmenu.nro") != nullptr) return "hbmenu.nro";
    if (cache.get("switch/hbmenu.nro") != nullptr) return "switch/hbmenu.nro";
    return {};
}

void set_hbmenu_provenance(KaihenSdDiagnostics& out,
                           DigestCache& cache,
                           const KaihenMetadata& meta) {
    out.hbmenu_matched_tags.clear();
    const auto rel = present_hbmenu(cache);
    if (rel.empty()) {
        out.hbmenu_status = HbmenuStatus::Missing;
        out.hbmenu_rel_path.clear();
        return;
    }
    out.hbmenu_rel_path = rel;
    if (rel == "hbmenu.nro") {
        const auto* actual = cache.get(rel);
        if (actual != nullptr) {
            for (const auto& release : meta.releases) {
                const auto it = release.optional_files.find("hbmenu.nro");
                if (it != release.optional_files.end() && valid_hex64(it->second) &&
                    hex_equal(*actual, it->second)) {
                    out.hbmenu_matched_tags.push_back(release.tag);
                }
            }
            if (!out.hbmenu_matched_tags.empty()) {
                out.hbmenu_status = HbmenuStatus::OfficialMatch;
                return;
            }
        }
    }
    out.hbmenu_status = HbmenuStatus::CustomOrReplaced;
}

void set_upstream(KaihenSdDiagnostics& out, const std::vector<const KaihenReleaseFingerprint*>& valid_releases) {
    if (valid_releases.empty()) {
        out.upstream_comparison = KaihenUpstreamComparison::Unknown;
        return;
    }
    out.latest_upstream_tag = valid_releases.front()->tag;
    if (out.matched_tags.empty()) {
        out.upstream_comparison = KaihenUpstreamComparison::Unknown;
        return;
    }
    if (out.fingerprint_verdict == SdFingerprintVerdict::Ambiguous &&
        std::ranges::find(out.matched_tags, out.latest_upstream_tag) != out.matched_tags.end()) {
        out.upstream_comparison = KaihenUpstreamComparison::AmbiguousIncludesLatest;
        return;
    }
    const auto cmp = compare_versions(out.matched_tags.front(), out.latest_upstream_tag);
    if (out.fingerprint_verdict == SdFingerprintVerdict::Matched && cmp == VersionComparison::Equal) {
        out.upstream_comparison = KaihenUpstreamComparison::UpToDate;
    } else if (cmp == VersionComparison::RemoteNewer) {
        out.upstream_comparison = KaihenUpstreamComparison::NewerUpstreamAvailable;
    } else {
        out.upstream_comparison = KaihenUpstreamComparison::Unknown;
    }
}

bool safe_kaihen_lib_rel(std::string_view raw, std::string& out_rel) {
    if (raw.empty() || raw.size() > 255 || raw.find('\\') != std::string_view::npos ||
        raw.find(':') != std::string_view::npos || raw.front() == '/' || has_control_char(raw) ||
        mentions_bootstrap(raw)) {
        return false;
    }
    if (!raw.starts_with("kaihen/lib/") || raw.size() <= 11) return false;
    std::size_t start = 0;
    while (start <= raw.size()) {
        const auto slash = raw.find('/', start);
        const auto segment = raw.substr(start, slash == std::string_view::npos ? raw.npos : slash - start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    out_rel.assign(raw);
    return true;
}

bool read_required_string(yyjson_val* obj, const char* key, std::size_t max_len, std::string& out) {
    auto* val = yyjson_obj_get(obj, key);
    if (!yyjson_is_str(val)) return false;
    const std::string_view sv(yyjson_get_str(val), yyjson_get_len(val));
    if (sv.empty() || sv.size() > max_len || has_control_char(sv)) return false;
    out.assign(sv);
    return true;
}

void inspect_system_json(KaihenSdDiagnostics& out, const std::filesystem::path& root) {
    const auto path = root / "kaihen" / "system.json";
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    if (ec == std::errc::no_such_file_or_directory || (!ec && !std::filesystem::exists(status))) {
        out.system_json_status = SystemJsonStatus::Missing;
        return;
    }
    if (ec || !has_safe_sdmc_path(path, root) || std::filesystem::is_symlink(status) ||
        !std::filesystem::is_regular_file(status)) {
        out.system_json_status = SystemJsonStatus::Malformed;
        out.system_json_error = "system.json is not a safe regular file";
        return;
    }

    std::string bytes;
    std::string error;
    if (!read_file_bounded(path, kMaxSystemJsonBytes, bytes, error)) {
        out.system_json_status = SystemJsonStatus::Malformed;
        out.system_json_error = error.empty() ? "unable to read system.json" : error;
        return;
    }

    const std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(bytes.data(), bytes.size(), 0), yyjson_doc_free);
    if (!doc) {
        out.system_json_status = SystemJsonStatus::Malformed;
        out.system_json_error = "system.json is not valid JSON";
        return;
    }
    auto* root_val = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root_val)) {
        out.system_json_status = SystemJsonStatus::Malformed;
        out.system_json_error = "system.json root must be an object";
        return;
    }

    auto* version_val = yyjson_obj_get(root_val, "version");
    auto* components_val = yyjson_obj_get(root_val, "components");
    if (version_val == nullptr && components_val == nullptr) {
        out.system_json_status = SystemJsonStatus::Unverified;
        out.system_json_error = "unsupported system.json schema (missing official version and components)";
        return;
    }
    if (!read_required_string(root_val, "version", 128, out.system_json_version)) {
        out.system_json_status = SystemJsonStatus::Malformed;
        out.system_json_error = "system.json version must be a non-empty string";
        return;
    }
    if (!yyjson_is_arr(components_val)) {
        out.system_json_status = SystemJsonStatus::Malformed;
        out.system_json_error = "system.json components must be an array";
        return;
    }
    const std::size_t comp_count = yyjson_arr_size(components_val);
    if (comp_count == 0 || comp_count > kMaxSystemJsonComponents) {
        out.system_json_status = SystemJsonStatus::Malformed;
        out.system_json_error = comp_count == 0
            ? "system.json components array must not be empty"
            : "system.json exceeds maximum component count";
        return;
    }

    struct DeclaredFile {
        std::string rel;
        std::string sha256;
        std::optional<std::uint64_t> size;
    };
    std::vector<DeclaredFile> declared_files;
    std::set<std::string> seen_paths;

    std::size_t ci = 0;
    std::size_t cc = 0;
    yyjson_val* comp_item = nullptr;
    yyjson_arr_foreach(components_val, ci, cc, comp_item) {
        if (!yyjson_is_obj(comp_item)) {
            out.system_json_status = SystemJsonStatus::Malformed;
            out.system_json_error = "component entry in system.json must be an object";
            return;
        }
        KaihenSystemComponent comp;
        if (!read_required_string(comp_item, "name", 128, comp.name) ||
            !read_required_string(comp_item, "version", 128, comp.version)) {
            out.system_json_status = SystemJsonStatus::Malformed;
            out.system_json_error = "component entry requires non-empty name and version";
            return;
        }
        auto* files_val = yyjson_obj_get(comp_item, "files");
        if (!yyjson_is_arr(files_val) || yyjson_arr_size(files_val) == 0) {
            out.system_json_status = SystemJsonStatus::Malformed;
            out.system_json_error = "component files must be a non-empty array";
            return;
        }
        out.declared_components.push_back(std::move(comp));

        std::size_t fi = 0;
        std::size_t fc = 0;
        yyjson_val* file_item = nullptr;
        yyjson_arr_foreach(files_val, fi, fc, file_item) {
            if (declared_files.size() >= kMaxSystemJsonFiles) {
                out.system_json_status = SystemJsonStatus::Malformed;
                out.system_json_error = "system.json exceeds maximum declared file count";
                return;
            }
            if (!yyjson_is_obj(file_item)) {
                out.system_json_status = SystemJsonStatus::Malformed;
                out.system_json_error = "component file entry must be an object";
                return;
            }
            std::string raw_path;
            std::string normalized_rel;
            if (!read_required_string(file_item, "path", 255, raw_path) ||
                !safe_kaihen_lib_rel(raw_path, normalized_rel) ||
                !seen_paths.insert(lower_ascii(normalized_rel)).second) {
                out.system_json_status = SystemJsonStatus::Malformed;
                out.system_json_error = "invalid, duplicate, or unsafe library path in system.json";
                return;
            }
            std::string expected_sha;
            if (!read_required_string(file_item, "sha256", 64, expected_sha) || !valid_hex64(expected_sha)) {
                out.system_json_status = SystemJsonStatus::Malformed;
                out.system_json_error = "file entry in system.json requires a 64-char SHA-256 hex digest";
                return;
            }
            std::optional<std::uint64_t> expected_size;
            if (auto* size_val = yyjson_obj_get(file_item, "size")) {
                if (!yyjson_is_uint(size_val) || yyjson_get_uint(size_val) == 0) {
                    out.system_json_status = SystemJsonStatus::Malformed;
                    out.system_json_error = "file entry size in system.json must be a positive integer";
                    return;
                }
                expected_size = yyjson_get_uint(size_val);
            }
            out.declared_shared_libraries.push_back(normalized_rel);
            declared_files.push_back(DeclaredFile{std::move(normalized_rel), lower_ascii(expected_sha), expected_size});
        }
    }

    for (const auto& entry : declared_files) {
        const auto full_path = resolve_sdmc_path(entry.rel, root);
        if (!has_safe_sdmc_path(full_path, root) || !regular_non_symlink_file(full_path)) {
            out.missing_shared_libraries.push_back(entry.rel);
            continue;
        }
        std::error_code file_ec;
        const auto actual_size = std::filesystem::file_size(full_path, file_ec);
        if (file_ec || actual_size == 0) {
            out.missing_shared_libraries.push_back(entry.rel);
            continue;
        }
        if (entry.size && actual_size != *entry.size) {
            out.mismatched_shared_libraries.push_back(entry.rel);
            continue;
        }
        std::string actual_sha;
        std::string sha_err;
        if (!sha256_file(full_path, actual_sha, sha_err) || !hex_equal(actual_sha, entry.sha256)) {
            out.mismatched_shared_libraries.push_back(entry.rel);
        }
    }

    if (!out.missing_shared_libraries.empty() || !out.mismatched_shared_libraries.empty()) {
        out.system_json_status = SystemJsonStatus::ChecksumMismatch;
        out.system_json_error = "shared library verification failed against system.json";
    } else {
        out.system_json_status = SystemJsonStatus::Verified;
    }
}

const char* verdict_label(SdFingerprintVerdict verdict) {
    switch (verdict) {
    case SdFingerprintVerdict::Missing: return "missing";
    case SdFingerprintVerdict::Mixed: return "mixed";
    case SdFingerprintVerdict::Unknown: return "unknown";
    case SdFingerprintVerdict::Matched: return "matched";
    case SdFingerprintVerdict::Ambiguous: return "ambiguous";
    }
    return "unknown";
}

const char* hbmenu_label(HbmenuStatus status) {
    switch (status) {
    case HbmenuStatus::Missing: return "missing";
    case HbmenuStatus::OfficialMatch: return "official match";
    case HbmenuStatus::CustomOrReplaced: return "custom or replaced";
    }
    return "unknown";
}

const char* upstream_label(KaihenUpstreamComparison comparison) {
    switch (comparison) {
    case KaihenUpstreamComparison::UpToDate: return "up to date";
    case KaihenUpstreamComparison::AmbiguousIncludesLatest: return "ambiguous, includes latest";
    case KaihenUpstreamComparison::NewerUpstreamAvailable: return "newer upstream available";
    case KaihenUpstreamComparison::Unknown: return "unknown";
    }
    return "unknown";
}

const char* system_json_label(SystemJsonStatus status) {
    switch (status) {
    case SystemJsonStatus::Unverified: return "unverified";
    case SystemJsonStatus::Missing: return "missing";
    case SystemJsonStatus::Malformed: return "malformed";
    case SystemJsonStatus::ChecksumMismatch: return "checksum_mismatch";
    case SystemJsonStatus::Verified: return "verified";
    }
    return "unverified";
}

std::string join_delim(const std::vector<std::string>& items, std::string_view delim) {
    std::string text;
    for (const auto& item : items) {
        if (!text.empty()) text += delim;
        text += item;
    }
    return text;
}

} // namespace

std::string KaihenDiagnosticsReport::format_matched_release_summary() const {
    if (!sd.inspected && sd.matched_tags.empty() && !sd.detected_layout) {
        return "kaiHEN core: verifying SD installation...";
    }
    std::string text = "kaiHEN core: ";
    text += verdict_label(sd.fingerprint_verdict);
    if (!sd.matched_tags.empty()) {
        text += " (" + join_delim(sd.matched_tags, " / ") + ")";
    } else if (!sd.core_state_detail.empty()) {
        text += " (" + sd.core_state_detail + ")";
    }
    if (sd.detected_layout) {
        text += *sd.detected_layout == KaihenLayout::SdcardPrefixed
            ? "\nLayout: sdcard_prefixed" : "\nLayout: flat_legacy";
    }
    text += "\nhbmenu.nro: ";
    text += hbmenu_label(sd.hbmenu_status);
    if (!sd.hbmenu_rel_path.empty()) {
        text += " (" + sd.hbmenu_rel_path;
        if (!sd.hbmenu_matched_tags.empty()) {
            text += ", release " + join_delim(sd.hbmenu_matched_tags, " / ");
        }
        text += ")";
    }
    text += "\nUpstream: ";
    text += upstream_label(sd.upstream_comparison);
    if (!sd.latest_upstream_tag.empty()) {
        text += " (latest " + sd.latest_upstream_tag + ")";
    }
    text += ".";
    return text;
}

std::string KaihenDiagnosticsReport::format_runtime_summary() const {
    if (!runtime.queried) return "kaiHEN runtime: not queried.";
    const bool available = runtime.ro_session_available && runtime.hen_session_available && runtime.raw_rc == 0;
    std::string text = available && runtime.initialization_result == 0 ?
        "kaiHEN runtime: active" : "kaiHEN runtime: unavailable";
    if (available) {
        text += "\nHEN PID " + std::to_string(runtime.process_id) +
                ", protocol " + std::to_string(runtime.protocol_version) +
                " (compiled " + std::to_string(runtime.compiled_protocol_version) + ")";
        text += "\nInitialization Result: " + std::to_string(runtime.initialization_result);
        if (runtime.initialization_result != 0) text += " (initialization failed)";
    } else {
        if (!runtime.ro_session_available) text += " (ldr:ro unavailable)";
        text += ". Compiled protocol " + std::to_string(runtime.compiled_protocol_version);
        if (runtime.raw_rc != 0) text += ", IPC Result " + std::to_string(runtime.raw_rc);
    }
    if (!runtime.status_note.empty()) text += "\n" + runtime.status_note;
    if (runtime.hen_session_available) {
        text += "\nActive IPC plugins: ";
        text += runtime.published_plugins.empty() ? "none reported" : join_delim(runtime.published_plugins, ", ");
    }
    return text;
}

std::string KaihenDiagnosticsReport::format_system_json_summary() const {
    if (!sd.inspected && sd.system_json_status == SystemJsonStatus::Unverified &&
        sd.declared_shared_libraries.empty() && sd.system_json_error.empty()) {
        return "sdmc:/kaihen/system.json: unverified (verifying on background worker...).";
    }
    std::string text = "sdmc:/kaihen/system.json: ";
    text += system_json_label(sd.system_json_status);
    if (!sd.system_json_version.empty()) {
        text += " (version " + sd.system_json_version + ")";
    }
    text += ".";
    if (!sd.declared_components.empty()) {
        text += "\nComponents: ";
        for (std::size_t i = 0; i < sd.declared_components.size(); ++i) {
            if (i != 0) text += ", ";
            text += sd.declared_components[i].name + " " + sd.declared_components[i].version;
        }
    }
    if (!sd.declared_shared_libraries.empty()) {
        text += "\nDeclared files: " + join_delim(sd.declared_shared_libraries, ", ");
    }
    if (!sd.missing_shared_libraries.empty()) {
        text += "\nMissing files: " + join_delim(sd.missing_shared_libraries, ", ");
    }
    if (!sd.mismatched_shared_libraries.empty()) {
        text += "\nChecksum/size mismatch: " + join_delim(sd.mismatched_shared_libraries, ", ");
    }
    if (!sd.system_json_error.empty() &&
        (sd.system_json_status == SystemJsonStatus::Malformed ||
         sd.system_json_status == SystemJsonStatus::Unverified)) {
        text += " " + sd.system_json_error;
        if (text.back() != '.') text += '.';
    }
    text += "\nsdmc:/kaihen/lib/: ";
    text += sd.present_lib_files.empty() ? "none" : join_delim(sd.present_lib_files, ", ");
    text += "\nsdmc:/kaihen/plugins/: ";
    text += sd.present_plugin_files.empty() ? "none" : join_delim(sd.present_plugin_files, ", ");
    return text;
}

KaihenSdDiagnostics inspect_kaihen_sd_diagnostics(const KaihenMetadata& kaihen_meta,
                                                  const std::filesystem::path& sdmc_root) {
    KaihenSdDiagnostics out;
    out.inspected = true;
    DigestCache cache(sdmc_root);

    out.present_lib_files = sorted_regular_names(sdmc_root / "kaihen" / "lib");
    out.present_plugin_files = sorted_regular_names(sdmc_root / "kaihen" / "plugins");
    inspect_system_json(out, sdmc_root);
    set_hbmenu_provenance(out, cache, kaihen_meta);

    std::vector<const KaihenReleaseFingerprint*> valid_releases;
    for (const auto& release : kaihen_meta.releases) {
        if (has_complete_core_set(release)) valid_releases.push_back(&release);
    }
    if (!valid_releases.empty()) {
        out.latest_upstream_tag = valid_releases.front()->tag;
    }

    std::size_t prefixed_present = 0;
    std::vector<std::string> prefixed_missing;
    for (const auto rel : kPrefixedCorePaths) {
        if (cache.get(rel) != nullptr) ++prefixed_present;
        else prefixed_missing.emplace_back(rel);
    }

    std::size_t legacy_present = 0;
    std::vector<std::string> legacy_missing;
    for (const auto rel : kFlatLegacyCorePaths) {
        if (cache.get(rel) != nullptr) ++legacy_present;
        else legacy_missing.emplace_back(rel);
    }

    if (prefixed_present > 0 && legacy_present > 0) {
        out.fingerprint_verdict = SdFingerprintVerdict::Mixed;
        out.core_state_detail = "both sdcard_prefixed and flat_legacy core files exist on SD";
        set_upstream(out, valid_releases);
        return out;
    }

    if (prefixed_present == 0 && legacy_present == 0) {
        if (directory_exists(sdmc_root / "kaihen" / "bin")) {
            out.detected_layout = KaihenLayout::SdcardPrefixed;
        }
        out.fingerprint_verdict = SdFingerprintVerdict::Missing;
        return out;
    }

    const bool use_prefixed = prefixed_present > 0;
    out.detected_layout = use_prefixed ? KaihenLayout::SdcardPrefixed : KaihenLayout::FlatLegacy;
    const std::size_t present_count = use_prefixed ? prefixed_present : legacy_present;
    const auto expected_paths = core_paths_for_layout(*out.detected_layout);

    if (present_count < expected_paths.size()) {
        out.missing_core_files = use_prefixed ? std::move(prefixed_missing) : std::move(legacy_missing);
        out.fingerprint_verdict = SdFingerprintVerdict::Missing;
        out.core_state_detail = "missing required core components: " + join_delim(out.missing_core_files, ", ");
        return out;
    }

    if (valid_releases.empty()) {
        out.fingerprint_verdict = SdFingerprintVerdict::Unknown;
        out.core_state_detail = "catalog fingerprints unavailable";
        return out;
    }

    std::vector<const KaihenReleaseFingerprint*> req_matches;
    for (const auto* release : valid_releases) {
        if (release->layout == *out.detected_layout && required_match(*release, cache)) {
            req_matches.push_back(release);
        }
    }

    if (req_matches.size() == 1) {
        out.fingerprint_verdict = SdFingerprintVerdict::Matched;
        out.matched_tags = {req_matches.front()->tag};
        set_upstream(out, valid_releases);
        return out;
    }

    if (req_matches.size() > 1) {
        out.fingerprint_verdict = SdFingerprintVerdict::Ambiguous;
        for (const auto* release : req_matches) out.matched_tags.push_back(release->tag);
        set_upstream(out, valid_releases);
        return out;
    }

    // All 3 required core files exist, yet no single release matched all 3 together.
    // If every component matches at least one known release for this layout, the core
    // installation mixes files across official releases; otherwise at least one hash is unknown.
    bool all_components_known = true;
    bool any_layout_release = false;
    for (const auto rel : expected_paths) {
        const auto* actual = cache.get(rel);
        bool known = false;
        for (const auto* release : valid_releases) {
            if (release->layout != *out.detected_layout) continue;
            any_layout_release = true;
            const auto it = release->required_files.find(std::string(rel));
            if (it != release->required_files.end() && actual != nullptr && hex_equal(*actual, it->second)) {
                known = true;
                break;
            }
        }
        if (!known) {
            all_components_known = false;
            break;
        }
    }

    if (any_layout_release && all_components_known) {
        out.fingerprint_verdict = SdFingerprintVerdict::Mixed;
        out.core_state_detail = "core components match different official releases";
    } else {
        out.fingerprint_verdict = SdFingerprintVerdict::Unknown;
        out.core_state_detail = any_layout_release
            ? "unrecognized or modified core component hash"
            : "no catalog fingerprints for detected layout";
    }
    set_upstream(out, valid_releases);
    return out;
}

} // namespace kaiupdater
