#include "kaiupdater/repo_config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>
#include <unordered_set>

#include "yyjson.h"

namespace kaiupdater {

namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char ch : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

bool read_file_text(const std::filesystem::path& path,
                    std::string& out_text,
                    std::string& out_error,
                    std::size_t max_bytes = 4u * 1024u * 1024u) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        out_error = "Cannot stat file: " + path.string();
        return false;
    }
    if (sz > max_bytes) {
        out_error = "File exceeds maximum allowed size: " + path.string();
        return false;
    }
    std::FILE* fp = std::fopen(path.string().c_str(), "rb");
    if (!fp) {
        out_error = "Cannot open file: " + path.string();
        return false;
    }
    out_text.resize(static_cast<std::size_t>(sz));
    if (sz > 0) {
        const std::size_t n = std::fread(out_text.data(), 1, out_text.size(), fp);
        if (n != out_text.size()) {
            std::fclose(fp);
            out_error = "Failed reading file: " + path.string();
            return false;
        }
    }
    std::fclose(fp);
    out_error.clear();
    return true;
}

std::string get_opt_str(yyjson_val* obj, const char* key) {
    yyjson_val* v = yyjson_obj_get(obj, key);
    if (v && yyjson_is_str(v)) {
        const char* s = yyjson_get_str(v);
        const std::size_t len = yyjson_get_len(v);
        return s ? std::string(s, len) : std::string{};
    }
    return {};
}

bool is_valid_repo_segment(std::string_view seg) {
    if (seg.empty() || seg == "." || seg == "..") {
        return false;
    }
    for (const char ch : seg) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (!(std::isalnum(u) || ch == '-' || ch == '_' || ch == '.')) {
            return false;
        }
    }
    return true;
}

} // namespace

bool is_valid_github_repo(std::string_view repo) {
    const std::size_t slash = repo.find('/');
    if (slash == std::string_view::npos || repo.find('/', slash + 1) != std::string_view::npos) {
        return false;
    }
    return is_valid_repo_segment(repo.substr(0, slash)) &&
           is_valid_repo_segment(repo.substr(slash + 1));
}

std::optional<std::string> normalize_sdmc_relative_path(std::string_view raw_path) {
    while (!raw_path.empty() && std::isspace(static_cast<unsigned char>(raw_path.front()))) {
        raw_path.remove_prefix(1);
    }
    while (!raw_path.empty() && std::isspace(static_cast<unsigned char>(raw_path.back()))) {
        raw_path.remove_suffix(1);
    }
    if (raw_path.empty()) {
        return std::nullopt;
    }
    if (raw_path.find('\\') != std::string_view::npos ||
        raw_path.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }

    // Check scheme if present
    if (const std::size_t colon = raw_path.find(':'); colon != std::string_view::npos) {
        const std::string scheme = to_lower_ascii(raw_path.substr(0, colon));
        if (scheme != "sdmc") {
            return std::nullopt;
        }
        raw_path.remove_prefix(colon + 1);
    }

    while (!raw_path.empty() && raw_path.front() == '/') {
        raw_path.remove_prefix(1);
    }
    if (raw_path.empty()) {
        return std::string{}; // sdmc:/ root
    }

    std::vector<std::string_view> segments;
    std::size_t pos = 0;
    while (pos <= raw_path.size()) {
        const std::size_t slash = raw_path.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
            ? raw_path.substr(pos)
            : raw_path.substr(pos, slash - pos);
        if (seg == "..") {
            return std::nullopt;
        }
        if (!seg.empty() && seg != ".") {
            segments.push_back(seg);
        }
        if (slash == std::string_view::npos) {
            break;
        }
        pos = slash + 1;
    }

    std::string out;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (i > 0) out.push_back('/');
        out.append(segments[i]);
    }
    return out;
}

std::filesystem::path resolve_sdmc_path(std::string_view canonical_rel,
                                        const std::filesystem::path& sdmc_root) {
    if (canonical_rel.empty()) {
        return sdmc_root;
    }
    std::filesystem::path out = sdmc_root;
    std::size_t pos = 0;
    while (pos <= canonical_rel.size()) {
        const std::size_t slash = canonical_rel.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
            ? canonical_rel.substr(pos)
            : canonical_rel.substr(pos, slash - pos);
        if (!seg.empty()) {
            out /= std::string(seg);
        }
        if (slash == std::string_view::npos) {
            break;
        }
        pos = slash + 1;
    }
    return out;
}

bool is_protected_path(std::string_view raw_or_rel_path, std::string_view self_nro_rel_path) {
    const auto rel_opt = normalize_sdmc_relative_path(raw_or_rel_path);
    if (!rel_opt.has_value()) {
        return true; // Non-sdmc scheme or traversal is always denied
    }
    const std::string lower = to_lower_ascii(*rel_opt);
    if (lower.empty()) {
        return true; // Do not target sdmc:/ root directly for NRO overwrite
    }

    static constexpr std::string_view kProtectedPrefixes[] = {
        "kaihen",
        "atmosphere",
        "bootloader",
        "hbmenu.nro",
        "switch/hbmenu.nro",
        "config/kaiupdater",
    };
    for (const auto p : kProtectedPrefixes) {
        if (lower == p ||
            (lower.size() > p.size() && lower.compare(0, p.size(), p) == 0 && lower[p.size()] == '/')) {
            return true;
        }
    }

    const std::string self_lower = to_lower_ascii(self_nro_rel_path);
    if (!self_lower.empty() && lower == self_lower) {
        return true;
    }
    return false;
}

