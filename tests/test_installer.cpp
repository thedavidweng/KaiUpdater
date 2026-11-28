#include <atomic>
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

std::vector<std::uint8_t> make_nro_bytes(const char* version, bool switch2 = true) {
    constexpr std::uint32_t kNroSize = 0x200;
    constexpr std::uint32_t kAsetHdr = 0x38;
    constexpr std::uint32_t kNacpSize = 0x4000;
    std::vector<std::uint8_t> buf(kNroSize + kAsetHdr + kNacpSize, 0);
    write_le32(buf, 4, 0x80);
    write_le32(buf, 0x10, 0x304F524Eu);
    write_le32(buf, 0x18, kNroSize);
    write_le32(buf, 0x80, 0x30444F4Du);
    if (switch2) {
        write_le32(buf, 0x80 + 0x1C, 0x304E554Fu);
        write_le32(buf, 0x80 + 0x20, 2);
        write_le32(buf, 0x80 + 0x24, 1);
    }
    write_le32(buf, kNroSize, 0x54455341u);
    write_le64(buf, kNroSize + 24, kAsetHdr);
    write_le64(buf, kNroSize + 32, kNacpSize);
    const std::size_t nacp = kNroSize + kAsetHdr;
    std::memcpy(buf.data() + nacp, "DemoApp", 7);
    std::memcpy(buf.data() + nacp + 0x3060, version, std::strlen(version));
    return buf;
}

void write_bytes(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary);
    ofs.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary);
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::string disk_hash(const std::filesystem::path& p) {
    std::string h, err;
    assert(kaiupdater::sha256_file(p, h, err));
    return h;
}

class FakeHttpClient final : public kaiupdater::HttpClient {
public:
    std::string sums_body;
    std::vector<std::uint8_t> nro_payload;
    bool cancel_during_progress = false;
    std::atomic<bool>* flag_to_flip = nullptr;

    kaiupdater::HttpResponse get(const kaiupdater::HttpRequest&, const std::atomic<bool>* cancel) override {
        kaiupdater::HttpResponse r;
        if (cancel && cancel->load()) {
            r.cancelled = true;
            return r;
        }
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
        if (cancel_during_progress && flag_to_flip) {
            flag_to_flip->store(true);
        }
        if (progress_cb && !progress_cb(nro_payload.size() / 2, nro_payload.size())) {
            out_response.cancelled = true;
            return false;
        }
        std::filesystem::create_directories(dest_part_path.parent_path());
        std::ofstream ofs(dest_part_path, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(nro_payload.data()),
                  static_cast<std::streamsize>(nro_payload.size()));
        out_response.status_code = 200;
        return true;
    }
};

kaiupdater::RepositoryEntry make_demo_entry() {
    kaiupdater::RepositoryEntry entry;
    entry.name = "Demo";
    entry.repo = "owner/demo";
    entry.asset = "Demo.nro";
    entry.target = "sdmc:/switch/Demo/Demo.nro";
    entry.canonical_target_rel = "switch/Demo/Demo.nro";
    entry.sha256_asset = "SHA256SUMS";
    entry.id = entry.repo + "|" + entry.canonical_target_rel;
    return entry;
}

kaiupdater::ManagedAppStatus make_app_status(const kaiupdater::RepositoryEntry& entry,
                                             const std::string& local_ver,
                                             const std::string& local_hash,
                                             const std::string& remote_tag,
                                             const std::vector<std::uint8_t>& remote_bytes,
                                             bool installed) {
    kaiupdater::LocalInventoryItem local;
    local.entry = entry;
    local.installed = installed;
    local.disk_sha256 = local_hash;
    local.effective_local_version = local_ver;

    kaiupdater::ReleaseFetchResult fetch;
    fetch.status = kaiupdater::ReleaseFetchStatus::Ok;
    kaiupdater::ReleaseMetadata rel;
    rel.id = 99;
    rel.tag_name = remote_tag;
    kaiupdater::ReleaseAsset asset;
    asset.id = 5;
    asset.name = "Demo.nro";
    asset.download_url = "https://objects.githubusercontent.com/Demo.nro";
    asset.size = remote_bytes.size();
    asset.sha256_digest = kaiupdater::sha256_hex(remote_bytes);
    rel.assets.push_back(asset);
    if (!entry.sha256_asset.empty()) {
        rel.assets.push_back({6, entry.sha256_asset,
                              "https://objects.githubusercontent.com/SHA256SUMS", 128, "", ""});
    }
    fetch.release = rel;
    return kaiupdater::resolve_app_status(local, fetch);
}

