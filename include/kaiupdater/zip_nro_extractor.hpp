#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace kaiupdater {

/// Compiled Contract 1 central-directory ceiling enforced inside libzip before allocation.
inline constexpr std::uint64_t kMaxZipEntriesCeiling = 256;

/// Contract 1 streaming ZIP limits. Defaults reject zip bombs and huge archives
/// without false-rejecting small valid ZIPs. `max_entries` must be in
/// `[1, kMaxZipEntriesCeiling]`; values above the compiled ceiling are rejected.
struct ZipExtractLimits {
    std::uint64_t max_entries = kMaxZipEntriesCeiling;
    std::uint64_t max_single_nro_uncompressed_bytes = 192ULL * 1024ULL * 1024ULL;
    std::uint64_t max_total_uncompressed_bytes = 256ULL * 1024ULL * 1024ULL;
    /// Applied only when the declared compressed size is greater than 4096 bytes.
    /// The uncompressed byte ceiling always applies.
    std::uint64_t max_expansion_ratio = 64;
};

/// Streams exactly one `.nro` member from `zip_path` into `dest_staging_file_path`.
///
/// Inspects the whole central directory before writing. Rejects encryption,
/// symlinks, special files, unsafe paths, case-insensitive collisions, extra
/// payload files, zero or multiple `.nro` members, and protected component names.
/// Directory entries and root documentation (`README*`, `LICENSE*`, `COPYING*`,
/// `CHANGELOG*`) are ignored and never extracted.
///
/// `expected_member_path`, when non-empty, must equal the single `.nro` path.
/// `expected_extracted_nro_sha256`, when non-empty, is checked case-insensitively
/// against the extracted bytes. The staging file is fsync'd on success and
/// unlinked on any failure.
bool extract_single_nro_from_zip(const std::filesystem::path& zip_path,
                                 const std::filesystem::path& dest_staging_file_path,
                                 std::string_view expected_member_path,
                                 std::string_view expected_extracted_nro_sha256,
                                 const ZipExtractLimits& limits,
                                 std::string& out_extracted_sha256,
                                 std::uint64_t& out_extracted_size,
                                 std::string& out_error);

} // namespace kaiupdater
