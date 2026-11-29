#include "kaiupdater/kaihen_diagnostics.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <utility>

#include "kaiupdater/fs_utils.hpp"
#include "kaiupdater/repo_config.hpp"
#include "kaiupdater/sha256.hpp"
#include "kaiupdater/version.hpp"
#include "yyjson.h"

namespace kaiupdater {
namespace {

constexpr std::size_t kMaxSystemJsonBytes = 256u * 1024u;

char ascii_lower(char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

std::string lower_ascii(std::string_view text) {
    std::string lower(text);
    std::ranges::transform(lower, lower.begin(), ascii_lower);
    return lower;
}

bool hex_equal(std::string_view actual, std::string_view expected) {
    return actual.size() == expected.size() && lower_ascii(actual) == lower_ascii(expected);
}

bool regular_file(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) && !ec;
}

bool non_empty_file(const std::filesystem::path& path) {
    std::error_code ec;
    if (!regular_file(path)) return false;
    const auto size = std::filesystem::file_size(path, ec);
    return !ec && size > 0;
}

bool directory_exists(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_directory(path, ec) && !ec;
}

bool mentions_bootstrap(std::string_view rel) {
    return lower_ascii(rel).find("bootstrap.bin") != std::string::npos;
}

std::vector<std::string> sorted_regular_names(const std::filesystem::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    if (!directory_exists(dir)) return names;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        std::error_code entry_ec;
        if (!entry.is_regular_file(entry_ec) || entry_ec) continue;
        names.push_back(entry.path().filename().string());
    }
    std::ranges::sort(names);
    return names;
}

// Hashes each unique SD-relative path at most once. A missing or unreadable
// file is cached as nullopt so later releases do not hash it again.
class DigestCache {
public:
    explicit DigestCache(std::filesystem::path root) : root_(std::move(root)) {}

    const std::string* get(std::string_view rel) {
        const auto inserted = cache_.try_emplace(std::string(rel), std::nullopt);
        auto& slot = inserted.first->second;
        if (!inserted.second) return slot ? &*slot : nullptr;
        if (mentions_bootstrap(rel)) return nullptr;

        const auto path = resolve_sdmc_path(rel, root_);
        if (!regular_file(path)) return nullptr;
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
    if (release.required_files.empty()) return false;
    for (const auto& [rel, expected] : release.required_files) {
        const auto* actual = cache.get(rel);
        if (actual == nullptr || !hex_equal(*actual, expected)) return false;
    }
    return true;
}

// At least one optional file must exist and match. Every present optional
// file must match. A missing optional file does not reject the release.
bool optional_narrows(const KaihenReleaseFingerprint& release, DigestCache& cache) {
    bool any_present = false;
    for (const auto& [rel, expected] : release.optional_files) {
        const auto* actual = cache.get(rel);
        if (actual == nullptr) continue;
        any_present = true;
        if (!hex_equal(*actual, expected)) return false;
    }
    return any_present;
}

std::string present_hbmenu(DigestCache& cache) {
    if (cache.get("hbmenu.nro") != nullptr) return "hbmenu.nro";
    if (cache.get("switch/hbmenu.nro") != nullptr) return "switch/hbmenu.nro";
    return {};
}

void set_hbmenu(KaihenSdDiagnostics& out,
                DigestCache& cache,
                const KaihenReleaseFingerprint* official) {
    const auto rel = present_hbmenu(cache);
    if (rel.empty()) {
        out.hbmenu_status = HbmenuStatus::Missing;
        out.hbmenu_rel_path.clear();
        return;
    }
    out.hbmenu_rel_path = rel;
    if (official != nullptr && rel == "hbmenu.nro") {
        const auto it = official->optional_files.find("hbmenu.nro");
        const auto* actual = cache.get(rel);
        if (it != official->optional_files.end() && actual != nullptr && hex_equal(*actual, it->second)) {
            out.hbmenu_status = HbmenuStatus::OfficialMatch;
            return;
        }
    }
    out.hbmenu_status = HbmenuStatus::CustomOrReplaced;
}

void set_upstream(KaihenSdDiagnostics& out, const KaihenMetadata& meta) {
    if (meta.releases.empty()) {
        out.upstream_comparison = KaihenUpstreamComparison::Unknown;
        return;
    }
    out.latest_upstream_tag = meta.releases.front().tag;
    if (out.matched_tags.empty()) {
        out.upstream_comparison = KaihenUpstreamComparison::Unknown;
        return;
    }
    if (out.fingerprint_verdict == SdFingerprintVerdict::AmbiguousReleaseSet &&
        std::ranges::find(out.matched_tags, out.latest_upstream_tag) != out.matched_tags.end()) {
        out.upstream_comparison = KaihenUpstreamComparison::AmbiguousIncludesLatest;
        return;
    }
    const auto cmp = compare_versions(out.matched_tags.front(), out.latest_upstream_tag);
    if (out.fingerprint_verdict == SdFingerprintVerdict::MatchedRelease && cmp == VersionComparison::Equal) {
        out.upstream_comparison = KaihenUpstreamComparison::UpToDate;
    } else if (cmp == VersionComparison::RemoteNewer) {
        out.upstream_comparison = KaihenUpstreamComparison::NewerUpstreamAvailable;
    } else {
        out.upstream_comparison = KaihenUpstreamComparison::Unknown;
    }
}

bool any_regular_under(const std::filesystem::path& dir) {
    std::error_code ec;
    if (!directory_exists(dir)) return false;
    for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code entry_ec;
        if (it->is_regular_file(entry_ec) && !entry_ec) return true;
    }
    return false;
}

std::optional<KaihenLayout> detect_layout(const std::filesystem::path& root) {
    if (directory_exists(root / "kaihen" / "bin") || any_regular_under(root / "kaihen" / "bin")) {
        return KaihenLayout::SdcardPrefixed;
    }
    if (regular_file(root / "hen" / "main") || regular_file(root / "ro" / "main") ||
        regular_file(root / "game" / "main")) {
        return KaihenLayout::FlatLegacy;
    }
    return std::nullopt;
}

bool unsafe_rel(std::string_view path) {
    if (path.empty() || path.find('\\') != std::string_view::npos || path.front() == '/') return true;
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto slash = path.find('/', start);
        const auto segment = path.substr(start, slash == std::string_view::npos ? path.npos : slash - start);
        if (segment.empty() || segment == "." || segment == "..") return true;
        if (slash == std::string_view::npos) return false;
        start = slash + 1;
    }
    return false;
}

