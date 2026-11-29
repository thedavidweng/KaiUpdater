#include <cstddef>
#include <ctime>
#include <string>
#include <string_view>

#include "kaiupdater/installer.hpp"
#include "kaiupdater/repo_config.hpp"
#include "kaiupdater/sha256.hpp"
#include "platform/switch2_platform.hpp"

namespace {

using namespace kaiupdater;

const std::filesystem::path kSdRoot = "sdmc:/";
const std::filesystem::path kProbeRoot = kSdRoot / "switch/KaiUpdaterProbe";
const std::filesystem::path kTarget = kProbeRoot / "switch/Probe.nro";
const std::filesystem::path kRecoveryLauncher = kSdRoot / "switch/KaiUpdaterProbeRecovery.nro";
const std::filesystem::path kState = kProbeRoot / "config/kaiupdater/state.json";
constexpr std::string_view kPayloadName = "replacement.bin";
constexpr std::string_view kVersion = KAIUPDATER_SELF_UPDATE_PROBE_VERSION;
constexpr bool kOriginalBuild = kVersion == "0.0.1";
constexpr std::size_t kMaxPayloadBytes = 16u * 1024u * 1024u;

class FixtureDownload final : public HttpClient {
public:
    explicit FixtureDownload(std::string_view bytes) : bytes_(bytes) {}

    HttpResponse get(const HttpRequest&, const std::atomic<bool>*) override {
        HttpResponse response;
        response.error = "The probe uses only local fixture files.";
        return response;
    }

    bool download_to_file(const HttpRequest&, const std::filesystem::path& dest,
                          DownloadProgressFn, const std::atomic<bool>*, HttpResponse& response) override {
        if (!write_file_atomic(dest, bytes_, response.error)) return false;
        response.status_code = 200;
        return true;
    }

private:
    std::string_view bytes_;
};

bool probe_paths_are_safe(const TransactionInstaller& installer) {
    for (const auto& path : {kTarget, installer.tmp_dir(), installer.journal_path(), kState,
                            kProbeRoot / "SHA256SUMS", kProbeRoot / kPayloadName}) {
        if (!has_safe_sdmc_path(path, kSdRoot)) return false;
    }
    return true;
}

std::string replace_probe(TransactionInstaller& installer, bool interrupt) {
    // The target is authorized relative to the fixture root. The production
    // updater neither uses that root nor links this entry point.
    if (installer.has_unresolved_journal()) return "Use the separate recovery launcher first.";

    std::string error;
    std::string manifest;
    if (!read_file_bounded(kProbeRoot / "SHA256SUMS", 512, manifest, error)) return error;
    const auto digest = parse_checksum_manifest(manifest, kPayloadName);
    if (!digest) return "SHA256SUMS must contain a digest for replacement.bin.";

    std::string payload;
    if (!read_file_bounded(kProbeRoot / kPayloadName, kMaxPayloadBytes, payload, error)) return error;
    if (parse_nro_file(kTarget).display_version != kVersion) {
        return "The target no longer contains the original probe. Restart or restore the fixture.";
    }

    ManagedAppStatus app;
    app.local.installed = true;
    app.local.entry.id = "loader-probe";
    app.local.entry.repo = "fixture/loader-probe";
    app.local.entry.canonical_target_rel = "switch/Probe.nro";
    if (!sha256_file(kTarget, app.local.disk_sha256, error)) return error;
    app.release.emplace().id = 1;
    app.release->tag_name = "v0.0.2";
    app.selected_asset = ReleaseAsset{1, std::string(kPayloadName), "fixture:/replacement.bin",
                                      payload.size(), *digest, {}};

    FixtureDownload http(payload);
    GitHubClient github(http);
    InstallStateStore state;
    if (!state.load(kState, error)) return error;
    const auto fault = interrupt ? InstallFaultPoint::AfterBackupBeforePromotingJournal : InstallFaultPoint::None;
    const auto result = installer.install_nro(app, github, {}, state, kState, {}, nullptr,
                                             static_cast<std::uint64_t>(std::time(nullptr)), fault);
    if (!result.ok) return result.error;
    return "Original probe still running. Replacement SHA-256\n" + result.installed_sha256 +
        "\nPress +, then relaunch the probe from hbmenu.";
}

std::string recover_probe(TransactionInstaller& installer) {
    InstallStateStore state;
    std::string error;
    if (!state.load(kState, error)) return error;
    const auto result = installer.recover_pending_transactions(&state, &kState);
    if (result.recovery_required) return result.error;
    if (result.status == RecoveryStatus::Clean) return "No pending probe transaction.";

    std::string digest;
    if (!sha256_file(kTarget, digest, error)) return error;
    return result.summary + "\nRestored target SHA-256\n" + digest;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 1 || !argv[0]) return 1;
    const auto launched_from = normalize_sdmc_relative_path(argv[0]);
    if (!launched_from) return 1;
    const auto launch_path = resolve_sdmc_path(*launched_from, kSdRoot);
    const bool recovery = launch_path == kRecoveryLauncher;
    if (!recovery && launch_path != kTarget) return 1;
    if (!has_safe_sdmc_path(launch_path, kSdRoot)) return 1;

    TransactionInstaller installer(kProbeRoot);
    if (!probe_paths_are_safe(installer)) return 1;

    Switch2PlatformServices platform;
    if (!platform.init_exit_lock().ok) return 1;
    if (!platform.init_display().ok) {
        platform.exit_exit_lock();
        return 1;
    }
    const bool input_ready = platform.init_input().ok;
    const bool font_ready = input_ready && platform.init_shared_font().ok;
    if (input_ready) {
        UpdaterView view;
        view.modal = ModalKind::ReleaseNotes;
        view.modal_title = recovery ? "Self-update probe recovery" : "Self-update loader probe";
        view.app_version = std::string(kVersion);
        view.modal_body = recovery ? "A  Recover the probe\n+  Exit to hbmenu" :
            kOriginalBuild ? "Original code is running.\nA  Replace with a verified fixture\n"
                             "X  Simulate interruption after backup\n+  Exit to hbmenu" :
                             "Replacement code is running.\n+  Exit to hbmenu";
        const auto render = [&] {
            view.viewport_w = platform.viewport_width();
            view.viewport_h = platform.viewport_height();
            platform.render(view);
        };
        render();
        bool armed = false;
        while (true) {
            const auto input = platform.poll_frame();
            if (!input.applet_running || input.plus_held) break;
            if (input.resolution_changed) {
                if (!platform.resize_display().ok) break;
                render();
            }
            if (!input.a_held && !input.x_held) armed = true;
            if (!armed || input.boundary_reset) continue;
            if (input.a_held && recovery) {
                view.modal_body = recover_probe(installer);
            } else if (!recovery && kOriginalBuild && (input.a_held || input.x_held)) {
                view.modal_body = replace_probe(installer, input.x_held);
            } else {
                continue;
            }
            armed = false;
            render();
        }
    }
    if (font_ready) platform.exit_shared_font();
    if (input_ready) platform.exit_input();
    platform.exit_display();
    platform.exit_exit_lock();
    return input_ready ? 0 : 1;
}
