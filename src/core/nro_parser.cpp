#include "kaiupdater/nro_parser.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace kaiupdater {

namespace {

constexpr std::uint32_t kNroMagic = 0x304F524Eu;     // "NRO0"
constexpr std::uint32_t kMod0Magic = 0x30444F4Du;    // "MOD0"
constexpr std::uint32_t kOun0Magic = 0x304E554Fu;    // "OUN0"
constexpr std::uint32_t kLny2Magic = 0x32594E4Cu;    // "LNY2"
constexpr std::uint32_t kAsetMagic = 0x54455341u;    // "ASET"

constexpr std::size_t kNroHeaderMinSize = 0x80;
constexpr std::size_t kMod0HeaderSize = 0x1C;
constexpr std::size_t kMod0ExtensionSize = 0x0C;
constexpr int kMod0MaxExtensions = 8;
constexpr std::size_t kAsetHeaderSize = 0x38;
constexpr std::size_t kNacpMinSize = 0x4000;
constexpr std::size_t kNacpDisplayVersionOffset = 0x3060;
constexpr std::size_t kNacpDisplayVersionSize = 0x10;

std::uint32_t read_le32(std::span<const std::uint8_t> buf, std::size_t off) {
    return static_cast<std::uint32_t>(buf[off]) |
           (static_cast<std::uint32_t>(buf[off + 1]) << 8) |
           (static_cast<std::uint32_t>(buf[off + 2]) << 16) |
           (static_cast<std::uint32_t>(buf[off + 3]) << 24);
}

std::uint64_t read_le64(std::span<const std::uint8_t> buf, std::size_t off) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(buf[off + static_cast<std::size_t>(i)]) << (i * 8);
    }
    return v;
}

std::string read_cstr(std::span<const std::uint8_t> buf, std::size_t off, std::size_t max_len) {
    if (off >= buf.size()) {
        return {};
    }
    const std::size_t avail = std::min(max_len, buf.size() - off);
    std::size_t len = 0;
    while (len < avail && buf[off + len] != 0) {
        ++len;
    }
    while (len > 0 && (buf[off + len - 1] == ' ' || buf[off + len - 1] == '\t' ||
                       buf[off + len - 1] == '\r' || buf[off + len - 1] == '\n')) {
        --len;
    }
    return std::string(reinterpret_cast<const char*>(buf.data() + off), len);
}

void parse_mod0_span(std::span<const std::uint8_t> mod0, NroMetadata& meta) {
    if (mod0.size() < kMod0HeaderSize || read_le32(mod0, 0) != kMod0Magic) {
        return;
    }
    for (int i = 0; i < kMod0MaxExtensions; ++i) {
        const std::size_t off = kMod0HeaderSize + static_cast<std::size_t>(i) * kMod0ExtensionSize;
        if (off + kMod0ExtensionSize > mod0.size()) {
            break;
        }
        const std::uint32_t magic = read_le32(mod0, off);
        if (magic == kOun0Magic) {
            const std::uint32_t plat = read_le32(mod0, off + 4);
            if (plat == 1) {
                meta.platform = NroPlatformTarget::Switch1;
            } else if (plat == 2) {
                meta.platform = NroPlatformTarget::Switch2;
            }
            break;
        }
        if (magic == kLny2Magic) {
            meta.abi_revision = read_le32(mod0, off + 4);
            continue;
        }
        if ((magic & 0x00FFFFFFu) != 0x00594E4Cu) { // "LNY"
            break;
        }
    }
}

void parse_nacp_fields(std::span<const std::uint8_t> nacp, NroMetadata& meta) {
    if (nacp.size() < kNacpMinSize) {
        return;
    }
    // Note: TitlesDataFormat == 0 uses 16 uncompressed NacpLanguageEntry records.
    for (std::size_t i = 0; i < 16; ++i) {
        const std::size_t entry_off = i * 0x300u;
        const std::string name = read_cstr(nacp, entry_off, 0x200u);
        const std::string author = read_cstr(nacp, entry_off + 0x200u, 0x100u);
        if (!name.empty() || !author.empty()) {
            meta.title = name;
            meta.author = author;
            break;
        }
    }
    meta.display_version = read_cstr(nacp, kNacpDisplayVersionOffset, kNacpDisplayVersionSize);
    meta.valid_nacp = true;
}

} // namespace

NroMetadata parse_nro_memory(std::span<const std::uint8_t> bytes) {
    NroMetadata meta;
    meta.file_size = bytes.size();
    if (bytes.size() < kNroHeaderMinSize) {
        meta.error = "File smaller than NRO header";
        return meta;
    }

    const std::uint32_t mod_offset = read_le32(bytes, 4);
    const std::uint32_t magic = read_le32(bytes, 0x10);
    const std::uint32_t nro_size = read_le32(bytes, 0x18);
    if (magic != kNroMagic) {
        meta.error = "Missing NRO0 magic";
        return meta;
    }
    if (nro_size < kNroHeaderMinSize || nro_size > bytes.size()) {
        meta.error = "Invalid NRO0 size";
        return meta;
    }

    meta.valid_nro = true;
    meta.nro_size = nro_size;

    if (mod_offset < nro_size) {
        parse_mod0_span(bytes.subspan(mod_offset, nro_size - mod_offset), meta);
    }

    if (bytes.size() - nro_size < kAsetHeaderSize) {
        return meta;
    }
    const auto aset = bytes.subspan(nro_size);
    const std::uint32_t aset_magic = read_le32(aset, 0);
    const std::uint32_t aset_ver = read_le32(aset, 4);
    if (aset_magic != kAsetMagic || aset_ver != 0) {
        return meta;
    }

    const std::uint64_t icon_off = read_le64(aset, 8);
    const std::uint64_t icon_sz = read_le64(aset, 16);
    const std::uint64_t nacp_off = read_le64(aset, 24);
    const std::uint64_t nacp_sz = read_le64(aset, 32);

    meta.valid_aset = true;
    if (icon_sz > 0 && icon_off <= aset.size() && icon_sz <= aset.size() - icon_off) {
        meta.icon_offset = static_cast<std::uint64_t>(nro_size) + icon_off;
        meta.icon_size = icon_sz;
    }
    if (nacp_sz >= kNacpMinSize && nacp_off <= aset.size() && nacp_sz <= aset.size() - nacp_off) {
        parse_nacp_fields(aset.subspan(static_cast<std::size_t>(nacp_off), kNacpMinSize), meta);
    }

    return meta;
}