std::optional<std::string> library_rel(std::string_view raw) {
    std::string text(raw);
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.erase(text.begin());
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.pop_back();
    if (text.starts_with("sdmc:")) text.erase(0, 5);
    while (!text.empty() && text.front() == '/') text.erase(text.begin());

    const auto lower = lower_ascii(text);
    std::string rel;
    if (text.find('/') == std::string::npos) rel = "kaihen/lib/" + text;
    else if (lower.starts_with("kaihen/lib/") || lower.starts_with("kaihen/")) rel = text;
    else return std::nullopt;
    if (unsafe_rel(rel)) return std::nullopt;
    return rel;
}

void inspect_system_json(KaihenSdDiagnostics& out, const std::filesystem::path& root) {
    const auto path = root / "kaihen" / "system.json";
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec || !exists) {
        out.system_json_status = SystemJsonStatus::Absent;
        return;
    }
    if (!regular_file(path)) {
        out.system_json_status = SystemJsonStatus::MalformedJson;
        out.system_json_error = "system.json is not a regular file";
        return;
    }

    std::string bytes;
    std::string error;
    if (!read_file_bounded(path, kMaxSystemJsonBytes, bytes, error)) {
        out.system_json_status = SystemJsonStatus::MalformedJson;
        out.system_json_error = error.empty() ? "unable to read system.json" : error;
        return;
    }

    const std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(bytes.data(), bytes.size(), 0), yyjson_doc_free);
    if (!doc) {
        out.system_json_status = SystemJsonStatus::MalformedJson;
        out.system_json_error = "system.json is not valid JSON";
        return;
    }
    auto* root_val = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root_val)) {
        out.system_json_status = SystemJsonStatus::MalformedJson;
        out.system_json_error = "system.json root must be an object";
        return;
    }

    yyjson_val* libraries = nullptr;
    for (const char* field : {"libraries", "shared_libraries", "preload"}) {
        auto* candidate = yyjson_obj_get(root_val, field);
        if (candidate == nullptr) continue;
        if (!yyjson_is_arr(candidate)) {
            out.system_json_status = SystemJsonStatus::MalformedJson;
            out.system_json_error = std::string(field) + " must be an array";
            return;
        }
        libraries = candidate;
        break;
    }

    bool missing = false;
    if (libraries != nullptr) {
        std::size_t index = 0;
        std::size_t count = 0;
        yyjson_val* item = nullptr;
        yyjson_arr_foreach(libraries, index, count, item) {
            std::string declared;
            if (yyjson_is_str(item)) {
                declared.assign(yyjson_get_str(item), yyjson_get_len(item));
            } else if (yyjson_is_obj(item)) {
                auto* field = yyjson_obj_get(item, "path");
                if (!yyjson_is_str(field)) field = yyjson_obj_get(item, "name");
                if (!yyjson_is_str(field)) {
                    out.system_json_status = SystemJsonStatus::MalformedJson;
                    out.system_json_error = "library entry must contain path or name";
                    return;
                }
                declared.assign(yyjson_get_str(field), yyjson_get_len(field));
            } else {
                out.system_json_status = SystemJsonStatus::MalformedJson;
                out.system_json_error = "library entry must be a string or object";
                return;
            }
            out.declared_shared_libraries.push_back(declared);
            const auto rel = library_rel(declared);
            if (!rel || !non_empty_file(resolve_sdmc_path(*rel, root))) {
                missing = true;
                out.missing_shared_libraries.push_back(declared);
            }
        }
    }

    if (missing) {
        out.system_json_status = SystemJsonStatus::MissingLibraries;
        out.system_json_error = "one or more declared shared libraries are missing, empty, or unsafe";
    } else {
        out.system_json_status = SystemJsonStatus::Valid;
    }
}

