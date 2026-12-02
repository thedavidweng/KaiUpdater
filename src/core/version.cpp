#include "kaiupdater/version.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <string>

namespace kaiupdater {

namespace {

std::string_view trim(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool ascii_iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool ends_with_icase(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() &&
           ascii_iequals(s.substr(s.size() - suffix.size()), suffix);
}

bool parse_uint64_strict(std::string_view s, std::uint64_t& out) {
    if (s.empty()) {
        return false;
    }
    for (const char ch : s) {
        if (ch < '0' || ch > '9') {
            return false;
        }
    }
    const auto res = std::from_chars(s.data(), s.data() + s.size(), out);
    return res.ec == std::errc{} && res.ptr == s.data() + s.size();
}

bool is_all_digits(std::string_view s) {
    if (s.empty()) {
        return false;
    }
    for (const char ch : s) {
        if (ch < '0' || ch > '9') {
            return false;
        }
    }
    return true;
}

int days_in_month(int year, int month) {
    static constexpr int kDays[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) {
        return 0;
    }
    if (month == 2) {
        const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
        return leap ? 29 : 28;
    }
    return kDays[month];
}

/// Numeric dotted components (2 to 6) or a validated calendar date with an
/// optional numeric revision. Prerelease text is stored separately and is
/// allowed only on 2-or-3-part dotted versions (strict SemVer).
struct ParsedVersion {
    VersionFamily family = VersionFamily::Unparsed;
    std::vector<std::uint64_t> components;
    std::vector<std::string> prerelease;
};

bool split_dot(std::string_view s, std::vector<std::string_view>& parts) {
    parts.clear();
    if (s.empty()) {
        return false;
    }
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t dot = s.find('.', start);
        const std::string_view part = (dot == std::string_view::npos)
            ? s.substr(start)
            : s.substr(start, dot - start);
        if (part.empty()) {
            return false;
        }
        parts.push_back(part);
        if (dot == std::string_view::npos) {
            return true;
        }
        start = dot + 1;
    }
    return false;
}

bool looks_like_calendar(std::uint64_t value, int& year, int& month, int& day) {
    if (value < 10000000ull || value > 99999999ull) {
        return false;
    }
    year = static_cast<int>(value / 10000ull);
    month = static_cast<int>((value / 100ull) % 100ull);
    day = static_cast<int>(value % 100ull);
    if (year < 2017 || year > 2099) {
        return false;
    }
    const int dim = days_in_month(year, month);
    return day >= 1 && day <= dim;
}

std::optional<ParsedVersion> parse_version(std::string_view raw) {
    const std::string norm = normalize_version_string(raw);
    if (norm.empty()) {
        return std::nullopt;
    }

    std::string_view core = norm;
    std::string_view pre_part;
    if (const std::size_t dash = core.find('-'); dash != std::string_view::npos) {
        pre_part = core.substr(dash + 1);
        core = core.substr(0, dash);
        if (pre_part.empty() || core.empty()) {
            return std::nullopt;
        }
    }

    std::vector<std::string_view> parts;
    if (!split_dot(core, parts)) {
        return std::nullopt;
    }

    std::vector<std::uint64_t> numbers;
    numbers.reserve(parts.size());
    for (const std::string_view part : parts) {
        std::uint64_t value = 0;
        if (!parse_uint64_strict(part, value)) {
            return std::nullopt;
        }
        numbers.push_back(value);
    }

    ParsedVersion parsed;
    if (!pre_part.empty()) {
        // Prerelease belongs only to strict SemVer (2 or 3 numeric parts).
        if (numbers.size() < 2 || numbers.size() > 3) {
            return std::nullopt;
        }
        std::vector<std::string_view> tokens;
        if (!split_dot(pre_part, tokens)) {
            return std::nullopt;
        }
        for (const std::string_view token : tokens) {
            for (const char ch : token) {
                if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '-') {
                    return std::nullopt;
                }
            }
            parsed.prerelease.emplace_back(token);
        }
        parsed.family = VersionFamily::SemVer;
        parsed.components = std::move(numbers);
        return parsed;
    }

    if (numbers.size() == 1) {
        int year = 0;
        int month = 0;
        int day = 0;
        if (!looks_like_calendar(numbers[0], year, month, day)) {
            return std::nullopt;
        }
        parsed.family = VersionFamily::CalendarDate;
        parsed.components = {numbers[0], 0};
        return parsed;
    }

