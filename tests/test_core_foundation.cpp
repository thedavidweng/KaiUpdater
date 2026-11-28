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
    // NIST 448-bit & 2-block vectors
    assert(kaiupdater::sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
           "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    assert(kaiupdater::sha256_hex(
               "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
               "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu") ==
           "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");

    // Block-boundary (55, 56, 63, 64, 65 bytes) and incremental chunked update parity
    for (std::size_t len : {55u, 56u, 63u, 64u, 65u, 131073u}) {
        std::string buf(len, '\0');
        for (std::size_t i = 0; i < len; ++i) {
            buf[i] = static_cast<char>('A' + (i % 26));
        }
        const std::string one_shot = kaiupdater::sha256_hex(buf);
        kaiupdater::Sha256 inc;
        for (std::size_t off = 0; off < len; off += 17) {
            const std::size_t n = std::min<std::size_t>(17, len - off);
            inc.update(std::string_view(buf.data() + off, n));
        }
        assert(inc.finalize_hex() == one_shot);
    }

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

    // Malformed / truncated / out-of-range NRO structures
    std::vector<std::uint8_t> bad(64, 0);
    assert(!kaiupdater::parse_nro_memory(bad).valid_nro);

    // Bad mod_offset pointing outside nro_size
    auto bad_mod = ns2;
    write_le32(bad_mod, 4, 0x1F0);
    assert(!kaiupdater::parse_nro_memory(bad_mod).valid_nro);

    // Non-NRO0 segment out of bounds (text_offset + text_size > nro_size)
    auto bad_seg = ns2;
    write_le32(bad_seg, 0x20, 0x100);
    write_le32(bad_seg, 0x24, 0x180);
    assert(!kaiupdater::parse_nro_memory(bad_seg).valid_nro);

    // Overlapping icon and NACP inside ASET
    auto bad_aset = ns2;
    write_le64(bad_aset, 0x200 + 24, 0x38 + 4);
    assert(!kaiupdater::parse_nro_memory(bad_aset).valid_aset);

    // Truncated ASET NACP size (< 0x4000)
    auto bad_nacp = ns2;
    write_le64(bad_nacp, 0x200 + 32, 0x1000);
    assert(!kaiupdater::parse_nro_memory(bad_nacp).valid_aset);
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
