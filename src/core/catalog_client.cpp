#include "kaiupdater/catalog_client.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <memory>
#include <unordered_set>
#include <utility>

#include "kaiupdater/fs_utils.hpp"
#include "kaiupdater/repo_config.hpp"
#include "kaiupdater/sha256.hpp"
#include "yyjson.h"

#if defined(KAIUPDATER_HOST_EMBEDDED_CATALOG)
#include "catalog_json.h"
#else
extern "C" {
#include "catalog_json.h"
}
#endif

namespace kaiupdater {
namespace {

constexpr std::size_t kMaxCatalogBytes = 8u * 1024u * 1024u;
constexpr std::size_t kMaxCatalogMetaBytes = 4096;
constexpr std::uint64_t kMaxAssetBytes = 536870912;
constexpr std::string_view kGitHubPrefix = "https://github.com/";

bool digit(char ch) {
    return ch >= '0' && ch <= '9';
}

bool lower_alnum(char ch) {
    return digit(ch) || (ch >= 'a' && ch <= 'z');
}

bool ascii_alnum(char ch) {
    return lower_alnum(ch) || (ch >= 'A' && ch <= 'Z');
}

char ascii_lower(char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

std::string lower_ascii(std::string_view text) {
    std::string lower(text);
    std::ranges::transform(lower, lower.begin(), ascii_lower);
    return lower;
}

int decimal(std::string_view text) {
    int n = 0;
    for (char ch : text) {
        if (!digit(ch)) return -1;
        n = n * 10 + (ch - '0');
    }
    return n;
}

std::optional<std::uint64_t> utc_epoch(std::chrono::year_month_day date,
                                       int hour, int minute, int second) {
    using namespace std::chrono;
    if (!date.ok() || date.year() < year{1970} ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) {
        return std::nullopt;
    }
    return (sys_days{date}.time_since_epoch() + hours{hour} + minutes{minute} + seconds{second}).count();
}

std::optional<std::uint64_t> timestamp_epoch(std::string_view text) {
    using namespace std::chrono;
    if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
        text[13] != ':' || text[16] != ':' || text[19] != 'Z') {
        return std::nullopt;
    }
    const auto date = year{decimal(text.substr(0, 4))} /
                      month{static_cast<unsigned>(decimal(text.substr(5, 2)))} /
                      day{static_cast<unsigned>(decimal(text.substr(8, 2)))};
    return utc_epoch(date, decimal(text.substr(11, 2)), decimal(text.substr(14, 2)),
                     decimal(text.substr(17, 2)));
}

std::string_view json_string(yyjson_val* value) {
    if (!yyjson_is_str(value)) return {};
    return {yyjson_get_str(value), yyjson_get_len(value)};
}

bool sha256_valid(std::string_view text) {
    return text.size() == 64 && std::ranges::all_of(text, [](char ch) {
        return digit(ch) || (ch >= 'a' && ch <= 'f');
    });
}

bool control_char(char ch) {
    return static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f;
}

bool path_segment(std::string_view text, std::size_t max_length) {
    return !text.empty() && text.size() <= max_length && ascii_alnum(text.front()) &&
           std::ranges::all_of(text, [](char ch) {
               return ascii_alnum(ch) || ch == '.' || ch == '_' || ch == '-';
           });
}

bool normalized_path(std::string_view path, std::size_t max_segment_length) {
    for (;;) {
        const auto slash = path.find('/');
        if (!path_segment(path.substr(0, slash), max_segment_length)) return false;
        if (slash == std::string_view::npos) return true;
        path.remove_prefix(slash + 1);
    }
}

bool eligible_component(std::string_view path) {
    const auto lower = lower_ascii(path);
    const std::string_view filename = std::string_view(lower).substr(lower.rfind('/') + 1);
    for (std::string_view token : {"hbmenu.nro", "hbloader", "bootstrap.bin", "payload.bin", "ftpd-plugin"}) {
        if (filename.find(token) != std::string_view::npos) return false;
    }
    for (std::string_view suffix : {"-plugin", ".nso", ".kip", ".ovl", ".so", ".a"}) {
        if (filename.ends_with(suffix)) return false;
    }
    const std::string rooted = "/" + lower;
    for (std::string_view directory : {"/kaihen/lib/", "/kaihen/plugins/", "/atmosphere/contents/"}) {
        if (rooted.find(directory) != std::string::npos) return false;
    }
    return true;
}

bool eligible_repo(std::string_view slug) {
    const auto lower = lower_ascii(slug);
    return is_valid_github_repo(slug) && std::ranges::all_of(slug, [](char ch) {
               return ascii_alnum(ch) || ch == '.' || ch == '_' || ch == '-' || ch == '/';
           }) &&
           lower != "ouncebrew/kaihen" && lower != "ouncebrew/ounce-hbmenu" &&
           lower != "ouncebrew/ounce-hbloader" && lower != "thedavidweng/kaiupdater" &&
           eligible_component(slug);
}

bool valid_asset_url(std::string_view url) {
    if (!url.starts_with("https://") || url.find_first_of("\\# ") != std::string_view::npos ||
        std::ranges::any_of(url, control_char)) {
        return false;
    }
    url.remove_prefix(8);
    const auto slash = url.find('/');
    if (slash == std::string_view::npos) return false;
    const auto host = url.substr(0, slash);
    const auto path = url.substr(slash);
    return (host == "github.com" || host == "objects.githubusercontent.com" ||
            host == "release-assets.githubusercontent.com") &&
           path.substr(0, path.find('?')).size() > 1;
}

using JsonDocument = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;

JsonDocument read_json(std::string_view json) {
    return {yyjson_read(json.data(), json.size(), 0), yyjson_doc_free};
}

bool closed_object(yyjson_val* object, std::initializer_list<std::string_view> names) {
    if (!yyjson_is_obj(object) || yyjson_obj_size(object) > names.size()) return false;
    std::unordered_set<std::string_view> seen;
    std::size_t index, count;
    yyjson_val *key, *value;
    yyjson_obj_foreach(object, index, count, key, value) {
        const auto name = json_string(key);
        if (std::ranges::find(names, name) == names.end() || !seen.insert(name).second) return false;
    }
    return true;
}

class CatalogFields {
public:
    CatalogFields(yyjson_val* object, std::string path, std::string& error)
        : object_(object), path_(std::move(path)), error_(error) {}