const char* verdict_label(SdFingerprintVerdict verdict) {
    switch (verdict) {
    case SdFingerprintVerdict::NotFoundOnSd: return "not found on SD";
    case SdFingerprintVerdict::CatalogUnavailable: return "catalog unavailable";
    case SdFingerprintVerdict::MatchedRelease: return "matched release";
    case SdFingerprintVerdict::AmbiguousReleaseSet: return "ambiguous release set";
    case SdFingerprintVerdict::ModifiedOrUnknown: return "modified or unknown";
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
    case SystemJsonStatus::Absent: return "absent";
    case SystemJsonStatus::Valid: return "valid";
    case SystemJsonStatus::MissingLibraries: return "missing libraries";
    case SystemJsonStatus::MalformedJson: return "malformed JSON";
    }
    return "unknown";
}

std::string join_comma(const std::vector<std::string>& items) {
    std::string text;
    for (const auto& item : items) {
        if (!text.empty()) text += ", ";
        text += item;
    }
    return text;
}

void hash_catalog_paths(const KaihenMetadata& meta, DigestCache& cache) {
    for (const auto& release : meta.releases) {
        for (const auto& [rel, unused] : release.required_files) {
            (void)unused;
            (void)cache.get(rel);
        }
        for (const auto& [rel, unused] : release.optional_files) {
            (void)unused;
            (void)cache.get(rel);
        }
    }
    (void)cache.get("hbmenu.nro");
    (void)cache.get("switch/hbmenu.nro");
}

} // namespace

std::string KaihenDiagnosticsReport::format_matched_release_summary() const {
    std::string text = "kaiHEN SD: ";
    text += verdict_label(sd.fingerprint_verdict);
    if (!sd.matched_tags.empty()) {
        text += " (";
        for (std::size_t i = 0; i < sd.matched_tags.size(); ++i) {
            if (i != 0) text += " / ";
            text += sd.matched_tags[i];
        }
        text += ")";
    }
    if (sd.detected_layout) {
        text += *sd.detected_layout == KaihenLayout::SdcardPrefixed ? "\nLayout: sdcard_prefixed" : "\nLayout: flat_legacy";
    }
    text += "\nhbmenu.nro: ";
    text += hbmenu_label(sd.hbmenu_status);
    if (!sd.hbmenu_rel_path.empty()) {
        text += " (";
        text += sd.hbmenu_rel_path;
        text += ")";
    }
    text += "\nUpstream: ";
    text += upstream_label(sd.upstream_comparison);
    if (!sd.latest_upstream_tag.empty()) {
        text += " (latest ";
        text += sd.latest_upstream_tag;
        text += ")";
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
        text += runtime.published_plugins.empty() ? "none reported" : join_comma(runtime.published_plugins);
    }
    return text;
}

