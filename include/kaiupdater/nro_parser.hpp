#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace kaiupdater {

enum class NroPlatformTarget {
    Unknown,
    Switch1,
    Switch2,
};

struct NroMetadata {
    bool valid_nro = false;
    bool valid_aset = false;
    bool valid_nacp = false;
    NroPlatformTarget platform = NroPlatformTarget::Unknown;
    std::uint32_t abi_revision = 0;
    std::uint32_t nro_size = 0;
    std::uint64_t file_size = 0;
    std::uint64_t icon_offset = 0;
    std::uint64_t icon_size = 0;
    std::string title;
    std::string author;
    std::string display_version;
    std::string error;
};

NroMetadata parse_nro_memory(std::span<const std::uint8_t> bytes);
NroMetadata parse_nro_file(const std::filesystem::path& path);

/// Reads the embedded JPEG icon bytes from an NRO file (up to max_bytes).
bool read_nro_icon_bytes(const std::filesystem::path& path,
                         const NroMetadata& meta,
                         std::vector<std::uint8_t>& out_jpeg,
                         std::size_t max_bytes = 512u * 1024u);

} // namespace kaiupdater