    yyjson_val* get(const char* name) const { return yyjson_obj_get(object_, name); }

    bool reject(std::string_view field, std::string_view reason) const {
        error_ = path_ + std::string(field) + ": " + std::string(reason);
        return false;
    }

    bool closed(std::initializer_list<std::string_view> names) const {
        return closed_object(object_, names) || reject("", "expected an object with unique catalog v1 fields");
    }

    bool string(const char* name, std::string& out, std::size_t min = 0,
                std::size_t max = std::string_view::npos) const {
        auto* value = get(name);
        const auto text = json_string(value);
        const auto count = std::ranges::count_if(text, [](char ch) {
            return (static_cast<unsigned char>(ch) & 0xc0) != 0x80;
        });
        const auto size = static_cast<std::size_t>(count);
        if (!yyjson_is_str(value) || size < min || size > max || text.find('\0') != std::string_view::npos) {
            return reject(name, "invalid string");
        }
        out = text;
        return true;
    }

    bool number(const char* name, std::uint64_t& out, std::uint64_t min,
                std::uint64_t max = std::numeric_limits<std::uint64_t>::max()) const {
        auto* value = get(name);
        const auto n = yyjson_get_uint(value);
        if (!yyjson_is_uint(value) || n < min || n > max) return reject(name, "integer out of range");
        out = n;
        return true;
    }

    bool timestamp(const char* name, std::uint64_t& out) const {
        return parse_rfc3339_utc_epoch(json_string(get(name)), out) ||
               reject(name, "expected an RFC3339 UTC timestamp");
    }