std::string KaihenDiagnosticsReport::format_system_json_summary() const {
    std::string text = "sdmc:/kaihen/system.json: ";
    text += system_json_label(sd.system_json_status);
    text += ".";
    if (!sd.declared_shared_libraries.empty()) {
        text += " declared ";
        text += join_comma(sd.declared_shared_libraries);
        text += ".";
    }
    if (!sd.missing_shared_libraries.empty()) {
        text += " missing ";
        text += join_comma(sd.missing_shared_libraries);
        text += ".";
    }
    if (!sd.system_json_error.empty() && sd.system_json_status == SystemJsonStatus::MalformedJson) {
        text += " ";
        text += sd.system_json_error;
        if (text.back() != '.') text += '.';
    }
    text += "\nsdmc:/kaihen/lib/: ";
    text += sd.present_lib_files.empty() ? "none" : join_comma(sd.present_lib_files);
    text += "\nsdmc:/kaihen/plugins/: ";
    text += sd.present_plugin_files.empty() ? "none" : join_comma(sd.present_plugin_files);
    return text;
}

KaihenSdDiagnostics inspect_kaihen_sd_diagnostics(const KaihenMetadata& kaihen_meta,
                                                  const std::filesystem::path& sdmc_root) {
    KaihenSdDiagnostics out;
    DigestCache cache(sdmc_root);
    hash_catalog_paths(kaihen_meta, cache);

    out.detected_layout = detect_layout(sdmc_root);
    out.present_lib_files = sorted_regular_names(sdmc_root / "kaihen" / "lib");
    out.present_plugin_files = sorted_regular_names(sdmc_root / "kaihen" / "plugins");
    inspect_system_json(out, sdmc_root);

    if (kaihen_meta.releases.empty()) {
        out.fingerprint_verdict = out.detected_layout ? SdFingerprintVerdict::CatalogUnavailable
                                                      : SdFingerprintVerdict::NotFoundOnSd;
        set_hbmenu(out, cache, nullptr);
        return out;
    }
    out.latest_upstream_tag = kaihen_meta.releases.front().tag;

    if (!out.detected_layout) {
        out.fingerprint_verdict = SdFingerprintVerdict::NotFoundOnSd;
        set_hbmenu(out, cache, nullptr);
        return out;
    }

    std::vector<const KaihenReleaseFingerprint*> req_matches;
    for (const auto& release : kaihen_meta.releases) {
        if (required_match(release, cache)) req_matches.push_back(&release);
    }

    if (req_matches.empty()) {
        out.fingerprint_verdict = SdFingerprintVerdict::ModifiedOrUnknown;
        set_hbmenu(out, cache, nullptr);
        set_upstream(out, kaihen_meta);
        return out;
    }

    if (req_matches.size() == 1) {
        out.fingerprint_verdict = SdFingerprintVerdict::MatchedRelease;
        out.matched_tags = {req_matches.front()->tag};
        set_hbmenu(out, cache, req_matches.front());
        set_upstream(out, kaihen_meta);
        return out;
    }

    std::vector<const KaihenReleaseFingerprint*> opt_matches;
    for (const auto* release : req_matches) {
        if (optional_narrows(*release, cache)) opt_matches.push_back(release);
    }

    if (opt_matches.size() == 1) {
        out.fingerprint_verdict = SdFingerprintVerdict::MatchedRelease;
        out.matched_tags = {opt_matches.front()->tag};
        out.hbmenu_status = HbmenuStatus::OfficialMatch;
        out.hbmenu_rel_path = "hbmenu.nro";
    } else if (opt_matches.size() > 1) {
        out.fingerprint_verdict = SdFingerprintVerdict::AmbiguousReleaseSet;
        for (const auto* release : opt_matches) out.matched_tags.push_back(release->tag);
        set_hbmenu(out, cache, opt_matches.front());
    } else {
        out.fingerprint_verdict = SdFingerprintVerdict::AmbiguousReleaseSet;
        for (const auto* release : req_matches) out.matched_tags.push_back(release->tag);
        set_hbmenu(out, cache, nullptr);
    }
    set_upstream(out, kaihen_meta);
    return out;
}

} // namespace kaiupdater
