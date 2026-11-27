#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace kaiupdater {

/// Incremental SHA-256 hasher (FIPS 180-4) with zero external dependencies.
class Sha256 {
public:
    Sha256();

    void update(std::span<const std::uint8_t> data);
    void update(std::string_view text);
    std::array<std::uint8_t, 32> finalize();
    std::string finalize_hex();

private:
    void transform(const std::uint8_t block[64]);

    std::uint32_t state_[8]{};
    std::uint64_t bit_len_ = 0;
    std::uint8_t buffer_[64]{};
    std::size_t buffer_len_ = 0;
};

std::string sha256_hex(std::span<const std::uint8_t> data);
std::string sha256_hex(std::string_view text);

bool sha256_file(const std::filesystem::path& path,
                 std::string& out_hex,
                 std::string& out_error);

/// Normalizes a 64-character hex string to lowercase, returning nullopt if invalid.
std::optional<std::string> normalize_sha256_hex(std::string_view hex);

/// Parses a GitHub API asset digest ("sha256:<64 hex>") into lowercase hex.
std::optional<std::string> parse_github_sha256_digest(std::string_view digest);

/// Extracts the expected SHA-256 hex for `asset_name` from a SHA256SUMS manifest.
/// Returns nullopt if missing, malformed, or conflicting duplicate entries exist.
std::optional<std::string> parse_checksum_manifest(std::string_view content,
                                                   std::string_view asset_name);

} // namespace kaiupdater
