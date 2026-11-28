#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace kaiupdater {

/// Fault-injection hook for testing persistence/swap failure boundaries cleanly.
/// Returning false simulates an I/O or rename failure at `stage`.
using FsFaultHook = std::function<bool(std::string_view stage)>;

bool read_file_bounded(const std::filesystem::path& path,
                       std::size_t max_bytes,
                       std::string& out_text,
                       std::string& out_error);

/// Non-destructive file replacement: writes & flushes temp file, attempts rename,
/// and if destination exists on filesystems disallowing overwrite-rename, preserves
/// `<path>.prev` before swapping and restores `<path>.prev` if swap fails.
bool write_file_atomic(const std::filesystem::path& path,
                       std::string_view content,
                       std::string& out_error,
                       const FsFaultHook& fault_hook = nullptr);

/// Non-destructive move with optional overwrite preservation (`<dst>.prev`),
/// flush/sync verification for cross-device copy fallback, and rollback if promotion fails.
bool move_file_safe(const std::filesystem::path& src,
                    const std::filesystem::path& dst,
                    std::string& out_error,
                    bool allow_overwrite = true,
                    const FsFaultHook& fault_hook = nullptr);

/// Queries available free space in bytes at `path` (via statvfs / fsdev_statvfs).
bool available_storage_bytes(const std::filesystem::path& path,
                             std::uint64_t& out_bytes,
                             std::string& out_error);

} // namespace kaiupdater