NroMetadata parse_nro_file(const std::filesystem::path& path) {
    NroMetadata meta;
    std::error_code ec;
    const std::uint64_t total_size = std::filesystem::file_size(path, ec);
    if (ec) {
        meta.error = "Unable to stat NRO file";
        return meta;
    }
    meta.file_size = total_size;
    if (total_size < kNroHeaderMinSize) {
        meta.error = "File smaller than NRO header";
        return meta;
    }

    std::FILE* fp = std::fopen(path.string().c_str(), "rb");
    if (!fp) {
        meta.error = "Unable to open NRO file";
        return meta;
    }

    std::array<std::uint8_t, kNroHeaderMinSize> hdr{};
    if (std::fread(hdr.data(), 1, hdr.size(), fp) != hdr.size()) {
        std::fclose(fp);
        meta.error = "Failed reading NRO header";
        return meta;
    }

    const std::uint32_t mod_offset = read_le32(hdr, 4);
    const std::uint32_t magic = read_le32(hdr, 0x10);
    const std::uint32_t nro_size = read_le32(hdr, 0x18);
    if (magic != kNroMagic) {
        std::fclose(fp);
        meta.error = "Missing NRO0 magic";
        return meta;
    }
    if (nro_size < kNroHeaderMinSize || nro_size > total_size) {
        std::fclose(fp);
        meta.error = "Invalid NRO0 size";
        return meta;
    }

    meta.valid_nro = true;
    meta.nro_size = nro_size;

    if (mod_offset < nro_size) {
        std::array<std::uint8_t, kMod0HeaderSize + kMod0MaxExtensions * kMod0ExtensionSize> mod0{};
        const std::size_t to_read = std::min<std::size_t>(mod0.size(), nro_size - mod_offset);
        if (std::fseek(fp, static_cast<long>(mod_offset), SEEK_SET) == 0 &&
            std::fread(mod0.data(), 1, to_read, fp) == to_read) {
            parse_mod0_span(std::span<const std::uint8_t>(mod0.data(), to_read), meta);
        }
    }

    if (total_size - nro_size >= kAsetHeaderSize &&
        std::fseek(fp, static_cast<long>(nro_size), SEEK_SET) == 0) {
        std::array<std::uint8_t, kAsetHeaderSize> aset{};
        if (std::fread(aset.data(), 1, aset.size(), fp) == aset.size() &&
            read_le32(aset, 0) == kAsetMagic && read_le32(aset, 4) == 0) {
            meta.valid_aset = true;
            const std::uint64_t aset_avail = total_size - nro_size;
            const std::uint64_t icon_off = read_le64(aset, 8);
            const std::uint64_t icon_sz = read_le64(aset, 16);
            const std::uint64_t nacp_off = read_le64(aset, 24);
            const std::uint64_t nacp_sz = read_le64(aset, 32);

            if (icon_sz > 0 && icon_off <= aset_avail && icon_sz <= aset_avail - icon_off) {
                meta.icon_offset = static_cast<std::uint64_t>(nro_size) + icon_off;
                meta.icon_size = icon_sz;
            }
            if (nacp_sz >= kNacpMinSize && nacp_off <= aset_avail && nacp_sz <= aset_avail - nacp_off) {
                std::vector<std::uint8_t> nacp_buf(kNacpMinSize);
                const std::uint64_t abs_nacp = static_cast<std::uint64_t>(nro_size) + nacp_off;
                if (std::fseek(fp, static_cast<long>(abs_nacp), SEEK_SET) == 0 &&
                    std::fread(nacp_buf.data(), 1, kNacpMinSize, fp) == kNacpMinSize) {
                    parse_nacp_fields(nacp_buf, meta);
                }
            }
        }
    }

    std::fclose(fp);
    return meta;
}

bool read_nro_icon_bytes(const std::filesystem::path& path,
                         const NroMetadata& meta,
                         std::vector<std::uint8_t>& out_jpeg,
                         std::size_t max_bytes) {
    out_jpeg.clear();
    if (!meta.valid_aset || meta.icon_size == 0 || meta.icon_size > max_bytes) {
        return false;
    }
    std::FILE* fp = std::fopen(path.string().c_str(), "rb");
    if (!fp) {
        return false;
    }
    if (std::fseek(fp, static_cast<long>(meta.icon_offset), SEEK_SET) != 0) {
        std::fclose(fp);
        return false;
    }
    out_jpeg.resize(static_cast<std::size_t>(meta.icon_size));
    const std::size_t read_n = std::fread(out_jpeg.data(), 1, out_jpeg.size(), fp);
    std::fclose(fp);
    if (read_n != out_jpeg.size()) {
        out_jpeg.clear();
        return false;
    }
    return true;
}

} // namespace kaiupdater
