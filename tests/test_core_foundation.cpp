#include <cassert>
#include <cstring>
#include <filesystem>
#include <vector>

#include "kaiupdater/nro_parser.hpp"
#include "kaiupdater/sha256.hpp"
#include "kaiupdater/version.hpp"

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

std::vector<std::uint8_t> build_synthetic_nro(std::uint32_t platform,
                                              const char* title,
                                              const char* author,
                                              const char* version) {
    constexpr std::uint32_t kModOff = 0x80;
    constexpr std::uint32_t kNroSize = 0x200;
    constexpr std::uint32_t kIconSize = 16;
    constexpr std::uint32_t kNacpSize = 0x4000;
    constexpr std::uint32_t kAsetHdr = 0x38;

    std::vector<std::uint8_t> buf(kNroSize + kAsetHdr + kIconSize + kNacpSize, 0);
    // NRO start
    write_le32(buf, 4, kModOff);
    // NRO0 header at 0x10
    write_le32(buf, 0x10, 0x304F524Eu); // NRO0
    write_le32(buf, 0x18, kNroSize);
    // MOD0 + LNY2 + OUN0
    write_le32(buf, kModOff, 0x30444F4Du); // MOD0
    write_le32(buf, kModOff + 0x1C, 0x32594E4Cu); // LNY2
    write_le32(buf, kModOff + 0x20, 0x12345678u);
    if (platform != 0) {
        write_le32(buf, kModOff + 0x28, 0x304E554Fu); // OUN0
        write_le32(buf, kModOff + 0x2C, platform);
        write_le32(buf, kModOff + 0x30, 1);
    }
    // ASET at kNroSize
    write_le32(buf, kNroSize, 0x54455341u); // ASET
    write_le32(buf, kNroSize + 4, 0);
    write_le64(buf, kNroSize + 8, kAsetHdr);
    write_le64(buf, kNroSize + 16, kIconSize);
    write_le64(buf, kNroSize + 24, kAsetHdr + kIconSize);
    write_le64(buf, kNroSize + 32, kNacpSize);
    // Fake JPEG marker
    buf[kNroSize + kAsetHdr] = 0xFF;
    buf[kNroSize + kAsetHdr + 1] = 0xD8;
    // NACP
    const std::size_t nacp_base = kNroSize + kAsetHdr + kIconSize;
    std::memcpy(buf.data() + nacp_base, title, std::strlen(title));
    std::memcpy(buf.data() + nacp_base + 0x200, author, std::strlen(author));
    std::memcpy(buf.data() + nacp_base + 0x3060, version, std::strlen(version));
    return buf;
}

void test_sha256() {
    assert(kaiupdater::sha256_hex("") ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    assert(kaiupdater::sha256_hex("abc") ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const auto gh = kaiupdater::parse_github_sha256_digest(
        "SHA256:BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD");
    assert(gh.has_value());
    assert(*gh == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(!kaiupdater::parse_github_sha256_digest("md5:1234").has_value());

    const std::string sums =
        "# comment\n"
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  switch/App/App.nro\n"
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855 *Other.nro\n";
    assert(kaiupdater::parse_checksum_manifest(sums, "App.nro") ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(kaiupdater::parse_checksum_manifest(sums, "Other.nro") ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    assert(!kaiupdater::parse_checksum_manifest(sums, "Missing.nro").has_value());
}

void test_nro_parser() {
    const auto ns2 = build_synthetic_nro(2, "KaiTest", "thedavidweng", "0.2.6");
    const auto m2 = kaiupdater::parse_nro_memory(ns2);
    assert(m2.valid_nro && m2.valid_aset && m2.valid_nacp);
    assert(m2.platform == kaiupdater::NroPlatformTarget::Switch2);
    assert(m2.abi_revision == 0x12345678u);
    assert(m2.title == "KaiTest");
    assert(m2.author == "thedavidweng");
    assert(m2.display_version == "0.2.6");
    assert(m2.icon_size == 16);

    const auto ns1 = build_synthetic_nro(0, "LegacyApp", "dev", "1.0.0");
    const auto m1 = kaiupdater::parse_nro_memory(ns1);
    assert(m1.valid_nro && m1.valid_nacp);
    assert(m1.platform == kaiupdater::NroPlatformTarget::Unknown);

    // Malformed / truncated inputs
    std::vector<std::uint8_t> bad(64, 0);
    assert(!kaiupdater::parse_nro_memory(bad).valid_nro);
}

void test_version() {
    using kaiupdater::VersionComparison;
    assert(kaiupdater::compare_versions("0.2.5", "v0.2.6") == VersionComparison::RemoteNewer);
    assert(kaiupdater::compare_versions("1.6.2", "v1.6.2-ns2") == VersionComparison::Equal);
    assert(kaiupdater::compare_versions("2.0.0", "v1.9.9") == VersionComparison::LocalNewer);
    assert(kaiupdater::compare_versions("1.0.0-rc.1", "v1.0.0") == VersionComparison::RemoteNewer);
    assert(kaiupdater::compare_versions("1.0.0-alpha.1", "1.0.0-beta") == VersionComparison::RemoteNewer);
    assert(kaiupdater::compare_versions("1.0.0-beta.2-ns2", "v1.0.0-beta.10") == VersionComparison::RemoteNewer);
    assert(kaiupdater::compare_versions("nightly", "v1.0.0") == VersionComparison::Unknown);
    assert(kaiupdater::compare_versions("1.0.0", "20261127") == VersionComparison::Unknown);
}

} // namespace

int main() {
    test_sha256();
    test_nro_parser();
    test_version();
    return 0;
}
