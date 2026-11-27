#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace kaiupdater {

bool read_file_bounded(const std::filesystem::path& path,
                       std::size_t max_bytes,
                       std::string& out_text,
                       std::string& out_error);

bool write_file_atomic(const std::filesystem::path& path,
                       std::string_view content,
                       std::string& out_error);

bool move_file_safe(const std::filesystem::path& src,
                    const std::filesystem::path& dst,
                    std::string& out_error);

} // namespace kaiupdater
