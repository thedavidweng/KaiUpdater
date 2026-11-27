#include "kaiupdater/fs_utils.hpp"

#include <cstdio>

namespace kaiupdater {

bool read_file_bounded(const std::filesystem::path& path,
                       std::size_t max_bytes,
                       std::string& out_text,
                       std::string& out_error) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        out_error = "Cannot stat file: " + path.string();
        return false;
    }
    if (sz > max_bytes) {
        out_error = "File exceeds maximum allowed size: " + path.string();
        return false;
    }
    std::FILE* fp = std::fopen(path.string().c_str(), "rb");
    if (!fp) {
        out_error = "Cannot open file: " + path.string();
        return false;
    }
    out_text.resize(static_cast<std::size_t>(sz));
    if (sz > 0 && std::fread(out_text.data(), 1, out_text.size(), fp) != out_text.size()) {
        std::fclose(fp);
        out_error = "Failed reading file: " + path.string();
        return false;
    }
    std::fclose(fp);
    out_error.clear();
    return true;
}

bool write_file_atomic(const std::filesystem::path& path,
                       std::string_view content,
                       std::string& out_error) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            out_error = "Failed creating directory: " + path.parent_path().string();
            return false;
        }
    }

    std::filesystem::path tmp = path;
    tmp += ".tmp";

    std::FILE* fp = std::fopen(tmp.string().c_str(), "wb");
    if (!fp) {
        out_error = "Unable to open temp file for write: " + tmp.string();
        return false;
    }
    if (!content.empty() && std::fwrite(content.data(), 1, content.size(), fp) != content.size()) {
        std::fclose(fp);
        std::filesystem::remove(tmp, ec);
        out_error = "Failed writing temp file: " + tmp.string();
        return false;
    }
    std::fflush(fp);
    std::fclose(fp);

    ec.clear();
    std::filesystem::remove(path, ec);
    ec.clear();
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        out_error = "Failed moving file into place: " + ec.message();
        return false;
    }
    out_error.clear();
    return true;
}

bool move_file_safe(const std::filesystem::path& src,
                    const std::filesystem::path& dst,
                    std::string& out_error) {
    std::error_code ec;
    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), ec);
        if (ec) {
            out_error = "Failed creating destination directory: " + ec.message();
            return false;
        }
    }
    ec.clear();
    std::filesystem::remove(dst, ec);
    ec.clear();
    std::filesystem::rename(src, dst, ec);
    if (!ec) {
        out_error.clear();
        return true;
    }

    ec.clear();
    std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        out_error = "Failed moving file into place: " + ec.message();
        return false;
    }
    std::filesystem::remove(src, ec);
    out_error.clear();
    return true;
}

} // namespace kaiupdater
