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
    out.unauthorized_target = !is_authorized_v1_nro_target(local.entry.canonical_target_rel, self_nro_rel_path);
    out.freshness = fetch.freshness;
    out.from_cache = fetch.from_cache;

    if (local.entry.type != PackageType::Nro) {
        out.status = UpdateStatus::UnsupportedPackageType;
        out.status_detail = "ZIP package installation is scheduled for v0.2.0";
        return out;
    }

    if (out.protected_target || out.unauthorized_target) {
        out.status = UpdateStatus::UnauthorizedTarget;
        out.status_detail = out.protected_target
            ? ("Protected destination blocked: " + local.entry.canonical_target_rel)
            : ("Destination must be under sdmc:/switch/*.nro: " + local.entry.canonical_target_rel);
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
    if (!local.entry.sha256_asset.empty() && !match.checksum_asset.has_value()) {
        out.configured_checksum_missing = true;
        out.status = UpdateStatus::MissingChecksumManifest;
        out.status_detail = "Configured checksum manifest '" + local.entry.sha256_asset +
                            "' missing from release";
        return out;
    }

    out.has_cryptographic_verification =
        !match.asset->sha256_digest.empty() || match.checksum_asset.has_value();

    auto append_annotations = [&]() {
        if (!out.has_cryptographic_verification) {
            out.status_detail += " [UNVERIFIED: no digest/checksum]";
        }
        if (fetch.freshness == ReleaseFreshness::StaleOnRateLimit) {
            out.status_detail += " (stale cache; rate-limited)";
        } else if (fetch.freshness == ReleaseFreshness::StaleCache) {
            out.status_detail += " (cached)";
        }
    };

    if (!local.installed) {
        out.status = UpdateStatus::NotInstalled;
        out.status_detail = "Target NRO not present on SD; press A to install";
        append_annotations();
        return out;
    }

    if (local.state_valid && local.record.has_value()) {
        const bool id_matches =
            (local.record->release_id != 0 && local.record->release_id == fetch.release->id);
        const bool tag_matches =
            (!local.record->release_tag.empty() && local.record->release_tag == fetch.release->tag_name);
        if (id_matches || tag_matches) {
            const bool release_id_changed =
                (local.record->release_id != 0 && fetch.release->id != 0 &&
                 local.record->release_id != fetch.release->id);
            const bool asset_id_changed =
                (local.record->asset_id != 0 && match.asset->id != 0 &&
                 local.record->asset_id != match.asset->id);
            const bool asset_name_changed =
                (!local.record->asset_name.empty() &&
                 local.record->asset_name != match.asset->name);
            const bool digest_changed =
                (!match.asset->sha256_digest.empty() && !local.disk_sha256.empty() &&
                 match.asset->sha256_digest != local.disk_sha256);

            if (release_id_changed || asset_id_changed || asset_name_changed || digest_changed) {
                out.status = UpdateStatus::AssetChanged;
                out.status_detail = "Release " + fetch.release->tag_name +
                                    " asset changed on GitHub (" + match.asset->name + ")";
            } else {
                out.status = UpdateStatus::UpToDate;
                out.status_detail = "Installed release matches " + fetch.release->tag_name;
            }
            append_annotations();
            return out;
        }
    }

    if (local.effective_local_version.empty()) {
        out.status = UpdateStatus::UnknownVersion;
        out.status_detail = "Missing local NACP version; confirm before overwriting";
        append_annotations();
        return out;
    }

    const VersionComparison cmp =
        compare_versions(local.effective_local_version, fetch.release->tag_name);
    switch (cmp) {
    case VersionComparison::Equal:
        if (!match.asset->sha256_digest.empty() && !local.disk_sha256.empty() &&
            match.asset->sha256_digest != local.disk_sha256) {
            out.status = UpdateStatus::AssetChanged;
            out.status_detail = "Same version (" + fetch.release->tag_name +
                                ") but asset SHA-256 differs from local NRO";
        } else {
            out.status = UpdateStatus::UpToDate;
            out.status_detail = "Up to date";
        }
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

    append_annotations();
    return out;
}

std::vector<std::size_t> select_batch_update_indices(std::span<const ManagedAppStatus> apps) {
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < apps.size(); ++i) {
        const bool fresh_metadata =
            apps[i].freshness == ReleaseFreshness::Fresh ||
            apps[i].freshness == ReleaseFreshness::ValidatedNotModified;
        if (apps[i].status == UpdateStatus::UpdateAvailable &&
            fresh_metadata &&
            !apps[i].protected_target &&
            !apps[i].unauthorized_target &&
            !apps[i].configured_checksum_missing &&
            apps[i].has_cryptographic_verification &&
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
    case UpdateStatus::AssetChanged: return "Asset Changed";
    case UpdateStatus::NotInstalled: return "Not Installed";
    case UpdateStatus::LocalNewer: return "Local Newer";
    case UpdateStatus::UnknownVersion: return "Unknown Version";
    case UpdateStatus::AmbiguousAsset: return "Ambiguous Asset";
    case UpdateStatus::MissingChecksumManifest: return "Missing Checksum";
    case UpdateStatus::UnauthorizedTarget: return "Blocked Target";
    case UpdateStatus::RateLimited: return "Rate Limited";
    case UpdateStatus::CheckError: return "Check Error";
    case UpdateStatus::UnsupportedPackageType: return "ZIP (v0.2.0)";
    }
    return "Unknown";
}

} // namespace kaiupdater