void test_write_ahead_fault_boundaries_and_idempotent_recovery() {
    const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "kaiupdater_test_wal";
    std::filesystem::remove_all(tmp);
    const std::filesystem::path sdmc = tmp / "sdmc";
    const std::filesystem::path state_path = sdmc / "config/kaiupdater/state.json";
    const std::filesystem::path target_abs = sdmc / "switch/Demo/Demo.nro";

    const auto entry = make_demo_entry();
    const auto old_bytes = make_nro_bytes("0.1.0");
    const auto new_bytes = make_nro_bytes("0.2.0");
    const std::string old_hash = kaiupdater::sha256_hex(old_bytes);
    const std::string new_hash = kaiupdater::sha256_hex(new_bytes);

    FakeHttpClient http;
    http.nro_payload = new_bytes;
    http.sums_body = new_hash + "  Demo.nro\n";
    kaiupdater::GitHubClient gh(http);

    struct FaultCase {
        kaiupdater::InstallFaultPoint fault;
        bool expect_new_after_recovery;
        bool expect_recovery_needed;
    };
    const FaultCase cases[] = {
        {kaiupdater::InstallFaultPoint::BeforePreparedJournal, false, false},
        {kaiupdater::InstallFaultPoint::AfterPreparedBeforeBackup, false, true},
        {kaiupdater::InstallFaultPoint::AfterBackupBeforePromotingJournal, false, true},
        {kaiupdater::InstallFaultPoint::AfterPromotingJournalBeforeMove, false, true},
        {kaiupdater::InstallFaultPoint::PromoteMoveFails, false, false},
        {kaiupdater::InstallFaultPoint::AfterPromoteBeforePromotedJournal, true, true},
        {kaiupdater::InstallFaultPoint::AfterPromotedBeforeStateSave, true, true},
        {kaiupdater::InstallFaultPoint::AfterStateSaveBeforeCommittedJournal, true, true},
        {kaiupdater::InstallFaultPoint::AfterCommittedBeforeCleanup, true, true},
    };

    for (const auto& tc : cases) {
        std::filesystem::remove_all(sdmc);
        write_bytes(target_abs, old_bytes);
        kaiupdater::InstallStateStore state;
        kaiupdater::TransactionInstaller installer(sdmc);
        const auto status = make_app_status(entry, "0.1.0", old_hash, "v0.2.0", new_bytes, true);

        const auto fres = installer.install_nro(
            status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 1000, tc.fault);
        assert(!fres.ok);
        if (tc.expect_recovery_needed) {
            assert(fres.recovery_required);
            assert(installer.has_unresolved_journal());
            // New installs MUST be refused while unresolved journal exists!
            const auto blocked = installer.install_nro(
                status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 1001);
            assert(!blocked.ok && blocked.recovery_required);
        }

        // First recovery pass
        const auto r1 = installer.recover_pending_transactions(&state, &state_path);
        assert(!r1.recovery_required);
        assert(!installer.has_unresolved_journal());
        // Second recovery pass (idempotent!)
        const auto r2 = installer.recover_pending_transactions(&state, &state_path);
        assert(r2.status == kaiupdater::RecoveryStatus::Clean);
        assert(std::filesystem::exists(target_abs));

        const std::string expected_final = tc.expect_new_after_recovery ? new_hash : old_hash;
        assert(disk_hash(target_abs) == expected_final);
        if (tc.expect_new_after_recovery) {
            kaiupdater::InstallStateStore reloaded;
            std::string err;
            assert(reloaded.load(state_path, err));
            const auto rec = reloaded.find(entry.id);
            assert(rec.has_value() && rec->installed_sha256 == new_hash && rec->release_tag == "v0.2.0");
        }
    }

    std::filesystem::remove_all(tmp);
}

