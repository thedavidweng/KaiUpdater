#include "kaiupdater/asset_matcher.hpp"

namespace kaiupdater {

bool glob_match(std::string_view pattern, std::string_view text) {
    std::size_t pi = 0;
    std::size_t ti = 0;
    std::size_t star_pi = std::string_view::npos;
    std::size_t star_ti = 0;

    while (ti < text.size()) {
        if (pi < pattern.size() && (pattern[pi] == '?' || pattern[pi] == text[ti])) {
            ++pi;
            ++ti;
        } else if (pi < pattern.size() && pattern[pi] == '*') {
            star_pi = pi++;
            star_ti = ti;
        } else if (star_pi != std::string_view::npos) {
            pi = star_pi + 1;
            ti = ++star_ti;
        } else {
            return false;
        }
    }

    while (pi < pattern.size() && pattern[pi] == '*') {
        ++pi;
    }
    return pi == pattern.size();
}

AssetMatchResult match_release_assets(const RepositoryEntry& entry,
                                      std::span<const ReleaseAsset> assets) {
    AssetMatchResult res;
    std::vector<ReleaseAsset> matches;

    for (const auto& a : assets) {
        if (!entry.sha256_asset.empty() && a.name == entry.sha256_asset) {
            res.checksum_asset = a;
            continue;
        }
        const auto ext = std::string_view(a.name).substr(a.name.size() < 4 ? 0 : a.name.size() - 4);
        const bool nro_extension = ext.size() == 4 && ext[0] == '.' &&
            (ext[1] == 'n' || ext[1] == 'N') && (ext[2] == 'r' || ext[2] == 'R') &&
            (ext[3] == 'o' || ext[3] == 'O');
        if (entry.asset == "*.nro" ? nro_extension : glob_match(entry.asset, a.name)) {
            res.candidate_names.push_back(a.name);
            matches.push_back(a);
        }
    }

    if (matches.empty()) {
        res.status = AssetMatchStatus::NotFound;
    } else if (matches.size() == 1) {
        res.status = AssetMatchStatus::Matched;
        res.asset = std::move(matches.front());
    } else {
        res.status = AssetMatchStatus::Ambiguous;
    }
    return res;
}

} // namespace kaiupdater
