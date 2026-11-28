#ifdef __SWITCH2__
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "kaiupdater/fs_utils.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <stdio.h>
#include <unistd.h>
#include <vector>

namespace kaiupdater {

namespace {

bool check_hook(const FsFaultHook& hook, std::string_view stage, std::string& out_error) {
    if (hook && !hook(stage)) {
        out_error = std::string("Injected filesystem fault at ") + std::string(stage);
        return false;
    }
    return true;
}

bool flush_sync_close(std::FILE* fp, const std::filesystem::path& path, std::string& out_error) {
    if (std::fflush(fp) != 0) {
        const int err = errno;
        std::fclose(fp);
        out_error = "Failed flushing file " + path.string() + ": " + std::strerror(err);
        return false;
    }
    const int fd = fileno(fp);
    if (fd >= 0 && ::fsync(fd) != 0) {
        const int err = errno;
        if (err != EINVAL && err != ENOTSUP && err != ENOSYS) {
            std::fclose(fp);
            out_error = "Failed syncing file " + path.string() + ": " + std::strerror(err);
            return false;
        }
    }
    if (std::fclose(fp) != 0) {
        const int err = errno;
        out_error = "Failed closing file " + path.string() + ": " + std::strerror(err);
        return false;
    }
    return true;
}

bool copy_file_verified(const std::filesystem::path& src,
                        const std::filesystem::path& dst,
                        std::string& out_error) {
    std::error_code ec;
    const auto src_size = std::filesystem::file_size(src, ec);
    if (ec) {
        out_error = "Cannot stat source file for copy: " + ec.message();
        return false;
    }

    std::FILE* in = std::fopen(src.string().c_str(), "rb");
    if (!in) {
        out_error = "Cannot open source file for copy: " + src.string();
        return false;
    }
    std::FILE* out = std::fopen(dst.string().c_str(), "wb");
    if (!out) {
        std::fclose(in);
        out_error = "Cannot open destination file for copy: " + dst.string();
        return false;
    }

    std::vector<char> buf(65536);
    std::uint64_t copied = 0;
    while (true) {
        const std::size_t n = std::fread(buf.data(), 1, buf.size(), in);
        if (n > 0) {
            if (std::fwrite(buf.data(), 1, n, out) != n) {
                std::fclose(in);
                std::fclose(out);
                std::filesystem::remove(dst, ec);
                out_error = "Write failure while copying file";
                return false;
            }
            copied += n;
        }
        if (n < buf.size()) {
            if (std::ferror(in)) {
                std::fclose(in);
                std::fclose(out);
                std::filesystem::remove(dst, ec);
                out_error = "Read failure while copying file";
                return false;
            }
            break;
        }
    }

    std::fclose(in);
    if (!flush_sync_close(out, dst, out_error)) {
        std::filesystem::remove(dst, ec);
        return false;
    }
    if (copied != src_size) {
        std::filesystem::remove(dst, ec);
        out_error = "Copied byte count mismatch";
        return false;
    }
    return true;
}

bool rename_or_copy(const std::filesystem::path& src,
                    const std::filesystem::path& dst,
                    std::string& out_error) {
    std::error_code ec;
    std::filesystem::rename(src, dst, ec);
    if (!ec) {
        return true;
    }
    // Cross-device fallback (or when rename isn't supported across mount points)
    std::filesystem::path part = dst;
    part += ".copytmp";
    std::filesystem::remove(part, ec);
    if (!copy_file_verified(src, part, out_error)) {
        return false;
    }
    ec.clear();
    std::filesystem::rename(part, dst, ec);
    if (ec) {
        std::filesystem::remove(part, ec);
        out_error = "Failed renaming copied temp file: " + ec.message();
        return false;
    }
    std::filesystem::remove(src, ec);
    return true;
}

} // namespace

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
                       std::string& out_error,
                       const FsFaultHook& fault_hook) {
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
    std::filesystem::remove(tmp, ec);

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
    if (!flush_sync_close(fp, tmp, out_error)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }

    if (!check_hook(fault_hook, "write_before_swap", out_error)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }

    // Attempt direct rename first (atomic overwrite on POSIX; succeeds on FAT when dst absent),
    // unless a fault hook is active so tests can deterministically exercise .prev preservation.
    std::error_code exists_ec;
    if (!fault_hook || !std::filesystem::exists(path, exists_ec)) {
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
        if (!ec) {
            out_error.clear();
            return true;
        }
    }

    // Destination may already exist on FAT/exFAT where rename refuses overwrite.
    // Preserve destination into <path>.prev before replacing, and restore if swap fails.
    if (!std::filesystem::exists(path, exists_ec)) {
        std::filesystem::remove(tmp, ec);
        out_error = "Failed moving file into place: " + ec.message();
        return false;
    }

    std::filesystem::path prev = path;
    prev += ".prev";
    std::filesystem::remove(prev, ec);

    ec.clear();
    std::filesystem::rename(path, prev, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        out_error = "Failed preserving existing file before replacement: " + ec.message();
        return false;
    }

    if (!check_hook(fault_hook, "write_after_prev_backup", out_error)) {
        std::error_code rb_ec;
        std::filesystem::rename(prev, path, rb_ec);
        std::filesystem::remove(tmp, ec);
        return false;
    }

    ec.clear();
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code rb_ec;
        std::filesystem::rename(prev, path, rb_ec);
        std::filesystem::remove(tmp, ec);
        if (rb_ec) {
            out_error = "Failed replacing file (" + ec.message() +
                        ") and failed restoring previous file (" + rb_ec.message() + ")";
        } else {
            out_error = "Failed replacing file (previous file restored): " + ec.message();
        }
        return false;
    }

    std::filesystem::remove(prev, ec);
    out_error.clear();
    return true;
}