    // YYYYMMDD.N[.N...] is a calendar date with a numeric revision, not dotted SemVer.
    if (numbers.size() >= 2 && numbers.size() <= 6) {
        int year = 0;
        int month = 0;
        int day = 0;
        if (looks_like_calendar(numbers[0], year, month, day)) {
            parsed.family = VersionFamily::CalendarDate;
            parsed.components = std::move(numbers);
            if (parsed.components.size() == 1) {
                parsed.components.push_back(0);
            }
            return parsed;
        }
    }

    if (numbers.size() >= 2 && numbers.size() <= 6) {
        parsed.family = numbers.size() <= 3 ? VersionFamily::SemVer : VersionFamily::DottedNumeric;
        parsed.components = std::move(numbers);
        return parsed;
    }
    return std::nullopt;
}

/// Dotted numeric and stable/prerelease SemVer share one ordering.
/// Calendar dates do not.
bool same_order_family(VersionFamily a, VersionFamily b) {
    const auto dotted = [](VersionFamily f) {
        return f == VersionFamily::SemVer || f == VersionFamily::DottedNumeric;
    };
    if (dotted(a) && dotted(b)) {
        return true;
    }
    return a == VersionFamily::CalendarDate && b == VersionFamily::CalendarDate;
}

int compare_prerelease(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    if (a.empty() && b.empty()) {
        return 0;
    }
    if (a.empty()) {
        return 1; // stable > prerelease
    }
    if (b.empty()) {
        return -1;
    }
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const std::string_view ta = a[i];
        const std::string_view tb = b[i];
        const bool na = is_all_digits(ta);
        const bool nb = is_all_digits(tb);
        if (na && nb) {
            std::uint64_t va = 0;
            std::uint64_t vb = 0;
            if (parse_uint64_strict(ta, va) && parse_uint64_strict(tb, vb)) {
                if (va != vb) {
                    return va < vb ? -1 : 1;
                }
                continue;
            }
        }
        if (na != nb) {
            return na ? -1 : 1;
        }
        if (ta != tb) {
            return ta < tb ? -1 : 1;
        }
    }
    if (a.size() != b.size()) {
        return a.size() < b.size() ? -1 : 1;
    }
    return 0;
}

int compare_components(const std::vector<std::uint64_t>& a, const std::vector<std::uint64_t>& b) {
    const std::size_t n = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint64_t va = i < a.size() ? a[i] : 0;
        const std::uint64_t vb = i < b.size() ? b[i] : 0;
        if (va != vb) {
            return va < vb ? -1 : 1;
        }
    }
    return 0;
}

VersionComparison comparison_from_int(int cmp) {
    if (cmp == 0) {
        return VersionComparison::Equal;
    }
    return cmp < 0 ? VersionComparison::RemoteNewer : VersionComparison::LocalNewer;
}

} // namespace

std::string normalize_version_string(std::string_view raw) {
    raw = trim(raw);
    if (!raw.empty() && (raw.front() == 'v' || raw.front() == 'V')) {
        if (raw.size() > 1 && std::isdigit(static_cast<unsigned char>(raw[1]))) {
            raw.remove_prefix(1);
        }
    }

    // Strip SemVer build metadata (+...)
    if (const std::size_t plus = raw.find('+'); plus != std::string_view::npos) {
        raw = raw.substr(0, plus);
    }

    // Trailing platform tokens only. A following build number (v5.3.0-switch2-1)
    // is left in place so it is not silently erased.
    static constexpr std::string_view kPlatformSuffixes[] = {
        "-switch2",
        "-ns2",
        "-kaihen",
        "-ounce",
        "-switch",
        "-nx",
        "_switch2",
        "_ns2",
        "_ounce",
    };
    bool stripped = true;
    while (stripped) {
        stripped = false;
        for (const auto suffix : kPlatformSuffixes) {
            if (ends_with_icase(raw, suffix)) {
                raw.remove_suffix(suffix.size());
                stripped = true;
                break;
            }
        }
    }
    return std::string(raw);
}

std::optional<SemVer> parse_semver(std::string_view raw) {
    const auto parsed = parse_version(raw);
    if (!parsed.has_value() || parsed->family != VersionFamily::SemVer) {
        return std::nullopt;
    }
    if (parsed->components.size() < 2 || parsed->components.size() > 3) {
        return std::nullopt;
    }
    SemVer ver;
    ver.major = parsed->components[0];
    ver.minor = parsed->components[1];
    if (parsed->components.size() == 3) {
        ver.patch = parsed->components[2];
    }
    ver.prerelease = parsed->prerelease;
    return ver;
}

