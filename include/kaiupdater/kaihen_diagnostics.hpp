#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "kaiupdater/catalog_client.hpp"

namespace kaiupdater {

/// Read-only snapshot of a live libkaihen session. Host tests fill this
/// directly; Switch2PlatformServices fills it from <kaihen.h>.
struct KaihenRuntimeStatus {
    bool queried = false;
    bool ro_session_available = false;
    bool hen_session_available = false;
    std::uint32_t raw_rc = 0;
    std::uint64_t process_id = 0;
    std::uint32_t protocol_version = 0;
    std::uint32_t compiled_protocol_version = 0;
    std::uint32_t initialization_result = 0;
    std::vector<std::string> published_plugins;
    std::string status_note;
};

enum class SdFingerprintVerdict {
    Missing,
    Mixed,
    Unknown,
    Matched,
    Ambiguous,
};

enum class HbmenuStatus {
    Missing,
    OfficialMatch,
    CustomOrReplaced,
};

enum class KaihenUpstreamComparison {
    UpToDate,
    AmbiguousIncludesLatest,
    NewerUpstreamAvailable,
    Unknown,
};

enum class SystemJsonStatus {
    Unverified,
    Missing,
    Malformed,
    ChecksumMismatch,
    Verified,
};

struct KaihenSystemComponent {
    std::string name;
    std::string version;
};

struct KaihenSdDiagnostics {
    bool inspected = false;
    SdFingerprintVerdict fingerprint_verdict = SdFingerprintVerdict::Missing;
    std::optional<KaihenLayout> detected_layout;
    std::vector<std::string> matched_tags;
    std::vector<std::string> missing_core_files;
    std::string core_state_detail;
    std::string latest_upstream_tag;
    KaihenUpstreamComparison upstream_comparison = KaihenUpstreamComparison::Unknown;
    HbmenuStatus hbmenu_status = HbmenuStatus::Missing;
    std::string hbmenu_rel_path;
    std::vector<std::string> hbmenu_matched_tags;
    SystemJsonStatus system_json_status = SystemJsonStatus::Unverified;
    std::string system_json_version;
    std::string system_json_error;
    std::vector<KaihenSystemComponent> declared_components;
    std::vector<std::string> declared_shared_libraries;
    std::vector<std::string> missing_shared_libraries;
    std::vector<std::string> mismatched_shared_libraries;
    std::vector<std::string> present_lib_files;
    std::vector<std::string> present_plugin_files;
};

struct KaihenDiagnosticsReport {
    KaihenRuntimeStatus runtime;
    KaihenSdDiagnostics sd;

    std::string format_matched_release_summary() const;
    std::string format_runtime_summary() const;
    std::string format_system_json_summary() const;
};

/// Read-only inspection of historical kaiHEN files and official system.json
/// shared libraries under `sdmc_root`. Never writes, stages, or deletes.
/// Never hashes bootstrap.bin. Core release candidates are determined solely
/// from complete required core component sets (`ro`, `hen`, `game`); optional
/// `hbmenu.nro` provenance is reported independently and never narrows core matches.
KaihenSdDiagnostics inspect_kaihen_sd_diagnostics(const KaihenMetadata& kaihen_meta,
                                                  const std::filesystem::path& sdmc_root);

} // namespace kaiupdater
