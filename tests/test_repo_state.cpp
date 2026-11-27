#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "kaiupdater/asset_matcher.hpp"
#include "kaiupdater/install_state.hpp"
#include "kaiupdater/repo_config.hpp"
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

void write_test_nro(const std::filesystem::path& path, const char* version) {
    std::filesystem::create_directories(path.parent_path());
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
    std::memcpy(buf.data() + nacp, "TestApp", 7);
    std::memcpy(buf.data() + nacp + 0x3060, version, std::strlen(version));
    std::ofstream ofs(path, std::ios::binary);
    ofs.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
}

void test_repos_and_protected_paths() {
    const std::string json = R"({
      "apps": [
        {
          "name": "KaiLocale",
          "repo": "thedavidweng/kailocale",
          "asset": "KaiLocale.nro",
          "target": "sdmc:/switch/KaiLocale/KaiLocale.nro",
          "sha256_asset": "SHA256SUMS"
        },
        {
          "name": "BetaApp",
          "repo": "owner/beta-app",
          "asset": "Beta-*.nro",
          "target": "/switch/BetaApp/BetaApp.nro",
          "prerelease": true
        }
      ]
    })";
    std::vector<kaiupdater::RepositoryEntry> entries;
    std::string err;
    assert(kaiupdater::parse_repos_json(json, entries, err));
    assert(entries.size() == 2);
    assert(entries[0].canonical_target_rel == "switch/KaiLocale/KaiLocale.nro");
    assert(entries[1].canonical_target_rel == "switch/BetaApp/BetaApp.nro");
    assert(entries[1].prerelease);

    // Reject path traversal and bad repo
    std::string bad_json = R"({"apps":[{"name":"X","repo":"bad","asset":"*.nro","target":"sdmc:/switch/x.nro"}]})";
    assert(!kaiupdater::parse_repos_json(bad_json, entries, err));
    bad_json = R"({"apps":[{"name":"X","repo":"a/b","asset":"*.nro","target":"sdmc:/switch/../kaihen/x.nro"}]})";
    assert(!kaiupdater::parse_repos_json(bad_json, entries, err));

    // Protected paths
    assert(kaiupdater::is_protected_path("sdmc:/kaihen/bin/hen/main"));
    assert(kaiupdater::is_protected_path("sdmc:/hbmenu.nro"));
    assert(kaiupdater::is_protected_path("sdmc:/switch/KaiUpdater/KaiUpdater.nro"));
    assert(kaiupdater::is_protected_path("nand:/title/something"));
    assert(!kaiupdater::is_protected_path("sdmc:/switch/KaiLocale/KaiLocale.nro"));
}

void test_asset_matcher() {
    kaiupdater::RepositoryEntry entry;
    entry.asset = "App-*.nro";
    entry.sha256_asset = "SHA256SUMS";

    std::vector<kaiupdater::ReleaseAsset> assets = {
        {1, "App-v1.0.nro", "https://example/App-v1.0.nro", 100, "", ""},
        {2, "SHA256SUMS", "https://example/SHA256SUMS", 64, "", ""},
        {3, "App-v1.0.zip", "https://example/App-v1.0.zip", 200, "", ""},
    };

    const auto m1 = kaiupdater::match_release_assets(entry, assets);
    assert(m1.status == kaiupdater::AssetMatchStatus::Matched);
    assert(m1.asset.has_value() && m1.asset->id == 1);
    assert(m1.checksum_asset.has_value() && m1.checksum_asset->id == 2);

    // Ambiguous when 2 assets match
    assets.push_back({4, "App-v1.0-debug.nro", "https://example/App-v1.0-debug.nro", 120, "", ""});
    const auto m2 = kaiupdater::match_release_assets(entry, assets);
    assert(m2.status == kaiupdater::AssetMatchStatus::Ambiguous);
    assert(m2.candidate_names.size() == 2);

    // NotFound
    entry.asset = "Other-*.nro";
    const auto m3 = kaiupdater::match_release_assets(entry, assets);
    assert(m3.status == kaiupdater::AssetMatchStatus::NotFound);
}

void test_state_invalidation() {
    const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "kaiupdater_test_state";
    std::filesystem::remove_all(tmp);
    const std::filesystem::path sdmc = tmp / "sdmc";
    const std::filesystem::path nro_path = sdmc / "switch/TestApp/TestApp.nro";
    write_test_nro(nro_path, "0.2.0");

    std::string hash_v020;
    std::string err;
    assert(kaiupdater::sha256_file(nro_path, hash_v020, err));

    kaiupdater::RepositoryEntry entry;
    entry.name = "TestApp";
    entry.repo = "owner/testapp";
    entry.asset = "TestApp.nro";
    entry.target = "sdmc:/switch/TestApp/TestApp.nro";
    entry.canonical_target_rel = "switch/TestApp/TestApp.nro";
    entry.id = entry.repo + "|" + entry.canonical_target_rel;

    kaiupdater::InstallStateStore store;
    kaiupdater::InstallationRecord rec;
    rec.repo_id = entry.id;
    rec.repo = entry.repo;
    rec.target_path = entry.canonical_target_rel;
    rec.release_id = 42;
    rec.release_tag = "v0.2.0-ns2";
    rec.asset_id = 7;
    rec.asset_name = "TestApp.nro";
    rec.installed_paths = {entry.canonical_target_rel};
    rec.installed_sha256 = hash_v020;
    store.upsert(rec);

    const std::filesystem::path state_path = sdmc / "config/kaiupdater/state.json";
    assert(store.save(state_path, err));

    kaiupdater::InstallStateStore reloaded;
    assert(reloaded.load(state_path, err));
    auto inv1 = kaiupdater::inspect_local_inventory({entry}, reloaded, sdmc, true);
    assert(inv1.size() == 1);
    assert(inv1[0].installed && inv1[0].state_valid && !inv1[0].state_invalidated_externally);
    assert(inv1[0].effective_local_version == "v0.2.0-ns2");

    // External modification: overwrite NRO with version 0.2.5 outside KaiUpdater
    write_test_nro(nro_path, "0.2.5");
    auto inv2 = kaiupdater::inspect_local_inventory({entry}, reloaded, sdmc, true);
    assert(inv2[0].installed && !inv2[0].state_valid && inv2[0].state_invalidated_externally);
    assert(inv2[0].effective_local_version == "0.2.5");
    assert(!reloaded.find(entry.id).has_value());

    std::filesystem::remove_all(tmp);
}

} // namespace

int main() {
    test_repos_and_protected_paths();
    test_asset_matcher();
    test_state_invalidation();
    return 0;
}