void test_fs_fault_hooks_and_corrupt_journal() {
    const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "kaiupdater_test_fsfault";
    std::filesystem::remove_all(tmp);
    const std::filesystem::path sdmc = tmp / "sdmc";
    const std::filesystem::path state_path = sdmc / "config/kaiupdater/state.json";
    const std::filesystem::path target_abs = sdmc / "switch/Demo/Demo.nro";

    const auto entry = make_demo_entry();
    const auto old_bytes = make_nro_bytes("0.1.0");
    const auto new_bytes = make_nro_bytes("0.2.0");
    const std::string old_hash = kaiupdater::sha256_hex(old_bytes);
    const std::string new_hash = kaiupdater::sha256_hex(new_bytes);

    FakeHttpClient http;
    http.nro_payload = new_bytes;
    http.sums_body = new_hash + "  Demo.nro\n";
    kaiupdater::GitHubClient gh(http);

    // 1. write_file_atomic fault preserves existing target file on disk
    const std::filesystem::path sample = tmp / "atomic.txt";
    std::string err;
    assert(kaiupdater::write_file_atomic(sample, "ORIGINAL", err));
    const kaiupdater::FsFaultHook fail_after_prev = [](std::string_view stage) {
        return stage != "write_after_prev_backup";
    };
    assert(!kaiupdater::write_file_atomic(sample, "CORRUPT", err, fail_after_prev));
    std::string contents;
    assert(kaiupdater::read_file_bounded(sample, 1024, contents, err) && contents == "ORIGINAL");

    // 2. Journal write fault on Promoting restores backup safely without data loss
    write_bytes(target_abs, old_bytes);
    kaiupdater::InstallStateStore state;
    kaiupdater::TransactionInstaller installer(sdmc);
    const auto status = make_app_status(entry, "0.1.0", old_hash, "v0.2.0", new_bytes, true);
    int write_calls = 0;
    const kaiupdater::FsFaultHook fail_second_journal = [&](std::string_view stage) {
        if (stage == "write_before_swap") {
            ++write_calls;
            return write_calls != 2;
        }
        return true;
    };
    const auto jfail = installer.install_nro(
        status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 1000,
        kaiupdater::InstallFaultPoint::None, fail_second_journal);
    assert(!jfail.ok);
    assert(disk_hash(target_abs) == old_hash);

    // 3. Corrupt / traversal journal is preserved on disk and blocks new installs
    write_text(installer.journal_path(),
               R"({"schema_version":2,"tx_id":"0123456789abcdef","phase":"Promoting","target_rel":"../kaihen/bad.nro","staged_rel":"../evil","backup_rel":"","original_existed":false,"staged_sha256":")" + new_hash + R"("})");
    const auto corrupt_rec = installer.recover_pending_transactions(&state, &state_path);
    assert(corrupt_rec.status == kaiupdater::RecoveryStatus::CorruptJournalPreserved);
    assert(corrupt_rec.recovery_required);
    assert(std::filesystem::exists(installer.journal_path()));
    const auto blocked = installer.install_nro(
        status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 2000);
    assert(!blocked.ok && blocked.recovery_required);

    // 4. Rollback failure never reports rollback success: missing target AND missing backup during Promoting
    std::filesystem::remove(installer.journal_path());
    std::filesystem::remove(target_abs);
    const std::filesystem::path fake_backup = sdmc / "config/kaiupdater/tmp/tx_0123456789abcdef_backup.bak";
    const std::filesystem::path fake_stage = sdmc / "config/kaiupdater/tmp/tx_0123456789abcdef_stage.part";
    write_bytes(fake_stage, new_bytes);
    // Point backup_rel at a missing backup while original_existed == true and target is gone
    write_text(installer.journal_path(),
               R"({"schema_version":2,"tx_id":"0123456789abcdef","phase":"promoting","repo_id":"owner/demo|switch/Demo/Demo.nro","repo":"owner/demo","target_rel":"switch/Demo/Demo.nro","staged_rel":"config/kaiupdater/tmp/tx_0123456789abcdef_stage.part","backup_rel":"config/kaiupdater/tmp/tx_0123456789abcdef_backup.bak","original_existed":true,"original_sha256":")" + old_hash + R"(","staged_sha256":")" + new_hash + R"(","staged_size":16952,"release_id":99,"release_tag":"v0.2.0","asset_id":5,"asset_name":"Demo.nro","installed_at":100})");
    std::filesystem::remove(fake_backup);
    const auto missing_bk_rec = installer.recover_pending_transactions(&state, &state_path);
    assert(missing_bk_rec.status == kaiupdater::RecoveryStatus::Failed);
    assert(missing_bk_rec.recovery_required);

    std::filesystem::remove_all(tmp);
}

