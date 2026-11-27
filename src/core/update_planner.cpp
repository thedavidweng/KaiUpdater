#include "kaiupdater/update_planner.hpp"

#include "kaiupdater/version.hpp"

namespace kaiupdater {

ManagedAppStatus resolve_app_status(
    const LocalInventoryItem& local,
    const ReleaseFetchResult& fetch,
    std::string_view self_nro_rel_path) {
    ManagedAppStatus out;
    out.local = local;
    out.protected_target = is_protected_path(local.entry.canonical_target_rel, self_nro_rel_path);
    out.from_cache = fetch.from_cache;

    if (local.entry.type != PackageType::Nro) {
        out.status = UpdateStatus::UnsupportedPackageType;
        out.status_detail = "ZIP package installation is scheduled for v0.2.0";
        return out;
    }

    if (fetch.status == ReleaseFetchStatus::Cancelled) {
        out.status = UpdateStatus::CheckError;
        out.status_detail = "Check cancelled";
        return out;
    }

    if (fetch.status == ReleaseFetchStatus::RateLimited && !fetch.release.has_value()) {
        out.status = UpdateStatus::RateLimited;
        out.status_detail = fetch.error;
        return out;
    }

    if (fetch.status == ReleaseFetchStatus::Error || !fetch.release.has_value()) {
        out.status = UpdateStatus::CheckError;
        out.status_detail = fetch.error.empty() ? "Release check failed" : fetch.error;
        return out;
    }

    out.release = fetch.release;
    const AssetMatchResult match = match_release_assets(local.entry, fetch.release->assets);
    if (match.status == AssetMatchStatus::NotFound) {
        out.status = UpdateStatus::AmbiguousAsset;
        out.status_detail = "No release asset matched '" + local.entry.asset + "'";
        return out;
    }
    if (match.status == AssetMatchStatus::Ambiguous) {
        out.status = UpdateStatus::AmbiguousAsset;
        out.ambiguous_candidates = match.candidate_names;
        out.status_detail = "Multiple assets matched '" + local.entry.asset + "' (" +
                            std::to_string(match.candidate_names.size()) + ")";
        return out;
    }

    out.selected_asset = match.asset;
    out.checksum_asset = match.checksum_asset;

    if (!local.installed) {
        out.status = UpdateStatus::NotInstalled;
        out.status_detail = "Target NRO not present on SD; press A to install";
        return out;
    }

    if (local.state_valid && local.record.has_value()) {
        if ((local.record->release_id != 0 && local.record->release_id == fetch.release->id) ||
            (!local.record->release_tag.empty() &&
             local.record->release_tag == fetch.release->tag_name)) {
            out.status = UpdateStatus::UpToDate;
            out.status_detail = "Installed release matches " + fetch.release->tag_name;
            return out;
        }
    }

    if (local.effective_local_version.empty()) {
        out.status = UpdateStatus::UnknownVersion;
        out.status_detail = "Missing local NACP version; confirm before overwriting";
        return out;
    }

    const VersionComparison cmp =
        compare_versions(local.effective_local_version, fetch.release->tag_name);
    switch (cmp) {
    case VersionComparison::Equal:
        out.status = UpdateStatus::UpToDate;
        out.status_detail = "Up to date";
        break;
    case VersionComparison::RemoteNewer:
        out.status = UpdateStatus::UpdateAvailable;
        out.status_detail = local.effective_local_version + " -> " + fetch.release->tag_name;
        break;
    case VersionComparison::LocalNewer:
        out.status = UpdateStatus::LocalNewer;
        out.status_detail = "Local version (" + local.effective_local_version +
                            ") is newer than " + fetch.release->tag_name;
        break;
    case VersionComparison::Unknown:
        out.status = UpdateStatus::UnknownVersion;
        out.status_detail = "Cannot compare '" + local.effective_local_version +
                            "' with '" + fetch.release->tag_name + "'";
        break;
    }

    if (fetch.status == ReleaseFetchStatus::RateLimited && out.from_cache) {
        out.status_detail += " (cached; rate-limited)";
    }
    return out;
}

std::vector<std::size_t> select_batch_update_indices(std::span<const ManagedAppStatus> apps) {
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < apps.size(); ++i) {
        if (apps[i].status == UpdateStatus::UpdateAvailable &&
            !apps[i].protected_target &&
            apps[i].selected_asset.has_value()) {
            indices.push_back(i);
        }
    }
    return indices;
}

const char* update_status_label(UpdateStatus status) {
    switch (status) {
    case UpdateStatus::NotChecked: return "Not Checked";
    case UpdateStatus::UpToDate: return "Up To Date";
    case UpdateStatus::UpdateAvailable: return "Update Available";
    case UpdateStatus::NotInstalled: return "Not Installed";
    case UpdateStatus::LocalNewer: return "Local Newer";
    case UpdateStatus::UnknownVersion: return "Unknown Version";
    case UpdateStatus::AmbiguousAsset: return "Ambiguous Asset";
    case UpdateStatus::RateLimited: return "Rate Limited";
    case UpdateStatus::CheckError: return "Check Error";
    case UpdateStatus::UnsupportedPackageType: return "ZIP (v0.2.0)";
    }
    return "Unknown";
}

} // namespace kaiupdater