bool move_file_safe(const std::filesystem::path& src,
                    const std::filesystem::path& dst,
                    std::string& out_error,
                    bool allow_overwrite,
                    const FsFaultHook& fault_hook) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(src, ec)) {
        out_error = "Source file missing for move: " + src.string();
        return false;
    }

    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), ec);
        if (ec) {
            out_error = "Failed creating destination directory: " + ec.message();
            return false;
        }
    }

    const bool dst_exists = std::filesystem::exists(dst, ec);
    if (ec) {
        out_error = "Failed probing destination path: " + ec.message();
        return false;
    }
    if (dst_exists && !allow_overwrite) {
        out_error = "Destination already exists: " + dst.string();
        return false;
    }

    if (!check_hook(fault_hook, "move_before_swap", out_error)) {
        return false;
    }

    if (!dst_exists) {
        if (!rename_or_copy(src, dst, out_error)) {
            return false;
        }
        out_error.clear();
        return true;
    }

    // Overwrite path: attempt POSIX atomic rename first unless fault hook forces backup path.
    if (!fault_hook) {
        ec.clear();
        std::filesystem::rename(src, dst, ec);
        if (!ec) {
            out_error.clear();
            return true;
        }
    }

    std::filesystem::path prev = dst;
    prev += ".prev";
    std::filesystem::remove(prev, ec);
    ec.clear();
    std::filesystem::rename(dst, prev, ec);
    if (ec) {
        out_error = "Failed preserving destination before overwrite: " + ec.message();
        return false;
    }

    if (!check_hook(fault_hook, "move_after_prev_backup", out_error) ||
        !rename_or_copy(src, dst, out_error)) {
        std::string rb_err;
        if (!rename_or_copy(prev, dst, rb_err)) {
            out_error += " (additionally failed restoring .prev: " + rb_err + ")";
        } else {
            out_error += " (destination restored from .prev)";
        }
        return false;
    }

    std::filesystem::remove(prev, ec);
    out_error.clear();
    return true;
}

bool available_storage_bytes(const std::filesystem::path& path,
                             std::uint64_t& out_bytes,
                             std::string& out_error) {
    std::error_code ec;
    std::filesystem::path probe = path;
    while (!probe.empty() && !std::filesystem::exists(probe, ec)) {
        const auto parent = probe.parent_path();
        if (parent == probe) break;
        probe = parent;
    }
    if (probe.empty()) {
        probe = "/";
    }
    const std::filesystem::space_info info = std::filesystem::space(probe, ec);
    if (ec) {
        out_error = "Unable to query available storage space: " + ec.message();
        return false;
    }
    out_bytes = static_cast<std::uint64_t>(info.available);
    out_error.clear();
    return true;
}

} // namespace kaiupdater