bool parse_repos_json(std::string_view json,
                      std::vector<RepositoryEntry>& out_entries,
                      std::string& out_error) {
    out_entries.clear();
    yyjson_read_err err{};
    yyjson_doc* doc = yyjson_read_opts(const_cast<char*>(json.data()), json.size(), 0, nullptr, &err);
    if (!doc) {
        out_error = std::string("Invalid repos.json: ") + (err.msg ? err.msg : "parse error");
        return false;
    }

    yyjson_val* root = yyjson_doc_get_root(doc);
    yyjson_val* apps = yyjson_is_obj(root) ? yyjson_obj_get(root, "apps") : nullptr;
    if (!apps || !yyjson_is_arr(apps)) {
        yyjson_doc_free(doc);
        out_error = "repos.json must contain an 'apps' array";
        return false;
    }

    std::unordered_set<std::string> seen_targets;
    std::size_t idx = 0;
    std::size_t max = 0;
    yyjson_val* item = nullptr;
    yyjson_arr_foreach(apps, idx, max, item) {
        if (!yyjson_is_obj(item)) {
            yyjson_doc_free(doc);
            out_error = "repos.json entry #" + std::to_string(idx) + " must be an object";
            return false;
        }

        RepositoryEntry entry;
        entry.name = get_opt_str(item, "name");
        entry.repo = get_opt_str(item, "repo");
        entry.asset = get_opt_str(item, "asset");
        entry.sha256_asset = get_opt_str(item, "sha256_asset");

        if (entry.name.empty() || entry.asset.empty() || !is_valid_github_repo(entry.repo)) {
            yyjson_doc_free(doc);
            out_error = "repos.json entry #" + std::to_string(idx) + " has invalid name, repo, or asset";
            return false;
        }

        yyjson_val* pre_val = yyjson_obj_get(item, "prerelease");
        if (pre_val && yyjson_is_bool(pre_val)) {
            entry.prerelease = yyjson_get_bool(pre_val);
        }

        const std::string type_str = to_lower_ascii(get_opt_str(item, "type"));
        if (type_str.empty() || type_str == "nro") {
            entry.type = PackageType::Nro;
            entry.target = get_opt_str(item, "target");
            const auto rel = normalize_sdmc_relative_path(entry.target);
            if (!rel.has_value() || rel->empty()) {
                yyjson_doc_free(doc);
                out_error = "repos.json entry '" + entry.name + "' has invalid target path";
                return false;
            }
            entry.canonical_target_rel = *rel;
        } else if (type_str == "zip") {
            entry.type = PackageType::Zip;
            entry.extract_to = get_opt_str(item, "extract_to");
            entry.version_nro = get_opt_str(item, "version_nro");
            const auto rel_extract = normalize_sdmc_relative_path(entry.extract_to);
            const auto rel_ver = normalize_sdmc_relative_path(entry.version_nro);
            if (!rel_extract.has_value() || !rel_ver.has_value() || rel_ver->empty()) {
                yyjson_doc_free(doc);
                out_error = "repos.json zip entry '" + entry.name + "' has invalid extract_to or version_nro";
                return false;
            }
            entry.canonical_target_rel = *rel_ver;
        } else {
            yyjson_doc_free(doc);
            out_error = "repos.json entry '" + entry.name + "' has unsupported type '" + type_str + "'";
            return false;
        }

        entry.id = entry.repo + "|" + entry.canonical_target_rel;
        const std::string target_key = to_lower_ascii(entry.canonical_target_rel);
        if (!seen_targets.insert(target_key).second) {
            yyjson_doc_free(doc);
            out_error = "Duplicate target path in repos.json: " + entry.canonical_target_rel;
            return false;
        }

        out_entries.push_back(std::move(entry));
    }

    yyjson_doc_free(doc);
    out_error.clear();
    return true;
}

bool load_repos_json(const std::filesystem::path& path,
                     std::vector<RepositoryEntry>& out_entries,
                     std::string& out_error) {
    std::string text;
    if (!read_file_text(path, text, out_error)) {
        return false;
    }
    return parse_repos_json(text, out_entries, out_error);
}

bool parse_app_config_json(std::string_view json,
                           AppConfig& out_config,
                           std::string& out_error) {
    out_config = AppConfig{};
    yyjson_read_err err{};
    yyjson_doc* doc = yyjson_read_opts(const_cast<char*>(json.data()), json.size(), 0, nullptr, &err);
    if (!doc) {
        out_error = std::string("Invalid config.json: ") + (err.msg ? err.msg : "parse error");
        return false;
    }
    yyjson_val* root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        out_error = "config.json root must be a JSON object";
        return false;
    }

    out_config.github_token = get_opt_str(root, "github_token");
    if (yyjson_val* v = yyjson_obj_get(root, "request_timeout_sec"); v && yyjson_is_uint(v)) {
        const std::uint64_t val = yyjson_get_uint(v);
        if (val >= 5 && val <= 120) {
            out_config.request_timeout_sec = static_cast<std::uint32_t>(val);
        }
    }
    if (yyjson_val* v = yyjson_obj_get(root, "download_timeout_sec"); v && yyjson_is_uint(v)) {
        const std::uint64_t val = yyjson_get_uint(v);
        if (val >= 10 && val <= 3600) {
            out_config.download_timeout_sec = static_cast<std::uint32_t>(val);
        }
    }

    yyjson_doc_free(doc);
    out_error.clear();
    return true;
}

bool load_app_config_json(const std::filesystem::path& path,
                          AppConfig& out_config,
                          std::string& out_error) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        out_config = AppConfig{};
        out_error.clear();
        return true; // config.json is optional
    }
    std::string text;
    if (!read_file_text(path, text, out_error)) {
        return false;
    }
    return parse_app_config_json(text, out_config, out_error);
}

} // namespace kaiupdater
