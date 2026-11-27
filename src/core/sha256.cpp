#include "kaiupdater/sha256.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <vector>

namespace kaiupdater {

namespace {

constexpr std::uint32_t kRoundConstants[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

constexpr std::uint32_t rotr(std::uint32_t x, unsigned n) {
    return (x >> n) | (x << (32u - n));
}

std::string_view trim_ws(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string_view basename_only(std::string_view p) {
    const std::size_t pos = p.find_last_of("/\\");
    return pos == std::string_view::npos ? p : p.substr(pos + 1);
}

bool ascii_iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

} // namespace

Sha256::Sha256() {
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
}

void Sha256::transform(const std::uint8_t block[64]) {
    std::uint32_t w[64]{};
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
               (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (int i = 0; i < 64; ++i) {
        const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + S1 + ch + kRoundConstants[i] + w[i];
        const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::update(std::span<const std::uint8_t> data) {
    for (std::size_t i = 0; i < data.size(); ++i) {
        buffer_[buffer_len_++] = data[i];
        if (buffer_len_ == 64) {
            transform(buffer_);
            bit_len_ += 512;
            buffer_len_ = 0;
        }
    }
}

void Sha256::update(std::string_view text) {
    update(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

std::array<std::uint8_t, 32> Sha256::finalize() {
    bit_len_ += static_cast<std::uint64_t>(buffer_len_) * 8u;

    buffer_[buffer_len_++] = 0x80u;
    if (buffer_len_ > 56) {
        while (buffer_len_ < 64) {
            buffer_[buffer_len_++] = 0x00u;
        }
        transform(buffer_);
        buffer_len_ = 0;
    }
    while (buffer_len_ < 56) {
        buffer_[buffer_len_++] = 0x00u;
    }

    for (int i = 0; i < 8; ++i) {
        buffer_[56 + i] = static_cast<std::uint8_t>((bit_len_ >> (56 - i * 8)) & 0xFFu);
    }
    transform(buffer_);

    std::array<std::uint8_t, 32> digest{};
    for (int i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<std::uint8_t>((state_[i] >> 24) & 0xFFu);
        digest[i * 4 + 1] = static_cast<std::uint8_t>((state_[i] >> 16) & 0xFFu);
        digest[i * 4 + 2] = static_cast<std::uint8_t>((state_[i] >> 8) & 0xFFu);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i] & 0xFFu);
    }
    return digest;
}

std::string Sha256::finalize_hex() {
    static constexpr char kHex[] = "0123456789abcdef";
    const auto digest = finalize();
    std::string out;
    out.reserve(64);
    for (const std::uint8_t b : digest) {
        out.push_back(kHex[(b >> 4) & 0x0Fu]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

std::string sha256_hex(std::span<const std::uint8_t> data) {
    Sha256 h;
    h.update(data);
    return h.finalize_hex();
}

std::string sha256_hex(std::string_view text) {
    Sha256 h;
    h.update(text);
    return h.finalize_hex();
}

bool sha256_file(const std::filesystem::path& path,
                 std::string& out_hex,
                 std::string& out_error) {
    std::FILE* fp = std::fopen(path.string().c_str(), "rb");
    if (!fp) {
        out_error = "Failed to open file for SHA-256: " + path.string();
        return false;
    }

    Sha256 hasher;
    std::array<std::uint8_t, 65536> buf{};
    while (true) {
        const std::size_t n = std::fread(buf.data(), 1, buf.size(), fp);
        if (n > 0) {
            hasher.update(std::span<const std::uint8_t>(buf.data(), n));
        }
        if (n < buf.size()) {
            if (std::ferror(fp)) {
                std::fclose(fp);
                out_error = "Read error while hashing file: " + path.string();
                return false;
            }
            break;
        }
    }
    std::fclose(fp);
    out_hex = hasher.finalize_hex();
    out_error.clear();
    return true;
}

std::optional<std::string> normalize_sha256_hex(std::string_view hex) {
    hex = trim_ws(hex);
    if (hex.size() != 64) {
        return std::nullopt;
    }
    std::string normalized;
    normalized.reserve(64);
    for (const char ch : hex) {
        if (ch >= '0' && ch <= '9') {
            normalized.push_back(ch);
        } else if (ch >= 'a' && ch <= 'f') {
            normalized.push_back(ch);
        } else if (ch >= 'A' && ch <= 'F') {
            normalized.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else {
            return std::nullopt;
        }
    }
    return normalized;
}

std::optional<std::string> parse_github_sha256_digest(std::string_view digest) {
    digest = trim_ws(digest);
    constexpr std::string_view kPrefix = "sha256:";
    if (digest.size() <= kPrefix.size() || !ascii_iequals(digest.substr(0, kPrefix.size()), kPrefix)) {
        return std::nullopt;
    }
    return normalize_sha256_hex(digest.substr(kPrefix.size()));
}

std::optional<std::string> parse_checksum_manifest(std::string_view content,
                                                   std::string_view asset_name) {
    if (asset_name.empty()) {
        return std::nullopt;
    }

    std::optional<std::string> found;
    std::size_t pos = 0;
    while (pos < content.size()) {
        const std::size_t nl = content.find('\n', pos);
        const std::string_view raw_line =
            (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? content.size() : nl + 1;

        const std::string_view line = trim_ws(raw_line);
        if (line.empty() || line.front() == '#') {
            continue;
        }

        // Format 1: "<64hex>  <filename>" or "<64hex> *<filename>"
        if (line.size() > 65 && (line[64] == ' ' || line[64] == '\t')) {
            const auto hex = normalize_sha256_hex(line.substr(0, 64));
            if (!hex.has_value()) {
                continue;
            }
            std::string_view name = trim_ws(line.substr(64));
            if (!name.empty() && name.front() == '*') {
                name.remove_prefix(1);
            }
            if (name == asset_name || basename_only(name) == asset_name) {
                if (found.has_value() && *found != *hex) {
                    return std::nullopt; // Conflicting digests for the same filename.
                }
                found = *hex;
            }
        }
    }
    return found;
}

} // namespace kaiupdater
