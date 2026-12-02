#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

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

    std::string format_runtime_summary() const;
    std::string format_system_json_summary() const;
};

/// Verify system.json shared libraries under sdmc_root without writing to disk.
KaihenSdDiagnostics inspect_kaihen_sd_diagnostics(const std::filesystem::path& sdmc_root);

} // namespace kaiupdater