int compare_semver(const SemVer& a, const SemVer& b) {
    if (a.major != b.major) {
        return a.major < b.major ? -1 : 1;
    }
    if (a.minor != b.minor) {
        return a.minor < b.minor ? -1 : 1;
    }
    if (a.patch != b.patch) {
        return a.patch < b.patch ? -1 : 1;
    }
    return compare_prerelease(a.prerelease, b.prerelease);
}

VersionComparison compare_versions(std::string_view local_ver, std::string_view remote_tag) {
    const auto a = parse_version(local_ver);
    const auto b = parse_version(remote_tag);
    if (!a.has_value() || !b.has_value()) {
        return VersionComparison::Unknown;
    }
    if (!same_order_family(a->family, b->family)) {
        return VersionComparison::Unknown;
    }
    if (!a->prerelease.empty() || !b->prerelease.empty()) {
        // Prerelease identifiers only exist on strict SemVer, never across a
        // longer dotted version or a calendar date.
        if (a->family != VersionFamily::SemVer || b->family != VersionFamily::SemVer ||
            a->components.size() > 3 || b->components.size() > 3) {
            return VersionComparison::Unknown;
        }
    }
    const int numeric = compare_components(a->components, b->components);
    if (numeric != 0) {
        return comparison_from_int(numeric);
    }
    return comparison_from_int(compare_prerelease(a->prerelease, b->prerelease));
}

const char* catalog_app_status_label(CatalogAppStatus status) {
    switch (status) {
    case CatalogAppStatus::UpdateAvailable:
        return "Update available";
    case CatalogAppStatus::UpToDate:
        return "Up to date";
    case CatalogAppStatus::InstalledNewer:
        return "Installed newer";
    case CatalogAppStatus::DifferentBuildReplacedAsset:
        return "Different build / replaced asset";
    case CatalogAppStatus::VersionOrderUnknown:
        return "Version order unknown";
    case CatalogAppStatus::Unidentified:
        return "Unidentified";
    case CatalogAppStatus::ManualUpdate:
        return "Manual update";
    case CatalogAppStatus::SourceConfirmationRequired:
        return "Source confirmation required";
    case CatalogAppStatus::UnsupportedPackageOrAsset:
        return "Unsupported package/asset";
    case CatalogAppStatus::StaleMetadata:
        return "Stale metadata";
    case CatalogAppStatus::UpdateCheckFailed:
        return "Update check failed";
    }
    return "";
}

VersionBuildEvaluation evaluate_version_and_build(const VersionBuildInput& in) {
    VersionBuildEvaluation out;
    std::string_view remote = in.remote_nacp_version;
    if (remote.empty() && in.allow_tag_fallback) {
        remote = in.fallback_remote_tag;
        out.used_unreliable_tag_hint = true;
    }

    if (trim(in.local_nacp_version).empty() || trim(remote).empty()) {
        out.version_cmp = VersionComparison::Unknown;
        out.status = CatalogAppStatus::VersionOrderUnknown;
        out.reinstall_latest_available = !trim(in.remote_nro_sha256).empty();
        out.auto_batch_eligible = false;
        return out;
    }

    out.version_cmp = compare_versions(in.local_nacp_version, remote);
    switch (out.version_cmp) {
    case VersionComparison::RemoteNewer:
        out.status = CatalogAppStatus::UpdateAvailable;
        out.auto_batch_eligible = !out.used_unreliable_tag_hint;
        return out;
    case VersionComparison::LocalNewer:
        out.status = CatalogAppStatus::InstalledNewer;
        out.auto_batch_eligible = false;
        return out;
    case VersionComparison::Unknown:
        out.status = CatalogAppStatus::VersionOrderUnknown;
        out.auto_batch_eligible = false;
        out.reinstall_latest_available = true;
        return out;
    case VersionComparison::Equal:
        break;
    }

    const bool both_hashes = !trim(in.local_nro_sha256).empty() && !trim(in.remote_nro_sha256).empty();
    if (both_hashes && !ascii_iequals(trim(in.local_nro_sha256), trim(in.remote_nro_sha256))) {
        out.status = CatalogAppStatus::DifferentBuildReplacedAsset;
        out.reinstall_latest_available = true;
        out.auto_batch_eligible = false;
        return out;
    }
    out.status = CatalogAppStatus::UpToDate;
    out.reinstall_latest_available = true;
    out.auto_batch_eligible = false;
    return out;
}

} // namespace kaiupdater
