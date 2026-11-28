#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "kaiupdater/asset_matcher.hpp"
#include "kaiupdater/github_client.hpp"
#include "kaiupdater/install_state.hpp"

namespace kaiupdater {

enum class UpdateStatus {
    NotChecked,
    UpToDate,
    UpdateAvailable,
    AssetChanged,
    NotInstalled,
    LocalNewer,
    UnknownVersion,
    AmbiguousAsset,
    MissingChecksumManifest,
    UnauthorizedTarget,
    RateLimited,
    CheckError,
    UnsupportedPackageType,
};

struct ManagedAppStatus {
    LocalInventoryItem local;
    UpdateStatus status = UpdateStatus::NotChecked;
    std::optional<ReleaseMetadata> release;
    std::optional<ReleaseAsset> selected_asset;
    std::optional<ReleaseAsset> checksum_asset;
    std::vector<std::string> ambiguous_candidates;
    ReleaseFreshness freshness = ReleaseFreshness::Fresh;
    bool from_cache = false;
    bool protected_target = false;
    bool unauthorized_target = false;
    bool has_cryptographic_verification = false;
    bool configured_checksum_missing = false;
    std::string status_detail;
};

ManagedAppStatus resolve_app_status(
    const LocalInventoryItem& local,
    const ReleaseFetchResult& fetch,
    std::string_view self_nro_rel_path = "switch/KaiUpdater/KaiUpdater.nro");

/// Returns indices of entries eligible for unattended batch update (UpdateAvailable only).
std::vector<std::size_t> select_batch_update_indices(std::span<const ManagedAppStatus> apps);

const char* update_status_label(UpdateStatus status);

} // namespace kaiupdater
