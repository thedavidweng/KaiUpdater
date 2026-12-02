#include "kaiupdater/async_worker.hpp"
#include "kaiupdater/repo_config.hpp"
#include "kaiupdater/updater_shell.hpp"
#include "platform/switch2_platform.hpp"

int main(int argc, char** argv) {
    std::string self_rel = "switch/kaiupdater/kaiupdater.nro";
    if (argc > 0 && argv && argv[0]) {
        if (const auto normalized = kaiupdater::normalize_sdmc_relative_path(argv[0]);
            normalized.has_value() && !normalized->empty()) {
            self_rel = *normalized;
        }
    }

    kaiupdater::Switch2PlatformServices platform;
    kaiupdater::AsyncWorker worker(
        platform.http_client(), "sdmc:/", &kaiupdater::decode_nro_jpeg_icon, self_rel);
    kaiupdater::AppShell shell(platform, worker);
    const kaiupdater::ShellOutcome outcome = shell.run();
    return outcome.succeeded() ? 0 : 1;
}