    bool digest(const char* name, std::string& out) const {
        const auto text = json_string(get(name));
        if (!sha256_valid(text)) return reject(name, "expected 64 lowercase SHA-256 hex digits");
        out = text;
        return true;
    }

private:
    yyjson_val* object_;
    std::string path_;
    std::string& error_;
};

bool parse_asset(const CatalogFields& fields, CatalogAsset& asset) {
    if (!fields.closed({"id", "name", "download_url", "size", "sha256", "updated_at",
                        "upstream_digest_verified"}) ||
        !fields.number("id", asset.id, 1) || !fields.string("name", asset.name, 1, 255) ||
        !fields.string("download_url", asset.download_url, 1) ||
        !fields.number("size", asset.size, 1, kMaxAssetBytes) || !fields.digest("sha256", asset.sha256) ||
        !fields.timestamp("updated_at", asset.updated_at_epoch)) {
        return false;
    }
    if (asset.name == "." || asset.name == ".." || asset.name.find_first_of("/\\:") != std::string::npos ||
        std::ranges::any_of(asset.name, control_char) || !eligible_component(asset.name)) {
        return fields.reject("name", "expected an eligible release filename");
    }
    if (!valid_asset_url(asset.download_url)) {
        return fields.reject("download_url", "expected HTTPS on an approved GitHub release host");
    }
    auto* verified = fields.get("upstream_digest_verified");
    if (!yyjson_is_bool(verified)) return fields.reject("upstream_digest_verified", "expected a boolean");
    asset.upstream_digest_verified = yyjson_get_bool(verified);
    return true;
}

bool parse_package(yyjson_val* object, const std::string& path,
                   CatalogPackageRecord& package, std::string& error) {
    const CatalogFields fields(object, path, error);
    if (!fields.closed({"package_id", "github_repo_id", "repo_slug", "canonical_repo_url", "title",
                        "author", "normalized_title", "normalized_author", "nacp_version", "nacp_lang_slot",
                        "release_id", "release_tag", "release_title", "published_at", "channel", "install_type",
                        "platform", "oun0_version", "abi_revision", "default_target_rel", "identity_aliases",
                        "asset", "zip_nro", "last_verified_at"}) ||
        !fields.string("package_id", package.package_id, 1, 64) ||
        !fields.number("github_repo_id", package.github_repo_id, 1) ||
        !fields.string("repo_slug", package.repo_slug, 1) ||
        !fields.string("canonical_repo_url", package.canonical_repo_url, 1) ||
        !fields.string("title", package.title, 1, 512) ||
        !fields.string("author", package.author, 0, 256) ||
        !fields.string("normalized_title", package.normalized_title) ||
        !fields.string("normalized_author", package.normalized_author) ||
        !fields.string("nacp_version", package.nacp_version, 1, 64) ||
        !fields.number("nacp_lang_slot", package.nacp_lang_slot, 0, 15) ||
        !fields.number("release_id", package.release_id, 1) ||
        !fields.string("release_tag", package.release_tag, 1, 128) ||
        !fields.string("release_title", package.release_title, 0, 256) ||
        !fields.timestamp("published_at", package.published_at_epoch) ||
        !fields.string("platform", package.platform, 1) ||
        !fields.number("oun0_version", package.oun0_version, 1) ||
        !fields.number("abi_revision", package.abi_revision, 0) ||
        !fields.string("default_target_rel", package.default_target_rel, 1) ||
        !fields.timestamp("last_verified_at", package.last_verified_at_epoch)) {
        return false;
    }
    if (!lower_alnum(package.package_id.front()) ||
        !std::ranges::all_of(package.package_id, [](char ch) {
            return lower_alnum(ch) || ch == '.' || ch == '_' || ch == '-';
        })) {
        return fields.reject("package_id", "expected a lowercase package identifier");
    }
    if (!eligible_repo(package.repo_slug)) return fields.reject("repo_slug", "expected an eligible GitHub repository");
    if (lower_ascii(package.canonical_repo_url) != std::string(kGitHubPrefix) + lower_ascii(package.repo_slug)) {
        return fields.reject("canonical_repo_url", "URL must match repo_slug");
    }
    if (package.platform != "switch2") return fields.reject("platform", "expected switch2");

    const auto channel = json_string(fields.get("channel"));
    if (channel == "stable") package.channel = CatalogChannel::Stable;
    else if (channel == "prerelease") package.channel = CatalogChannel::Prerelease;
    else if (channel == "rolling") package.channel = CatalogChannel::Rolling;
    else return fields.reject("channel", "expected stable, prerelease, or rolling");

    const auto& target = package.default_target_rel;
    if (!target.starts_with("switch/") || !target.ends_with(".nro") ||
        std::ranges::count(target, '/') > 2 || !normalized_path(target, std::string_view::npos) ||
        !is_authorized_v1_nro_target(target) || !eligible_component(target)) {
        return fields.reject("default_target_rel", "expected an authorized switch NRO destination");
    }
    if (auto* aliases = fields.get("identity_aliases")) {
        if (!yyjson_is_arr(aliases)) return fields.reject("identity_aliases", "expected an array");
        std::size_t index, count;
        yyjson_val* alias;
        yyjson_arr_foreach(aliases, index, count, alias) {
            const CatalogFields alias_fields(alias, path + "identity_aliases[" + std::to_string(index) + "].", error);
            CatalogIdentityAlias entry;
            if (!alias_fields.closed({"normalized_title", "normalized_author"}) ||
                !alias_fields.string("normalized_title", entry.normalized_title) ||
                !alias_fields.string("normalized_author", entry.normalized_author)) {
                return false;
            }
            package.identity_aliases.push_back(std::move(entry));
        }
    }
    if (!parse_asset(CatalogFields(fields.get("asset"), path + "asset.", error), package.asset)) return false;

    auto* zip = fields.get("zip_nro");
    const auto type = json_string(fields.get("install_type"));
    if (type == "nro") {
        return zip == nullptr || fields.reject("zip_nro", "forbidden when install_type is nro");
    }
    if (type != "single_nro_zip") return fields.reject("install_type", "expected nro or single_nro_zip");
    if (!zip) return fields.reject("zip_nro", "required when install_type is single_nro_zip");

    package.install_type = CatalogInstallType::SingleNroZip;
    const CatalogFields zip_fields(zip, path + "zip_nro.", error);
    auto& member = package.zip_nro.emplace();
    if (!zip_fields.closed({"member_path", "size", "sha256"}) ||
        !zip_fields.string("member_path", member.member_path, 5) ||
        !zip_fields.number("size", member.size, 128, kMaxAssetBytes) ||
        !zip_fields.digest("sha256", member.sha256)) {
        return false;
    }
    return (member.member_path.ends_with(".nro") && normalized_path(member.member_path, 128) &&
            eligible_component(member.member_path)) ||
           zip_fields.reject("member_path", "expected an eligible archive-relative NRO path");
}

bool parse_fingerprint_files(const CatalogFields& release, const char* field,
                             std::map<std::string, std::string>& files) {
    auto* object = release.get(field);
    if (!yyjson_is_obj(object) || yyjson_obj_size(object) == 0) {
        return release.reject(field, "expected a non-empty path-to-SHA-256 map");
    }
    std::size_t index, count;
    yyjson_val *key, *value;
    yyjson_obj_foreach(object, index, count, key, value) {
        const auto path = json_string(key);
        const auto digest = json_string(value);
        if (!normalized_path(path, 128) || lower_ascii(path).find("bootstrap.bin") != std::string::npos ||
            !sha256_valid(digest) || !files.try_emplace(std::string(path), digest).second) {
            return release.reject(field, "invalid or duplicate fingerprint path or digest");
        }
    }
    return true;
}

bool parse_kaihen(yyjson_val* object, KaihenMetadata& kaihen, std::string& error) {
    const CatalogFields fields(object, "kaihen.", error);
    if (!fields.closed({"repo_slug", "github_repo_id", "canonical_repo_url", "releases"}) ||
        !fields.string("repo_slug", kaihen.repo_slug) ||
        !fields.number("github_repo_id", kaihen.github_repo_id, 1) ||
        !fields.string("canonical_repo_url", kaihen.canonical_repo_url)) {
        return false;
    }
    if (kaihen.repo_slug != "ouncebrew/kaihen" ||
        kaihen.canonical_repo_url != "https://github.com/ouncebrew/kaihen") {
        return fields.reject("repo_slug / canonical_repo_url", "expected the official kaiHEN repository");
    }
    auto* releases = fields.get("releases");
    if (!yyjson_is_arr(releases) || yyjson_arr_size(releases) > 32) {
        return fields.reject("releases", "expected at most 32 release fingerprints");
    }
    std::size_t index, count;
    yyjson_val* item;
    yyjson_arr_foreach(releases, index, count, item) {
        const CatalogFields release(item, "kaihen.releases[" + std::to_string(index) + "].", error);
        KaihenReleaseFingerprint fingerprint;
        if (!release.closed({"tag", "published_at", "layout", "required_files", "optional_files"}) ||
            !release.string("tag", fingerprint.tag, 1, 128) ||
            !release.timestamp("published_at", fingerprint.published_at_epoch) ||
            !parse_fingerprint_files(release, "required_files", fingerprint.required_files) ||
            !parse_fingerprint_files(release, "optional_files", fingerprint.optional_files)) {
            return false;
        }
        const auto layout = json_string(release.get("layout"));
        if (layout == "flat_legacy") fingerprint.layout = KaihenLayout::FlatLegacy;
        else if (layout == "sdcard_prefixed") fingerprint.layout = KaihenLayout::SdcardPrefixed;
        else return release.reject("layout", "expected flat_legacy or sdcard_prefixed");
        kaihen.releases.push_back(std::move(fingerprint));
    }
    return true;
}

} // namespace

std::string_view embedded_catalog_json_bytes() {
    return {reinterpret_cast<const char*>(catalog_json), catalog_json_size};
}

bool parse_rfc3339_utc_epoch(std::string_view text, std::uint64_t& out_epoch) {
    const auto epoch = timestamp_epoch(text);
    if (!epoch) return false;
    out_epoch = *epoch;
    return true;
}

std::optional<std::uint64_t> parse_http_date_epoch(std::string_view text) {
    using namespace std::chrono;
    if (text.size() != 29 || text.substr(3, 2) != ", " || text[7] != ' ' || text[11] != ' ' ||
        text[16] != ' ' || text[19] != ':' || text[22] != ':' || text.substr(25) != " GMT") {
        return std::nullopt;
    }
    constexpr std::string_view months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    constexpr std::string_view weekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    const auto index = std::ranges::find(months, text.substr(8, 3)) - std::begin(months);
    const auto date = year{decimal(text.substr(12, 4))} / month{static_cast<unsigned>(index + 1)} /
                      day{static_cast<unsigned>(decimal(text.substr(5, 2)))};
    const auto epoch = utc_epoch(date, decimal(text.substr(17, 2)), decimal(text.substr(20, 2)),
                                 decimal(text.substr(23, 2)));
    if (!epoch || weekdays[weekday{sys_days{date}}.c_encoding()] != text.substr(0, 3)) return std::nullopt;
    return epoch;
}

bool parse_and_validate_catalog_json(std::string_view json, CatalogSnapshot& out_snapshot,
                                     std::string& out_error) {
    auto doc = read_json(json);
    if (!doc) {
        out_error = "Invalid catalog JSON";
        return false;
    }
    auto* root = yyjson_doc_get_root(doc.get());
    const CatalogFields fields(root, "catalog.", out_error);
    CatalogSnapshot candidate;
    if (!fields.number("schema_version", candidate.schema_version, 1, 1)) {
        return fields.reject("schema_version", "unsupported catalog version, expected integer 1");
    }
    if (!fields.closed({"schema_version", "generated_at", "packages", "kaihen"}) ||
        !fields.timestamp("generated_at", candidate.generated_at_epoch)) {
        return false;
    }
    auto* packages = fields.get("packages");
    if (!yyjson_is_arr(packages)) return fields.reject("packages", "expected an array");
    std::unordered_set<std::string> ids;
    std::size_t index, count;
    yyjson_val* item;
    yyjson_arr_foreach(packages, index, count, item) {
        CatalogPackageRecord package;
        if (!parse_package(item, "packages[" + std::to_string(index) + "].", package, out_error)) return false;
        if (!ids.insert(package.package_id).second) return fields.reject("packages", "duplicate package_id");
        candidate.packages.push_back(std::move(package));
    }
    if (!parse_kaihen(fields.get("kaihen"), candidate.kaihen, out_error)) return false;
    out_snapshot = std::move(candidate);
    out_error.clear();
    return true;
}

namespace {

std::uint64_t monotonic_seconds() {
    using namespace std::chrono;
    return duration_cast<seconds>(steady_clock::now().time_since_epoch()).count();
}

bool fresh_at(std::uint64_t now, std::uint64_t timestamp) {
    return now >= timestamp ? now - timestamp <= kMaxBatchFreshnessAgeSec
                            : timestamp - now <= kMaxClockSkewToleranceSec;
}

bool valid_etag(std::string_view etag) {
    if (etag.starts_with("W/")) etag.remove_prefix(2);
    if (etag.size() < 2 || etag.size() > 512 || etag.front() != '"' || etag.back() != '"') return false;
    return std::ranges::none_of(etag.substr(1, etag.size() - 2), [](unsigned char ch) {
        return ch <= 0x20 || ch == '"' || ch == 0x7f;
    });
}

bool read_cache(const std::filesystem::path& path, std::size_t limit, std::string& out) {
    std::string error;
    return reconcile_metadata_file(path).presence == MetadataPresence::Ready &&
           read_file_bounded(path, limit, out, error);
}

bool write_cache(const std::filesystem::path& path, std::string_view bytes, std::string& error) {
    const auto state = reconcile_metadata_file(path);
    if (state.presence == MetadataPresence::Unresolved) {
        // A lone temp was never committed. A predecessor, if present, is recoverable data.
        auto prev = path;
        prev += ".prev";
        auto temp = path;
        temp += ".tmp";
        std::error_code ec;
        if (std::filesystem::exists(path, ec) || ec || std::filesystem::exists(prev, ec) || ec ||
            !std::filesystem::remove(temp, ec) || ec) {
            error = state.error;
            return false;
        }
    } else if (state.presence == MetadataPresence::Ready && !discard_metadata_predecessor(path, error)) {
        return false;
    }
    return write_file_atomic(path, bytes, error);
}

std::string read_cache_etag(const std::filesystem::path& path, std::string_view digest) {
    std::string json;
    if (!read_cache(path, kMaxCatalogMetaBytes, json)) return {};
    auto doc = read_json(json);
    auto* root = yyjson_doc_get_root(doc.get());
    if (json_string(yyjson_obj_get(root, "catalog_sha256")) != digest ||
        !yyjson_is_true(yyjson_obj_get(root, "last_refresh_succeeded"))) {
        return {};
    }
    const auto etag = json_string(yyjson_obj_get(root, "etag"));
    return valid_etag(etag) ? std::string(etag) : std::string{};
}

bool persist_cache_meta(const std::filesystem::path& path, const std::string& digest,
                        const std::string& etag, std::optional<std::uint64_t> server_date,
                        std::string& error) {
    const std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc(
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
    auto* root = yyjson_mut_obj(doc.get());
    yyjson_mut_doc_set_root(doc.get(), root);
    if (!yyjson_mut_obj_add_str(doc.get(), root, "catalog_sha256", digest.c_str()) ||
        !yyjson_mut_obj_add_str(doc.get(), root, "etag", etag.c_str()) ||
        !yyjson_mut_obj_add_bool(doc.get(), root, "last_refresh_succeeded", true) ||
        !(server_date ? yyjson_mut_obj_add_uint(doc.get(), root, "last_server_now_epoch", *server_date)
                      : yyjson_mut_obj_add_null(doc.get(), root, "last_server_now_epoch"))) {
        error = "Unable to construct catalog cache metadata";
        return false;
    }
    std::size_t size = 0;
    const std::unique_ptr<char, decltype(&std::free)> json(yyjson_mut_write(doc.get(), 0, &size), std::free);
    if (!json) {
        error = "Unable to serialize catalog cache metadata";
        return false;
    }
    return write_cache(path, {json.get(), size}, error);
}

} // namespace

CatalogClient::CatalogClient(HttpClient& http, std::filesystem::path config_dir, std::string_view url,
                             MonotonicClock monotonic_clock)
    : http_(http),
      catalog_path_(config_dir / "catalog_v1.json"),
      meta_path_(config_dir / "catalog_meta.json"),
      catalog_url_(url.starts_with("https://") ? url : kOfficialCatalogUrl),
      monotonic_clock_(monotonic_clock ? std::move(monotonic_clock) : monotonic_seconds) {}

bool CatalogClient::load_best_available_snapshot() {
    CatalogSnapshot embedded;
    CatalogSnapshot cached;
    std::string error;
    std::string bytes;
    const bool has_embedded = parse_and_validate_catalog_json(embedded_catalog_json_bytes(), embedded, error);
    const bool has_cached = read_cache(catalog_path_, kMaxCatalogBytes, bytes) &&
                            parse_and_validate_catalog_json(bytes, cached, error);
    if (source_ == CatalogSnapshotSource::Online &&
        (!has_embedded || snapshot_->generated_at_epoch >= embedded.generated_at_epoch) &&
        (!has_cached || snapshot_->generated_at_epoch >= cached.generated_at_epoch)) {
        return true;
    }

    const bool use_cached = has_cached && (!has_embedded || cached.generated_at_epoch >= embedded.generated_at_epoch);
    auto digest = use_cached ? sha256_hex(bytes) : std::string{};
    if (source_ != CatalogSnapshotSource::Cached || !use_cached || digest != cache_digest_) {
        clock_sync_.reset();
    }
    cache_digest_ = std::move(digest);
    etag_ = use_cached ? read_cache_etag(meta_path_, cache_digest_) : std::string{};
    if (use_cached) {
        snapshot_ = std::move(cached);
        source_ = CatalogSnapshotSource::Cached;
    } else if (has_embedded) {
        snapshot_ = std::move(embedded);
        source_ = CatalogSnapshotSource::Embedded;
    } else {
        snapshot_.reset();
        source_.reset();
    }
    return snapshot_.has_value();
}

CatalogRefreshResult CatalogClient::refresh_catalog() {
    if (!snapshot_) load_best_available_snapshot();

    HttpRequest request;
    request.url = catalog_url_;
    request.max_bytes = kMaxCatalogBytes;
    if (!etag_.empty()) request.headers.push_back({"If-None-Match", etag_});

    auto response = http_.get(request);
    clock_sync_.reset();
    if (response.cancelled || !response.error.empty() || response.status_code == 0) {
        return {CatalogRefreshStatus::NetworkError,
                response.error.empty() ? "Catalog request failed" : std::move(response.error)};
    }
    const bool updated = response.status_code == 200;
    if (!updated && (response.status_code != 304 || request.headers.empty())) {
        return {CatalogRefreshStatus::HttpError, "Unexpected catalog HTTP status " + std::to_string(response.status_code)};
    }

    if (updated) {
        CatalogSnapshot candidate;
        std::string error;
        if (response.body.size() > request.max_bytes) {
            return {CatalogRefreshStatus::ValidationFailed, "Catalog exceeds the maximum response size"};
        }
        if (!parse_and_validate_catalog_json(response.body, candidate, error)) {
            return {CatalogRefreshStatus::ValidationFailed, std::move(error)};
        }
        if (snapshot_ && candidate.generated_at_epoch < snapshot_->generated_at_epoch) {
            return {CatalogRefreshStatus::ValidationFailed, "Online catalog is older than the active snapshot"};
        }
        snapshot_ = std::move(candidate);
        source_ = CatalogSnapshotSource::Online;
        cache_digest_.clear();
        etag_.clear();
    }

    const auto server_date = parse_http_date_epoch(response.header_value("Date"));
    if (server_date && (*server_date >= snapshot_->generated_at_epoch ||
                        snapshot_->generated_at_epoch - *server_date <= kMaxClockSkewToleranceSec)) {
        clock_sync_ = ClockSync{*server_date, monotonic_clock_()};
    }
    auto response_etag = response.header_value("ETag");
    if (updated) {
        std::string error;
        if (!write_cache(catalog_path_, response.body, error)) {
            return {CatalogRefreshStatus::CacheWriteFailed, std::move(error)};
        }
        cache_digest_ = sha256_hex(response.body);
    }
    if (valid_etag(response_etag)) etag_ = std::move(response_etag);

    std::string error;
    if (!persist_cache_meta(meta_path_, cache_digest_, etag_, server_date, error)) {
        return {CatalogRefreshStatus::CacheWriteFailed, std::move(error)};
    }
    return {updated ? CatalogRefreshStatus::Updated : CatalogRefreshStatus::NotModified, {}};
}

std::optional<std::uint64_t> CatalogClient::server_now_epoch() const {
    if (!clock_sync_) return std::nullopt;
    const auto mono_now = monotonic_clock_();
    if (mono_now < clock_sync_->monotonic) return std::nullopt;
    const auto elapsed = mono_now - clock_sync_->monotonic;
    if (elapsed > std::numeric_limits<std::uint64_t>::max() - clock_sync_->server_now) return std::nullopt;
    return clock_sync_->server_now + elapsed;
}

bool CatalogClient::is_catalog_fresh_for_batch() const {
    const auto now = server_now_epoch();
    return now && snapshot_ && fresh_at(*now, snapshot_->generated_at_epoch);
}

bool CatalogClient::is_package_fresh_for_batch(const CatalogPackageRecord& package) const {
    const auto now = server_now_epoch();
    return now && snapshot_ && fresh_at(*now, snapshot_->generated_at_epoch) &&
           fresh_at(*now, package.last_verified_at_epoch);
}

bool CatalogClient::should_auto_refresh(std::uint64_t mono_now) const {
    return !clock_sync_ || mono_now < clock_sync_->monotonic ||
           mono_now - clock_sync_->monotonic >= kCatalogRefreshCadenceSec;
}

} // namespace kaiupdater
