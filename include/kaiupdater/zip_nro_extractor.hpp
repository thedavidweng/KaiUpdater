#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>
#include <string>
#include <string_view>

namespace kaiupdater {

/// Streaming ZIP entry, size and expansion limits.
struct ZipExtractLimits {
    std::uint64_t max_entries = 256;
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

struct ManagedZipFile {
    std::string member_path;
    std::string target_rel;
    std::uint64_t size = 0;
    std::string sha256;
};

/// Stages exactly the reviewed files, returning one numbered staging path per
/// mapping in order. Only exact exclusions or excluded subtrees ending in '/'
/// are ignored. The main NRO anchors every destination to one app directory.
/// The caller must verify the downloaded archive and supply a new staging
/// directory under the transaction's private temporary area.
bool stage_managed_zip(const std::filesystem::path& zip_path,
                       const std::filesystem::path& staging_dir,
                       std::string_view main_target_rel,
                       std::string_view self_nro_rel,
                       std::span<const ManagedZipFile> files,
                       std::span<const std::string> excluded_members,
                       const ZipExtractLimits& limits,
                       std::vector<std::filesystem::path>& out_staged,
                       std::string& out_error,
                       const std::atomic<bool>* cancel_flag = nullptr);

} // namespace kaiupdater
