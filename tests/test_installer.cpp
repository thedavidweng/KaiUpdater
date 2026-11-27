#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "kaiupdater/installer.hpp"
#include "kaiupdater/sha256.hpp"

namespace {

void write_le32(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
    buf[off] = static_cast<std::uint8_t>(v & 0xFFu);
    buf[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    buf[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    buf[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

void write_le64(std::vector<std::uint8_t>& buf, std::size_t off, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        buf[off + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

std::vector<std::uint8_t> make_nro_bytes(const char* version) {
    constexpr std::uint32_t kNroSize = 0x200;
    constexpr std::uint32_t kAsetHdr = 0x38;
    constexpr std::uint32_t kNacpSize = 0x4000;
    std::vector<std::uint8_t> buf(kNroSize + kAsetHdr + kNacpSize, 0);
    write_le32(buf, 4, 0x80);
    write_le32(buf, 0x10, 0x304F524Eu);
    write_le32(buf, 0x18, kNroSize);
    write_le32(buf, 0x80, 0x30444F4Du);
    write_le32(buf, 0x80 + 0x1C, 0x304E554Fu);
    write_le32(buf, 0x80 + 0x20, 2);
    write_le32(buf, 0x80 + 0x24, 1);
    write_le32(buf, kNroSize, 0x54455341u);
    write_le64(buf, kNroSize + 24, kAsetHdr);
    write_le64(buf, kNroSize + 32, kNacpSize);
    const std::size_t nacp = kNroSize + kAsetHdr;
    std::memcpy(buf.data() + nacp, "DemoApp", 7);
    std::memcpy(buf.data() + nacp + 0x3060, version, std::strlen(version));
    return buf;
}

class FakeHttpClient final : public kaiupdater::HttpClient {
public:
    std::string sums_body;
    std::vector<std::uint8_t> nro_payload;

    kaiupdater::HttpResponse get(const kaiupdater::HttpRequest&, const std::atomic<bool>*) override {
        kaiupdater::HttpResponse r;
        r.status_code = 200;
        r.body = sums_body;
        return r;
    }

    bool download_to_file(const kaiupdater::HttpRequest&,
                          const std::filesystem::path& dest_part_path,
                          kaiupdater::DownloadProgressFn progress_cb,
                          const std::atomic<bool>* cancel_flag,
                          kaiupdater::HttpResponse& out_response) override {
        if (cancel_flag && cancel_flag->load()) {
            out_response.cancelled = true;
            return false;
        }
        if (progress_cb) {
            (void)progress_cb(nro_payload.size(), nro_payload.size());
        }
        std::filesystem::create_directories(dest_part_path.parent_path());
        std::ofstream ofs(dest_part_path, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(nro_payload.data()),
                  static_cast<std::streamsize>(nro_payload.size()));
        out_response.status_code = 200;
        return true;
    }
};

kaiupdater::ManagedAppStatus make_app_status(const kaiupdater::RepositoryEntry& entry,
                                             const std::string& local_ver,
                                             const std::string& remote_tag,
                                             const std::vector<std::uint8_t>& remote_bytes,
                                             bool installed) {
    kaiupdater::LocalInventoryItem local;
    local.entry = entry;
    local.installed = installed;
    local.effective_local_version = local_ver;

    kaiupdater::ReleaseFetchResult fetch;
    fetch.status = kaiupdater::ReleaseFetchStatus::Ok;
    kaiupdater::ReleaseMetadata rel;
    rel.id = 99;
    rel.tag_name = remote_tag;
    kaiupdater::ReleaseAsset asset;
    asset.id = 5;
    asset.name = "Demo.nro";
    asset.download_url = "https://example/Demo.nro";
    asset.size = remote_bytes.size();
    asset.sha256_digest = kaiupdater::sha256_hex(remote_bytes);
    rel.assets.push_back(asset);
    if (!entry.sha256_asset.empty()) {
        rel.assets.push_back({6, entry.sha256_asset, "https://example/SHA256SUMS", 128, "", ""});
    }
    fetch.release = rel;
    return kaiupdater::resolve_app_status(local, fetch);
}

void test_install_recovery_and_batch() {
    const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "kaiupdater_test_install";
    std::filesystem::remove_all(tmp);
    const std::filesystem::path sdmc = tmp / "sdmc";
    const std::filesystem::path state_path = sdmc / "config/kaiupdater/state.json";

    kaiupdater::RepositoryEntry entry;
    entry.name = "Demo";
    entry.repo = "owner/demo";
    entry.asset = "Demo.nro";
    entry.target = "sdmc:/switch/Demo/Demo.nro";
    entry.canonical_target_rel = "switch/Demo/Demo.nro";
    entry.sha256_asset = "SHA256SUMS";
    entry.id = entry.repo + "|" + entry.canonical_target_rel;

    // Pre-existing v0.1.0 NRO on SD
    const auto old_bytes = make_nro_bytes("0.1.0");
    const std::filesystem::path target_abs = sdmc / "switch/Demo/Demo.nro";
    std::filesystem::create_directories(target_abs.parent_path());
    {
        std::ofstream ofs(target_abs, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(old_bytes.data()),
                  static_cast<std::streamsize>(old_bytes.size()));
    }

    const auto new_bytes = make_nro_bytes("0.2.0");
    const std::string new_hash = kaiupdater::sha256_hex(new_bytes);

    FakeHttpClient http;
    http.nro_payload = new_bytes;
    http.sums_body = new_hash + "  Demo.nro\n";
    kaiupdater::GitHubClient gh(http);

    auto status = make_app_status(entry, "0.1.0", "v0.2.0", new_bytes, true);
    assert(status.status == kaiupdater::UpdateStatus::UpdateAvailable);

    // Batch selection check
    auto status_newer = make_app_status(entry, "0.3.0", "v0.2.0", new_bytes, true);
    assert(status_newer.status == kaiupdater::UpdateStatus::LocalNewer);
    std::vector<kaiupdater::ManagedAppStatus> batch_list = {status_newer, status};
    const auto batch = kaiupdater::select_batch_update_indices(batch_list);
    assert(batch.size() == 1 && batch[0] == 1);

    kaiupdater::InstallStateStore state;
    kaiupdater::TransactionInstaller installer(sdmc);

    // 1. Simulate crash right after backup (before promoting staged file)
    const auto fault_res = installer.install_nro(
        status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 1000,
        kaiupdater::InstallFaultPoint::AfterBackupBeforePromote);
    assert(!fault_res.ok);
    assert(!std::filesystem::exists(target_abs));
    assert(std::filesystem::exists(installer.journal_path()));

    // Startup recovery restores v0.1.0 from backup!
    std::string rec_summary, rec_err;
    assert(installer.recover_pending_transactions(rec_summary, rec_err));
    assert(std::filesystem::exists(target_abs));
    assert(!std::filesystem::exists(installer.journal_path()));
    std::string restored_hash, herr;
    assert(kaiupdater::sha256_file(target_abs, restored_hash, herr));
    assert(restored_hash == kaiupdater::sha256_hex(old_bytes));

    // 2. Checksum mismatch rejects without touching existing v0.1.0
    http.sums_body = std::string(64, '0') + "  Demo.nro\n";
    const auto bad_hash_res = installer.install_nro(
        status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 1000);
    assert(!bad_hash_res.ok);
    assert(kaiupdater::sha256_file(target_abs, restored_hash, herr));
    assert(restored_hash == kaiupdater::sha256_hex(old_bytes));

    // 3. Valid install succeeds and records state.json
    http.sums_body = new_hash + "  Demo.nro\n";
    const auto ok_res = installer.install_nro(
        status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 2000);
    assert(ok_res.ok);
    assert(ok_res.installed_sha256 == new_hash);
    assert(!std::filesystem::exists(installer.journal_path()));
    assert(kaiupdater::sha256_file(target_abs, restored_hash, herr) && restored_hash == new_hash);
    assert(state.find(entry.id).has_value() && state.find(entry.id)->release_tag == "v0.2.0");

    // 4. Protected path refusal (self-update disabled in v0.1.0)
    kaiupdater::RepositoryEntry self_entry = entry;
    self_entry.target = "sdmc:/switch/KaiUpdater/KaiUpdater.nro";
    self_entry.canonical_target_rel = "switch/KaiUpdater/KaiUpdater.nro";
    self_entry.id = self_entry.repo + "|" + self_entry.canonical_target_rel;
    auto self_status = make_app_status(self_entry, "0.1.0", "v0.2.0", new_bytes, true);
    assert(self_status.protected_target);
    const auto prot_res = installer.install_nro(
        self_status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 3000);
    assert(!prot_res.ok);

    std::filesystem::remove_all(tmp);
}

} // namespace

int main() {
    test_install_recovery_and_batch();
    return 0;
}
