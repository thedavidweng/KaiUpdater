#include "kaiupdater/version.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>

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

    // Strip known platform suffixes only at the end
    static constexpr std::string_view kPlatformSuffixes[] = {
        "-switch2",
        "-ns2",
        "-kaihen",
        "-switch",
        "-nx",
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
    const std::string norm = normalize_version_string(raw);
    if (norm.empty()) {
        return std::nullopt;
    }

    std::string_view core = norm;
    std::string_view pre_part;
    if (const std::size_t dash = core.find('-'); dash != std::string_view::npos) {
        pre_part = core.substr(dash + 1);
        core = core.substr(0, dash);
        if (pre_part.empty()) {
            return std::nullopt;
        }
    }

    // Split core by '.' into 2 or 3 numeric components
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (start <= core.size()) {
        const std::size_t dot = core.find('.', start);
        if (dot == std::string_view::npos) {
            parts.push_back(core.substr(start));
            break;
        }
        parts.push_back(core.substr(start, dot - start));
        start = dot + 1;
    }

    if (parts.size() < 2 || parts.size() > 3) {
        return std::nullopt;
    }

    SemVer ver;
    if (!parse_uint64_strict(parts[0], ver.major) ||
        !parse_uint64_strict(parts[1], ver.minor)) {
        return std::nullopt;
    }
    if (parts.size() == 3 && !parse_uint64_strict(parts[2], ver.patch)) {
        return std::nullopt;
    }

    if (!pre_part.empty()) {
        std::size_t p_start = 0;
        while (p_start <= pre_part.size()) {
            const std::size_t dot = pre_part.find('.', p_start);
            const std::string_view token = (dot == std::string_view::npos)
                ? pre_part.substr(p_start)
                : pre_part.substr(p_start, dot - p_start);
            if (token.empty()) {
                return std::nullopt;
            }
            for (const char ch : token) {
                if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '-') {
                    return std::nullopt;
                }
            }
            ver.prerelease.emplace_back(token);
            if (dot == std::string_view::npos) {
                break;
            }
            p_start = dot + 1;
        }
    }

    return ver;
}

int compare_semver(const SemVer& a, const SemVer& b) {
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;

    if (a.prerelease.empty() && b.prerelease.empty()) return 0;
    if (a.prerelease.empty()) return 1;  // stable > prerelease
    if (b.prerelease.empty()) return -1; // prerelease < stable

    const std::size_t n = std::min(a.prerelease.size(), b.prerelease.size());
    for (std::size_t i = 0; i < n; ++i) {
        const std::string_view ta = a.prerelease[i];
        const std::string_view tb = b.prerelease[i];
        const bool na = is_all_digits(ta);
        const bool nb = is_all_digits(tb);
        if (na && nb) {
            std::uint64_t va = 0;
            std::uint64_t vb = 0;
            if (parse_uint64_strict(ta, va) && parse_uint64_strict(tb, vb)) {
                if (va != vb) return va < vb ? -1 : 1;
                continue;
            }
        }
        if (na != nb) {
            // Numeric identifiers always have lower precedence than non-numeric
            return na ? -1 : 1;
        }
        if (ta != tb) {
            return ta < tb ? -1 : 1;
        }
    }
    if (a.prerelease.size() != b.prerelease.size()) {
        return a.prerelease.size() < b.prerelease.size() ? -1 : 1;
    }
    return 0;
}

VersionComparison compare_versions(std::string_view local_ver, std::string_view remote_tag) {
    const auto a = parse_semver(local_ver);
    const auto b = parse_semver(remote_tag);
    if (!a.has_value() || !b.has_value()) {
        return VersionComparison::Unknown;
    }
    const int cmp = compare_semver(*a, *b);
    if (cmp == 0) return VersionComparison::Equal;
    return cmp < 0 ? VersionComparison::RemoteNewer : VersionComparison::LocalNewer;
}

} // namespace kaiupdater
