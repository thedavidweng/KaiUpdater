#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kaiupdater {

inline constexpr std::uint32_t kNroParserVersion = 2;

enum class NroParseErrorCode {
    None,
    StatFailed,
    OpenFailed,
    ReadFailed,
    TooSmall,
    MissingNroMagic,
    InvalidNroSize,
    InvalidSegmentBounds,
    InvalidMod0Offset,
    InvalidMod0Header,
    InvalidAsetHeader,
    InvalidAsetRanges,
    InvalidNacpRead,
};

const char* nro_parse_error_code_string(NroParseErrorCode code);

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
    NroParseErrorCode error_code = NroParseErrorCode::None;
    std::uint32_t oun0_version = 0;
    int nacp_lang_slot = -1;
    std::string normalized_title;
    std::string normalized_author;
};

std::string normalize_nacp_identity(std::string_view raw);
NroMetadata parse_nro_memory(std::span<const std::uint8_t> bytes);
NroMetadata parse_nro_file(const std::filesystem::path& path);

/// Reads the embedded JPEG icon bytes from an NRO file (up to max_bytes).
bool read_nro_icon_bytes(const std::filesystem::path& path,
                         const NroMetadata& meta,
                         std::vector<std::uint8_t>& out_jpeg,
                         std::size_t max_bytes = 512u * 1024u);

} // namespace kaiupdater
