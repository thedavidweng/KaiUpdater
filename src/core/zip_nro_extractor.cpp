#include "kaiupdater/zip_nro_extractor.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#include <fcntl.h>
#include <unistd.h>
#include <zlib.h>

#include "kaiupdater/sha256.hpp"

namespace kaiupdater {

namespace {

constexpr std::uint32_t kEocdSignature = 0x06054b50u;
constexpr std::uint32_t kLocalSignature = 0x04034b50u;
constexpr std::uint32_t kCentralSignature = 0x02014b50u;
constexpr std::uint32_t kZip64EocdSignature = 0x06064b50u;
constexpr std::uint32_t kZip64LocatorSignature = 0x07064b50u;
constexpr std::uint16_t kZip64ExtraId = 0x0001u;
constexpr std::uint64_t kZip64Sentinel32 = 0xFFFFFFFFull;
constexpr std::uint32_t kZip64Sentinel16 = 0xFFFFu;
constexpr std::size_t kMaxComment = 64u * 1024u;
constexpr std::size_t kIoChunk = 64u * 1024u;
constexpr std::uint64_t kRatioFloorCompressed = 4096;

constexpr std::uint32_t kSIfLnk = 0120000;
constexpr std::uint32_t kSIfChr = 0020000;
constexpr std::uint32_t kSIfBlk = 0060000;
constexpr std::uint32_t kSIfIfo = 0010000;
constexpr std::uint32_t kSIfSock = 0140000;
constexpr std::uint32_t kModeTypeMask = 0170000;

struct CdEntry {
    std::uint16_t flags = 0;
    std::uint16_t method = 0;
    std::uint32_t crc32 = 0;
    std::uint64_t compressed_size = 0;
    std::uint64_t uncompressed_size = 0;
    std::uint64_t local_offset = 0;
    std::uint16_t version_made_by = 0;
    std::uint32_t external_attr = 0;
    std::string name;
    bool directory = false;
    bool documentation = false;
    bool nro = false;
};

std::uint16_t read_u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t read_u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t read_u64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return v;
}

struct FileCloser {
    void operator()(std::FILE* fp) const noexcept {
        if (fp != nullptr) {
            std::fclose(fp);
        }
    }
};
using UniqueFile = std::unique_ptr<std::FILE, FileCloser>;

bool seek_u64(std::FILE* fp, std::uint64_t offset) {
#if defined(__SWITCH__) || defined(__SWITCH2__)
    static_assert(sizeof(long) >= 8, "Switch 2 newlib LP64 expected");
    if (offset > static_cast<std::uint64_t>(std::numeric_limits<long>::max())) {
        return false;
    }
    return std::fseek(fp, static_cast<long>(offset), SEEK_SET) == 0;
#else
    if (offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) {
        return false;
    }
    return ::fseeko(fp, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

bool read_exact(std::FILE* in, std::uint64_t offset, void* dst, std::size_t n, std::string& err) {
    if (n == 0) {
        return true;
    }
    if (!seek_u64(in, offset) || std::fread(dst, 1, n, in) != n) {
        err = "Truncated or corrupt ZIP archive";
        return false;
    }
    return true;
}

std::string ascii_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const unsigned char ch : s) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

bool is_documentation_name(std::string_view base) {
    const std::string lower = ascii_lower(base);
    std::string_view stem(lower);
    if (stem.ends_with(".md")) {
        stem.remove_suffix(3);
    } else if (stem.ends_with(".txt")) {
        stem.remove_suffix(4);
    }
    return stem == "readme" || stem == "license" || stem == "licence" ||
           stem == "copying" || stem == "changelog" || stem == "notice";
}

bool path_is_safe(std::string_view name, std::string& err) {
    if (name.empty()) {
        err = "ZIP entry has an empty name";
        return false;
    }
    if (name.find('\\') != std::string_view::npos) {
        err = "ZIP entry path contains a backslash";
        return false;
    }
    if (name.find(':') != std::string_view::npos) {
        err = "ZIP entry path contains a drive letter or colon";
        return false;
    }
    if (name.front() == '/') {
        err = "ZIP entry path is absolute";
        return false;
    }
    std::size_t pos = 0;
    while (pos < name.size()) {
        const std::size_t slash = name.find('/', pos);
        const std::string_view seg = slash == std::string_view::npos
            ? name.substr(pos)
            : name.substr(pos, slash - pos);
        if (seg.empty()) {
            err = "ZIP entry path is absolute or has an empty segment";
            return false;
        }
        if (seg == "." || seg == "..") {
            err = "ZIP entry path contains '.' or '..'";
            return false;
        }
        for (const unsigned char ch : seg) {
            if (ch < 0x20 || ch == 0x7F || ch == 0) {
                err = "ZIP entry path contains a control character";
                return false;
            }
        }
        if (slash == std::string_view::npos) {
            break;
        }
        pos = slash + 1;
        if (pos == name.size()) {
            break;
        }
    }
    return true;
}

bool protected_nro_member(std::string_view name) {
    const std::string lower = ascii_lower(name);
    if (lower.find("/kaihen/") != std::string::npos ||
        lower.find("/atmosphere/") != std::string::npos ||
        lower.find("/bootloader/") != std::string::npos ||
        lower.rfind("kaihen/", 0) == 0 ||
        lower.rfind("atmosphere/", 0) == 0 ||
        lower.rfind("bootloader/", 0) == 0) {
        return true;
    }
    const auto slash = lower.rfind('/');
    const std::string base = slash == std::string::npos ? lower : lower.substr(slash + 1);
    if (base == "hbmenu.nro" || base == "kaiupdater.nro") {
        return true;
    }
    if (base.size() >= 7 && base.compare(base.size() - 7, 7, "-plugin") == 0) {
        return true;
    }
    return false;
}

bool is_special_unix(const CdEntry& entry) {
    if ((entry.version_made_by >> 8) != 3) {
        return false;
    }
    const std::uint32_t mode = (entry.external_attr >> 16) & kModeTypeMask;
    return mode == kSIfLnk || mode == kSIfChr || mode == kSIfBlk ||
           mode == kSIfIfo || mode == kSIfSock;
}

bool apply_zip64_extra(const std::uint8_t* extra, std::uint16_t extra_len, CdEntry& entry, std::string& err) {
    bool need_uncomp = entry.uncompressed_size == kZip64Sentinel32;
    bool need_comp = entry.compressed_size == kZip64Sentinel32;
    bool need_off = entry.local_offset == kZip64Sentinel32;
    std::size_t i = 0;
    while (i + 4 <= extra_len) {
        const std::uint16_t id = read_u16(extra + i);
        const std::uint16_t size = read_u16(extra + i + 2);
        i += 4;
        if (i + size > extra_len) {
            err = "Truncated or invalid ZIP64 extra field";
            return false;
        }
        if (id == kZip64ExtraId) {
            std::size_t cursor = 0;
            auto take64 = [&](std::uint64_t& dest, bool needed) -> bool {
                if (!needed) {
                    return true;
                }
                if (cursor + 8 > size) {
                    err = "Truncated or invalid ZIP64 extra field";
                    return false;
                }
                dest = read_u64(extra + i + cursor);
                cursor += 8;
                return true;
            };
            if (!take64(entry.uncompressed_size, need_uncomp) ||
                !take64(entry.compressed_size, need_comp) ||
                !take64(entry.local_offset, need_off)) {
                return false;
            }
            need_uncomp = false;
            need_comp = false;
            need_off = false;
        }
        i += size;
    }
    if (i != extra_len || need_uncomp || need_comp || need_off) {
        err = "Truncated or invalid ZIP64 extra field";
        return false;
    }
    return true;
}

bool locate_eocd(std::FILE* in,
                 std::uint64_t file_size,
                 std::uint64_t& eocd_off,
                 std::vector<std::uint8_t>& eocd,
                 std::string& err) {
    if (file_size < 22) {
        err = "Truncated or corrupt ZIP archive";
        return false;
    }
    const std::uint64_t scan = std::min<std::uint64_t>(file_size, kMaxComment + 22);
    const std::uint64_t start = file_size - scan;
    std::vector<std::uint8_t> tail(static_cast<std::size_t>(scan));
    if (!read_exact(in, start, tail.data(), tail.size(), err)) {
        return false;
    }
    for (std::size_t i = tail.size() - 22; ; --i) {
        if (read_u32(tail.data() + i) == kEocdSignature) {
            const std::uint16_t comment_len = read_u16(tail.data() + i + 20);
            if (i + 22ull + comment_len == tail.size()) {
                eocd_off = start + i;
                eocd.assign(tail.begin() + static_cast<std::ptrdiff_t>(i),
                            tail.begin() + static_cast<std::ptrdiff_t>(i) + 22);
                return true;
            }
        }
        if (i == 0) {
            break;
        }
    }
    err = "Truncated or corrupt ZIP archive";
    return false;
}

void unlink_quiet(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

bool fsync_file(const std::filesystem::path& path, std::string& err) {
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        err = "Failed to fsync extracted NRO";
        return false;
    }
    const int rc = ::fsync(fd);
    ::close(fd);
    if (rc != 0) {
        err = "Failed to fsync extracted NRO";
        return false;
    }
    return true;
}

} // namespace

bool extract_single_nro_from_zip(const std::filesystem::path& zip_path,
                                 const std::filesystem::path& dest_staging_file_path,
                                 std::string_view expected_member_path,
                                 std::string_view expected_extracted_nro_sha256,
                                 const ZipExtractLimits& limits,
                                 std::string& out_extracted_sha256,
                                 std::uint64_t& out_extracted_size,
                                 std::string& out_error) {
    out_extracted_sha256.clear();
    out_extracted_size = 0;
    unlink_quiet(dest_staging_file_path);

    std::error_code fs_ec;
    const auto raw_size = std::filesystem::file_size(zip_path, fs_ec);
    UniqueFile in_file(std::fopen(zip_path.c_str(), "rb"));
    if (fs_ec || !in_file) {
        out_error = "Failed to open ZIP archive";
        return false;
    }
    std::FILE* in = in_file.get();
    const auto file_size = static_cast<std::uint64_t>(raw_size);

    std::uint64_t eocd_off = 0;
    std::vector<std::uint8_t> eocd;
    if (!locate_eocd(in, file_size, eocd_off, eocd, out_error)) {
        return false;
    }

    const std::uint16_t disk_num = read_u16(eocd.data() + 4);
    const std::uint16_t cd_start_disk = read_u16(eocd.data() + 6);
    std::uint64_t entries_on_disk = read_u16(eocd.data() + 8);
    std::uint64_t total_entries = read_u16(eocd.data() + 10);
    std::uint64_t cd_size = read_u32(eocd.data() + 12);
    std::uint64_t cd_offset = read_u32(eocd.data() + 16);
    if (disk_num != 0 || cd_start_disk != 0) {
        out_error = "Multi-disk ZIP archives are not supported";
        return false;
    }

    const bool zip64_sentinel =
        entries_on_disk == kZip64Sentinel16 || total_entries == kZip64Sentinel16 ||
        cd_size == kZip64Sentinel32 || cd_offset == kZip64Sentinel32;
    if (zip64_sentinel) {
        if (eocd_off < 20) {
            out_error = "Truncated or invalid ZIP64 end of central directory";
            return false;
        }
        std::uint8_t loc[20];
        if (!read_exact(in, eocd_off - 20, loc, sizeof(loc), out_error)) {
            return false;
        }
        const std::uint32_t loc_total_disks = read_u32(loc + 16);
        if (read_u32(loc) != kZip64LocatorSignature || read_u32(loc + 4) != 0 ||
            loc_total_disks > 1) {
            out_error = loc_total_disks > 1
                ? "Multi-disk ZIP archives are not supported"
                : "Truncated or invalid ZIP64 end of central directory";
            return false;
        }
        const std::uint64_t zip64_off = read_u64(loc + 8);
        const std::uint64_t loc_off = eocd_off - 20;
        std::uint8_t z64hdr[56];
        if (zip64_off > loc_off || loc_off - zip64_off < sizeof(z64hdr)) {
            out_error = "Truncated or invalid ZIP64 end of central directory";
            return false;
        }
        if (!read_exact(in, zip64_off, z64hdr, sizeof(z64hdr), out_error)) {
            return false;
        }
        if (read_u32(z64hdr) != kZip64EocdSignature || read_u64(z64hdr + 4) < 44) {
            out_error = "Truncated or invalid ZIP64 end of central directory";
            return false;
        }
        if (read_u32(z64hdr + 16) != 0 || read_u32(z64hdr + 20) != 0) {
            out_error = "Multi-disk ZIP archives are not supported";
            return false;
        }
        entries_on_disk = read_u64(z64hdr + 24);
        total_entries = read_u64(z64hdr + 32);
        cd_size = read_u64(z64hdr + 40);
        cd_offset = read_u64(z64hdr + 48);
    }
    if (entries_on_disk != total_entries) {
        out_error = "Multi-disk ZIP archives are not supported";
        return false;
    }
    if (total_entries > limits.max_entries) {
        out_error = "ZIP entry count exceeds the Contract 1 limit";
        return false;
    }
    if (cd_offset > file_size || cd_size > file_size - cd_offset ||
        cd_offset + cd_size > eocd_off) {
        out_error = "Truncated or corrupt ZIP archive";
        return false;
    }

    std::vector<std::uint8_t> cd(static_cast<std::size_t>(cd_size));
    if (cd_size > 0 && !read_exact(in, cd_offset, cd.data(), cd.size(), out_error)) {
        return false;
    }

    std::vector<CdEntry> entries;
    entries.reserve(static_cast<std::size_t>(total_entries));
    std::uint64_t cursor = 0;
    std::uint64_t declared_total = 0;
    for (std::uint64_t n = 0; n < total_entries; ++n) {
        if (cursor + 46 > cd.size()) {
            out_error = "Truncated or corrupt ZIP archive";
            return false;
        }
        const std::uint8_t* rec = cd.data() + cursor;
        if (read_u32(rec) != kCentralSignature) {
            out_error = "Truncated or corrupt ZIP archive";
            return false;
        }
        CdEntry entry;
        entry.version_made_by = read_u16(rec + 4);
        entry.flags = read_u16(rec + 8);
        entry.method = read_u16(rec + 10);
        entry.crc32 = read_u32(rec + 16);
        entry.compressed_size = read_u32(rec + 20);
        entry.uncompressed_size = read_u32(rec + 24);
        const std::uint16_t name_len = read_u16(rec + 28);
        const std::uint16_t extra_len = read_u16(rec + 30);
        const std::uint16_t comment_len = read_u16(rec + 32);
        entry.external_attr = read_u32(rec + 38);
        entry.local_offset = read_u32(rec + 42);
        cursor += 46;
        if (cursor + name_len + extra_len + comment_len > cd.size()) {
            out_error = "Truncated or corrupt ZIP archive";
            return false;
        }
        entry.name.assign(reinterpret_cast<const char*>(cd.data() + cursor), name_len);
        if (entry.uncompressed_size == kZip64Sentinel32 ||
            entry.compressed_size == kZip64Sentinel32 ||
            entry.local_offset == kZip64Sentinel32) {
            if (!apply_zip64_extra(cd.data() + cursor + name_len, extra_len, entry, out_error)) {
                return false;
            }
        }
        cursor += static_cast<std::uint64_t>(name_len) + extra_len + comment_len;

        if ((entry.flags & 0x1u) != 0) {
            out_error = "Encrypted ZIP entries are not supported";
            return false;
        }
        if (is_special_unix(entry)) {
            out_error = "ZIP entry is a symlink or special file";
            return false;
        }
        if (!path_is_safe(entry.name, out_error)) {
            return false;
        }
        const bool dir = !entry.name.empty() && entry.name.back() == '/' &&
                         entry.uncompressed_size == 0;
        entry.directory = dir;
        if (dir) {
            entries.push_back(std::move(entry));
            continue;
        }
        if (entry.method != 0 && entry.method != 8) {
            out_error = "Unsupported ZIP compression method";
            return false;
        }
        if (entry.method == 0 && entry.compressed_size != entry.uncompressed_size) {
            out_error = "Stored ZIP entry compressed and uncompressed sizes differ";
            return false;
        }
        const auto slash = entry.name.rfind('/');
        const std::string_view base = slash == std::string::npos
            ? std::string_view(entry.name)
            : std::string_view(entry.name).substr(slash + 1);
        if (base.size() >= 4 && ascii_lower(base).ends_with(".nro")) {
            entry.nro = true;
        } else if (is_documentation_name(base)) {
            entry.documentation = true;
        } else {
            out_error = "Multi-file resource archive is not supported in Contract 1";
            return false;
        }
        if (declared_total > limits.max_total_uncompressed_bytes ||
            entry.uncompressed_size > limits.max_total_uncompressed_bytes - declared_total) {
            out_error = "ZIP uncompressed size exceeds the Contract 1 limit";
            return false;
        }
        declared_total += entry.uncompressed_size;
        if (entry.nro) {
            if (entry.uncompressed_size > limits.max_single_nro_uncompressed_bytes) {
                out_error = "NRO uncompressed size exceeds the Contract 1 limit";
                return false;
            }
            if (entry.compressed_size > kRatioFloorCompressed &&
                (limits.max_expansion_ratio == 0 ||
                 (entry.uncompressed_size > entry.compressed_size &&
                  (entry.uncompressed_size - 1) / limits.max_expansion_ratio >= entry.compressed_size))) {
                out_error = "ZIP expansion ratio exceeds the Contract 1 limit";
                return false;
            }
        }
        entries.push_back(std::move(entry));
    }
    if (cursor != cd.size()) {
        out_error = "Truncated or corrupt ZIP archive";
        return false;
    }

    std::vector<std::string> folded;
    folded.reserve(entries.size());
    for (const CdEntry& entry : entries) {
        std::string key = ascii_lower(entry.name);
        if (!key.empty() && key.back() == '/') {
            key.pop_back();
        }
        for (const std::string& prev : folded) {
            if (prev == key) {
                out_error = "ZIP contains a case-insensitive duplicate path";
                return false;
            }
        }
        folded.push_back(std::move(key));
    }

    const CdEntry* nro = nullptr;
    std::size_t nro_count = 0;
    for (const CdEntry& entry : entries) {
        if (!entry.nro) {
            continue;
        }
        ++nro_count;
        nro = &entry;
    }
    if (nro_count != 1 || nro == nullptr) {
        out_error = nro_count == 0
            ? "ZIP archive does not contain exactly one .nro member"
            : "ZIP archive contains more than one .nro member";
        return false;
    }
    if (protected_nro_member(nro->name)) {
        out_error = "ZIP .nro member targets a protected component";
        return false;
    }
    if (!expected_member_path.empty() && nro->name != expected_member_path) {
        out_error = "ZIP .nro member path does not match expected_zip_nro_member";
        return false;
    }

    std::optional<std::string> expected_hash;
    if (!expected_extracted_nro_sha256.empty()) {
        expected_hash = normalize_sha256_hex(expected_extracted_nro_sha256);
        if (!expected_hash.has_value()) {
            out_error = "expected_extracted_nro_sha256 is not valid SHA-256";
            return false;
        }
    }

    if (nro->local_offset > cd_offset || cd_offset - nro->local_offset < 30) {
        out_error = "Truncated or corrupt ZIP local file header";
        return false;
    }
    std::uint8_t local[30];
    if (!read_exact(in, nro->local_offset, local, sizeof(local), out_error)) {
        return false;
    }
    if (read_u32(local) != kLocalSignature) {
        out_error = "Truncated or corrupt ZIP local file header";
        return false;
    }
    const std::uint16_t local_flags = read_u16(local + 6);
    const std::uint16_t local_method = read_u16(local + 8);
    const std::uint32_t local_crc = read_u32(local + 14);
    const std::uint32_t local_comp = read_u32(local + 18);
    const std::uint32_t local_uncomp = read_u32(local + 22);
    const std::uint16_t local_name_len = read_u16(local + 26);
    const std::uint16_t local_extra_len = read_u16(local + 28);
    if (local_method != nro->method || (local_flags & 0x1u) != 0) {
        out_error = "ZIP local header does not match the central directory";
        return false;
    }
    if ((local_flags & 0x08u) != (nro->flags & 0x08u)) {
        out_error = "ZIP local header does not match the central directory";
        return false;
    }
    if ((local_flags & 0x08u) == 0) {
        if (local_crc != nro->crc32 ||
            (local_comp != kZip64Sentinel32 && local_comp != nro->compressed_size) ||
            (local_uncomp != kZip64Sentinel32 && local_uncomp != nro->uncompressed_size)) {
            out_error = "ZIP local header does not match the central directory";
            return false;
        }
    }
    const std::uint64_t header_span =
        30ull + static_cast<std::uint64_t>(local_name_len) + static_cast<std::uint64_t>(local_extra_len);
    if (header_span > cd_offset - nro->local_offset) {
        out_error = "Truncated or corrupt ZIP archive";
        return false;
    }
    std::string local_name(local_name_len, '\0');
    const std::uint64_t name_off = nro->local_offset + 30;
    if (local_name_len > 0 &&
        !read_exact(in, name_off, local_name.data(), local_name_len, out_error)) {
        return false;
    }
    if (local_name != nro->name) {
        out_error = "ZIP local filename does not match the central directory";
        return false;
    }
    const std::uint64_t data_off = nro->local_offset + header_span;
    if (nro->compressed_size > cd_offset - data_off) {
        out_error = "Truncated or corrupt ZIP archive";
        return false;
    }

    std::filesystem::create_directories(dest_staging_file_path.parent_path(), fs_ec);
    UniqueFile out_file(std::fopen(dest_staging_file_path.c_str(), "wb"));
    if (!out_file) {
        out_error = "Failed to create extracted NRO staging file";
        return false;
    }

    auto fail = [&](const std::string& message) -> bool {
        out_file.reset();
        unlink_quiet(dest_staging_file_path);
        out_error = message;
        return false;
    };

    Sha256 hasher;
    std::uint32_t running_crc = ::crc32(0L, Z_NULL, 0);
    std::uint64_t written = 0;
    std::vector<std::uint8_t> chunk(kIoChunk);
    if (!seek_u64(in, data_off)) {
        return fail("Truncated or corrupt ZIP archive");
    }

    auto emit = [&](const std::uint8_t* data, std::size_t n) -> bool {
        if (n == 0) {
            return true;
        }
        if (written > nro->uncompressed_size ||
            n > nro->uncompressed_size - written ||
            written + n > limits.max_single_nro_uncompressed_bytes) {
            return fail("Extracted NRO exceeded declared or Contract 1 size");
        }
        if (std::fwrite(data, 1, n, out_file.get()) != n) {
            return fail("Failed writing extracted NRO");
        }
        running_crc = static_cast<std::uint32_t>(
            ::crc32(running_crc, data, static_cast<uInt>(n)));
        hasher.update(std::span<const std::uint8_t>(data, n));
        written += n;
        return true;
    };

    std::uint64_t consumed = 0;
    auto pull = [&](std::uint8_t* dst, std::size_t want) -> bool {
        if (consumed > nro->compressed_size || want > nro->compressed_size - consumed) {
            out_error = "Truncated or corrupt ZIP archive";
            return false;
        }
        if (want == 0) {
            return true;
        }
        if (std::fread(dst, 1, want, in) != want) {
            out_error = "Truncated or corrupt ZIP archive";
            return false;
        }
        consumed += want;
        return true;
    };

    if (nro->method == 0) {
        while (consumed < nro->compressed_size) {
            const std::size_t want = static_cast<std::size_t>(
                std::min<std::uint64_t>(kIoChunk, nro->compressed_size - consumed));
            if (!pull(chunk.data(), want) || !emit(chunk.data(), want)) {
                if (out_error.empty()) {
                    out_error = "Failed extracting stored NRO";
                }
                out_file.reset();
                unlink_quiet(dest_staging_file_path);
                return false;
            }
        }
    } else {
        z_stream strm{};
        if (::inflateInit2(&strm, -MAX_WBITS) != Z_OK) {
            return fail("Failed to initialize inflate");
        }
        std::vector<std::uint8_t> output(kIoChunk);
        int zret = Z_OK;
        while (zret != Z_STREAM_END) {
            if (strm.avail_in == 0 && consumed < nro->compressed_size) {
                const std::size_t want = static_cast<std::size_t>(
                    std::min<std::uint64_t>(kIoChunk, nro->compressed_size - consumed));
                if (!pull(chunk.data(), want)) {
                    ::inflateEnd(&strm);
                    out_file.reset();
                    unlink_quiet(dest_staging_file_path);
                    return false;
                }
                strm.next_in = chunk.data();
                strm.avail_in = static_cast<uInt>(want);
            }
            strm.next_out = output.data();
            strm.avail_out = static_cast<uInt>(output.size());
            zret = ::inflate(&strm, Z_NO_FLUSH);
            const std::size_t produced = output.size() - strm.avail_out;
            if (produced > 0 && !emit(output.data(), produced)) {
                ::inflateEnd(&strm);
                return false;
            }
            if (zret == Z_STREAM_END) {
                break;
            }
            if (zret != Z_OK) {
                ::inflateEnd(&strm);
                return fail("ZIP deflate stream is corrupt or exceeds Contract 1 limits");
            }
            if (strm.avail_in == 0 && consumed >= nro->compressed_size) {
                ::inflateEnd(&strm);
                return fail("ZIP deflate stream ended before the declared size");
            }
        }
        ::inflateEnd(&strm);
        if (consumed != nro->compressed_size) {
            return fail("ZIP compressed size does not match the central directory");
        }
    }

    if (written != nro->uncompressed_size || running_crc != nro->crc32) {
        return fail("Extracted NRO size or CRC-32 does not match the central directory");
    }
    const std::string actual_hash = hasher.finalize_hex();
    if (expected_hash.has_value() && actual_hash != *expected_hash) {
        return fail("Extracted NRO SHA-256 does not match expected_extracted_nro_sha256");
    }
    if (std::fflush(out_file.get()) != 0) {
        return fail("Failed writing extracted NRO");
    }
    out_file.reset();
    if (!fsync_file(dest_staging_file_path, out_error)) {
        unlink_quiet(dest_staging_file_path);
        return false;
    }
    out_extracted_sha256 = actual_hash;
    out_extracted_size = written;
    return true;
}

} // namespace kaiupdater
