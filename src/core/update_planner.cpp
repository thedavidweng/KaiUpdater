#include "kaiupdater/update_planner.hpp"

#include "kaiupdater/installer.hpp"

namespace kaiupdater {
namespace {

void apply_version(ManagedAppStatus& out, const VersionBuildEvaluation& version) {
    out.catalog_status = version.status;
    out.auto_batch_eligible = version.auto_batch_eligible;
    switch (version.status) {
    case CatalogAppStatus::UpToDate: out.status = UpdateStatus::UpToDate; break;
    case CatalogAppStatus::UpdateAvailable: out.status = UpdateStatus::UpdateAvailable; break;
    case CatalogAppStatus::InstalledNewer: out.status = UpdateStatus::LocalNewer; break;
    case CatalogAppStatus::DifferentBuildReplacedAsset: out.status = UpdateStatus::AssetChanged; break;
    default: out.status = UpdateStatus::UnknownVersion; break;
    }
    out.status_detail = catalog_app_status_label(version.status);
}

} // namespace

ManagedAppStatus resolve_app_status(const LocalInventoryItem& local, const ReleaseFetchResult& fetch,
                                    std::string_view self_nro_rel_path) {
    ManagedAppStatus out;
    out.local = local;
    out.auto_batch_eligible = false;
    out.explicit_install_confirmation = true;
    out.protected_target = is_protected_path(local.entry.canonical_target_rel, self_nro_rel_path);
    out.unauthorized_target = !is_authorized_v1_nro_target(local.entry.canonical_target_rel, self_nro_rel_path);
    out.freshness = fetch.freshness;
    out.from_cache = fetch.from_cache;

    if (out.unauthorized_target || !is_eligible_repo(local.entry.repo) ||
        !is_eligible_component(local.entry.canonical_target_rel)) {
        out.status = UpdateStatus::UnauthorizedTarget;
        out.catalog_status = CatalogAppStatus::UnsupportedPackageOrAsset;
        out.status_detail = "Protected or ineligible source or destination";
        return out;
    }
    if (local.entry.type != PackageType::Nro) {
        out.status = UpdateStatus::UnsupportedPackageType;
        out.catalog_status = CatalogAppStatus::UnsupportedPackageOrAsset;
        out.status_detail = "Custom ZIP packages require reviewed Single-NRO ZIP metadata";
        return out;
    }

    if (fetch.status == ReleaseFetchStatus::Cancelled || fetch.status == ReleaseFetchStatus::Error || !fetch.release) {
        out.status = fetch.status == ReleaseFetchStatus::RateLimited ? UpdateStatus::RateLimited : UpdateStatus::CheckError;
        out.catalog_status = CatalogAppStatus::UpdateCheckFailed;
        out.status_detail = fetch.status == ReleaseFetchStatus::Cancelled ? "Check cancelled" :
            fetch.error.empty() ? "Release check failed" : fetch.error;
        return out;
    }

    out.release = fetch.release;
    const AssetMatchResult match = match_release_assets(local.entry, fetch.release->assets);
    if (!match.asset || match.status != AssetMatchStatus::Matched) {
        out.status = UpdateStatus::AmbiguousAsset;
        out.catalog_status = CatalogAppStatus::UnsupportedPackageOrAsset;
        out.ambiguous_candidates = match.candidate_names;
        out.status_detail = match.candidate_names.empty()
            ? "No release asset matched '" + local.entry.asset + "'"
            : "Multiple assets matched '" + local.entry.asset + "'. Use a release tag or configure an exact asset name.";
        return out;
    }
    const auto& asset = *match.asset;
    if (asset.name.find_first_of("/\\:") != std::string::npos ||
        !is_authorized_v1_nro_target("switch/" + asset.name, self_nro_rel_path) ||
        !is_eligible_component(asset.name)) {
        out.status = UpdateStatus::UnsupportedPackageType;
        out.catalog_status = CatalogAppStatus::UnsupportedPackageOrAsset;
        out.status_detail = "Release asset is ineligible";
        return out;
    }

    out.selected_asset = match.asset;
    out.checksum_asset = match.checksum_asset;
    if (!local.entry.sha256_asset.empty() && !out.checksum_asset) {
        out.configured_checksum_missing = true;
        out.status = UpdateStatus::MissingChecksumManifest;
        out.catalog_status = CatalogAppStatus::UnsupportedPackageOrAsset;
        out.status_detail = "Configured checksum manifest '" + local.entry.sha256_asset + "' missing from release";
        return out;
    }
    out.has_cryptographic_verification = !asset.sha256_digest.empty() || out.checksum_asset.has_value();

    if (!local.installed) {
        out.status = UpdateStatus::NotInstalled;
        out.catalog_status = CatalogAppStatus::UpdateAvailable;
        out.status_detail = "Target NRO is missing. Press A to install.";
    } else if (!asset.sha256_digest.empty() && local.disk_sha256 == asset.sha256_digest) {
        out.status = UpdateStatus::UpToDate;
        out.catalog_status = CatalogAppStatus::UpToDate;
        out.status_detail = "The installed NRO matches the release asset SHA-256.";
    } else {
        apply_version(out, evaluate_version_and_build({
            local.effective_local_version, {}, fetch.release->tag_name, local.disk_sha256, asset.sha256_digest, true}));
        out.status_detail += ". Best-effort comparison using GitHub tag " + fetch.release->tag_name + ".";
    }
    if (!out.has_cryptographic_verification) out.status_detail += " [UNVERIFIED: no digest/checksum]";
    if (fetch.freshness == ReleaseFreshness::StaleCache || fetch.freshness == ReleaseFreshness::StaleOnRateLimit) {
        out.status_detail += " Release metadata is cached.";
    }
    return out;
}

ManagedAppStatus resolve_catalog_status(const LocalInventoryItem& local, const CatalogPackageRecord& pkg, bool fresh) {
    ManagedAppStatus out;
    out.local = local;
    auto& entry = out.local.entry;
    entry.repo = pkg.repo_slug;
    entry.asset = pkg.asset.name;
    entry.package_id = pkg.package_id;
    entry.github_repo_id = pkg.github_repo_id;
    entry.type = pkg.install_type == CatalogInstallType::SingleNroZip ? PackageType::Zip : PackageType::Nro;
    if (!local.installed) entry.name = pkg.title;

    out.remote_nacp_version = pkg.nacp_version;
    out.freshness = fresh ? ReleaseFreshness::Fresh : ReleaseFreshness::StaleCache;
    out.from_cache = !fresh;
    out.has_cryptographic_verification = true;
    auto& release = out.release.emplace();
    release.id = pkg.release_id;
    release.tag_name = pkg.release_tag;
    release.name = pkg.release_title;
    release.prerelease = pkg.channel == CatalogChannel::Prerelease;
    out.selected_asset = ReleaseAsset{pkg.asset.id, pkg.asset.name, pkg.asset.download_url, pkg.asset.size,
                                      pkg.asset.sha256, {}};
    if (pkg.zip_nro) {
        out.selected_asset->content_type = single_nro_zip_content_type(pkg.zip_nro->member_path, pkg.zip_nro->sha256);
    }

    if (local.installed) {
        apply_version(out, evaluate_version_and_build({
            local.nro.display_version, pkg.nacp_version, {}, local.disk_sha256, catalog_nro_sha256(pkg), false}));
        if (out.status == UpdateStatus::UpdateAvailable && !fresh) {
            out.catalog_status = CatalogAppStatus::StaleMetadata;
            out.status_detail = "Catalog freshness could not be verified within 72 hours.";
        }
    } else {
        out.status = UpdateStatus::NotInstalled;
        out.catalog_status = fresh ? CatalogAppStatus::UpdateAvailable : CatalogAppStatus::StaleMetadata;
        out.status_detail = fresh ? "Target NRO is missing. Press A to install." :
            "Catalog freshness could not be verified within 72 hours.";
        out.auto_batch_eligible = false;
    }
    if (!fresh) {
        out.explicit_install_confirmation = true;
        out.auto_batch_eligible = false;
    }
    return out;
}

bool can_install_app(const ManagedAppStatus& app) {
    return app.release && app.selected_asset && !app.protected_target && !app.unauthorized_target &&
           !app.configured_checksum_missing && (app.status == UpdateStatus::UpdateAvailable ||
           app.status == UpdateStatus::AssetChanged || app.status == UpdateStatus::NotInstalled ||
           app.status == UpdateStatus::LocalNewer || app.status == UpdateStatus::UnknownVersion) &&
           (!app.catalog_status || (*app.catalog_status != CatalogAppStatus::SourceConfirmationRequired &&
                                    *app.catalog_status != CatalogAppStatus::UnsupportedPackageOrAsset));
}

std::vector<std::size_t> select_batch_update_indices(std::span<const ManagedAppStatus> apps) {
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < apps.size(); ++i) {
        const auto& app = apps[i];
        const bool fresh = app.freshness == ReleaseFreshness::Fresh ||
                           app.freshness == ReleaseFreshness::ValidatedNotModified;
        if (app.status == UpdateStatus::UpdateAvailable && app.auto_batch_eligible && fresh &&
            (!app.catalog_status || app.catalog_status == CatalogAppStatus::UpdateAvailable) &&
            (!app.binding || (app.binding->confirmed && !app.binding->source_switched_pending_install)) &&
            !app.protected_target && !app.unauthorized_target && !app.configured_checksum_missing &&
            app.has_cryptographic_verification && app.selected_asset) {
            indices.push_back(i);
        }
    }
    return indices;
}

const char* app_status_label(const ManagedAppStatus& app) {
    return app.catalog_status ? catalog_app_status_label(*app.catalog_status) : update_status_label(app.status);
}

const char* update_status_label(UpdateStatus status) {
    switch (status) {
    case UpdateStatus::NotChecked: return "Not checked";
    case UpdateStatus::UpToDate: return "Up to date";
    case UpdateStatus::UpdateAvailable: return "Update available";
    case UpdateStatus::AssetChanged: return "Different build / replaced asset";
    case UpdateStatus::NotInstalled: return "Not installed";
    case UpdateStatus::LocalNewer: return "Installed newer";
    case UpdateStatus::UnknownVersion: return "Version order unknown";
    case UpdateStatus::AmbiguousAsset: return "Ambiguous asset";
    case UpdateStatus::MissingChecksumManifest: return "Missing checksum";
    case UpdateStatus::UnauthorizedTarget: return "Blocked target";
    case UpdateStatus::RateLimited: return "Rate limited";
    case UpdateStatus::CheckError: return "Update check failed";
    case UpdateStatus::UnsupportedPackageType: return "Unsupported package/asset";
    }
    return "Unknown";
}

} // namespace kaiupdater