void test_safety_rejections_and_cancellation() {
    const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "kaiupdater_test_safety";
    std::filesystem::remove_all(tmp);
    const std::filesystem::path sdmc = tmp / "sdmc";
    const std::filesystem::path state_path = sdmc / "config/kaiupdater/state.json";
    const std::filesystem::path target_abs = sdmc / "switch/Demo/Demo.nro";

    const auto entry = make_demo_entry();
    const auto old_bytes = make_nro_bytes("0.1.0");
    const auto new_bytes = make_nro_bytes("0.2.0");
    const std::string old_hash = kaiupdater::sha256_hex(old_bytes);
    const std::string new_hash = kaiupdater::sha256_hex(new_bytes);
    write_bytes(target_abs, old_bytes);

    FakeHttpClient http;
    http.nro_payload = new_bytes;
    http.sums_body = new_hash + "  Demo.nro\n";
    kaiupdater::GitHubClient gh(http);
    kaiupdater::InstallStateStore state;

    const auto status = make_app_status(entry, "0.1.0", old_hash, "v0.2.0", new_bytes, true);

    // 1. Insufficient SD storage rejects before download
    kaiupdater::TransactionInstaller low_space_installer(
        sdmc, "switch/KaiUpdater/KaiUpdater.nro",
        [](const std::filesystem::path&, std::uint64_t& out_bytes, std::string&) {
            out_bytes = 1024;
            return true;
        });
    const auto low_res = low_space_installer.install_nro(
        status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 1000);
    assert(!low_res.ok && low_res.error.find("Insufficient") != std::string::npos);
    assert(disk_hash(target_abs) == old_hash);

    // 2. External modification between check and commit aborts overwrite
    kaiupdater::TransactionInstaller installer(sdmc);
    const auto stale_hash_status = make_app_status(
        entry, "0.1.0", std::string(64, 'e'), "v0.2.0", new_bytes, true);
    const auto ext_res = installer.install_nro(
        stale_hash_status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 1000);
    assert(!ext_res.ok && ext_res.error.find("modified externally") != std::string::npos);
    assert(disk_hash(target_abs) == old_hash);

    // 3. Switch 1 / Non-Switch2 OUN0 NRO rejected
    const auto sw1_bytes = make_nro_bytes("0.2.0", false);
    http.nro_payload = sw1_bytes;
    http.sums_body = kaiupdater::sha256_hex(sw1_bytes) + "  Demo.nro\n";
    const auto sw1_status = make_app_status(entry, "0.1.0", old_hash, "v0.2.0", sw1_bytes, true);
    const auto sw1_res = installer.install_nro(
        sw1_status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 1000);
    assert(!sw1_res.ok && sw1_res.error.find("Switch 2") != std::string::npos);
    assert(disk_hash(target_abs) == old_hash);

    // 4. Unauthorized & Protected destinations refused
    auto unauth_entry = entry;
    unauth_entry.target = "sdmc:/Demo.nro";
    unauth_entry.canonical_target_rel = "Demo.nro";
    auto unauth_status = make_app_status(unauth_entry, "", "", "v0.2.0", new_bytes, false);
    const auto unauth_res = installer.install_nro(
        unauth_status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, nullptr, 1000);
    assert(!unauth_res.ok);

    // 5. Cancellation during download cleanly leaves target untouched and no journal behind
    http.nro_payload = new_bytes;
    http.sums_body = new_hash + "  Demo.nro\n";
    std::atomic<bool> cancel{false};
    http.cancel_during_progress = true;
    http.flag_to_flip = &cancel;
    const auto cancel_res = installer.install_nro(
        status, gh, kaiupdater::AppConfig{}, state, state_path,
        [&](std::uint64_t, std::uint64_t) { return !cancel.load(); },
        &cancel, 1000);
    assert(!cancel_res.ok && cancel_res.cancelled);
    assert(!std::filesystem::exists(installer.journal_path()));
    assert(disk_hash(target_abs) == old_hash);

    // 6. Clean install succeeds & leaves no journal or temp artifacts
    http.cancel_during_progress = false;
    cancel.store(false);
    const auto ok_res = installer.install_nro(
        status, gh, kaiupdater::AppConfig{}, state, state_path, nullptr, &cancel, 2000);
    assert(ok_res.ok && ok_res.installed_sha256 == new_hash);
    assert(!std::filesystem::exists(installer.journal_path()));
    assert(disk_hash(target_abs) == new_hash);

    std::filesystem::remove_all(tmp);
}

} // namespace

int main() {
    test_write_ahead_fault_boundaries_and_idempotent_recovery();
    test_fs_fault_hooks_and_corrupt_journal();
    test_safety_rejections_and_cancellation();
    return 0;
}
