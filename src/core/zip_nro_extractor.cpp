#include "kaiupdater/zip_nro_extractor.hpp"

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <unordered_set>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zip.h>

#include "kaiupdater/nro_parser.hpp"
#include "kaiupdater/repo_config.hpp"
#include "kaiupdater/sha256.hpp"

namespace kaiupdater {

namespace {

std::string ascii_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const unsigned char ch : s) {
        out.push_back(ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : static_cast<char>(ch));
    }
    return out;
}

bool is_documentation_name(std::string_view base) {
    const std::string lower = ascii_lower(base);
    std::string_view stem(lower);
    if (stem.ends_with(".md")) {
        stem.remove_suffix(3);
    } else if (stem.ends_with(".txt")) {
        stem.remove_suffix(4);
    }
    return stem == "readme" || stem == "license" || stem == "licence" ||
           stem == "copying" || stem == "changelog" || stem == "notice";
}

bool path_is_safe(std::string_view name, std::string& err) {
    if (name.empty()) {
        err = "ZIP entry has an empty name";
        return false;
    }
    if (name.find('\\') != std::string_view::npos) {
        err = "ZIP entry path contains a backslash";
        return false;
    }
    if (name.find(':') != std::string_view::npos) {
        err = "ZIP entry path contains a drive letter or colon";
        return false;
    }
    if (name.front() == '/') {
        err = "ZIP entry path is absolute";
        return false;
    }
    std::size_t pos = 0;
    while (pos < name.size()) {
        const std::size_t slash = name.find('/', pos);
        const std::string_view seg = slash == std::string_view::npos
            ? name.substr(pos)
            : name.substr(pos, slash - pos);
        if (seg.empty()) {
            err = "ZIP entry path is absolute or has an empty segment";
            return false;
        }
        if (seg == "." || seg == "..") {
            err = "ZIP entry path contains '.' or '..'";
            return false;
        }
        for (const unsigned char ch : seg) {
            if (ch < 0x20 || ch == 0x7F || ch == 0) {
                err = "ZIP entry path contains a control character";
                return false;
            }
        }
        if (slash == std::string_view::npos) {
            break;
        }
        pos = slash + 1;
        if (pos == name.size()) {
            break;
        }
    }
    return true;
}

bool protected_nro_member(std::string_view name) {
    const std::string lower = ascii_lower(name);
    if (lower.find("/kaihen/") != std::string::npos ||
        lower.find("/atmosphere/") != std::string::npos ||
        lower.find("/bootloader/") != std::string::npos ||
        lower.rfind("kaihen/", 0) == 0 ||
        lower.rfind("atmosphere/", 0) == 0 ||
        lower.rfind("bootloader/", 0) == 0) {
        return true;
    }
    const auto slash = lower.rfind('/');
    const std::string base = slash == std::string::npos ? lower : lower.substr(slash + 1);
    if (base == "hbmenu.nro" || base == "kaiupdater.nro") {
        return true;
    }
    if (base.size() >= 7 && base.compare(base.size() - 7, 7, "-plugin") == 0) {
        return true;
    }
    return false;
}

struct FileCloser {
    void operator()(std::FILE* file) const noexcept { std::fclose(file); }
};

bool allowed_type(zip_t* archive, zip_uint64_t index, bool directory) {
    zip_uint8_t host;
    zip_uint32_t attributes;
    if (zip_file_get_external_attributes(archive, index, 0, &host, &attributes) != 0) {
        return false;
    }
    if (host == ZIP_OPSYS_UNIX || host == ZIP_OPSYS_OS_X) {
        const auto type = (attributes >> 16) & S_IFMT;
        return type == 0 || type == (directory ? S_IFDIR : S_IFREG);
    }
    // The DOS volume-label bit denotes a special entry, independently of the host OS.
    return (attributes & 0x08) == 0;
}

using ZipArchive = std::unique_ptr<zip_t, decltype(&zip_discard)>;

ZipArchive open_zip(const std::filesystem::path& zip_path, std::string& out_error) {
    int zip_error = 0;
    ZipArchive archive(
        zip_open(zip_path.c_str(), ZIP_RDONLY | ZIP_CHECKCONS, &zip_error), zip_discard);
    if (!archive) {
        zip_error_t error;
        zip_error_init_with_code(&error, zip_error);
        out_error = std::string("Invalid ZIP archive: ") + zip_error_strerror(&error);
        zip_error_fini(&error);
    }
    return archive;
}

bool inspect_zip(zip_t* archive, const ZipExtractLimits& limits,
                 std::vector<zip_stat_t>& entries, std::string& out_error) {
    const auto reject = [&](std::string error) {
        out_error = std::move(error);
        return false;
    };
    const auto count = zip_get_num_entries(archive, 0);
    if (count < 0 || static_cast<std::uint64_t>(count) > limits.max_entries) {
        return reject("ZIP entry count limit exceeded");
    }

    std::unordered_set<std::string> paths;
    std::uint64_t total_size = 0;
    entries.reserve(static_cast<std::size_t>(count));
    for (zip_uint64_t index = 0; index < static_cast<zip_uint64_t>(count); ++index) {
        zip_stat_t entry;
        constexpr auto fields = ZIP_STAT_NAME | ZIP_STAT_INDEX | ZIP_STAT_SIZE | ZIP_STAT_COMP_SIZE |
                                ZIP_STAT_COMP_METHOD | ZIP_STAT_ENCRYPTION_METHOD;
        if (zip_stat_index(archive, index, ZIP_FL_ENC_RAW, &entry) != 0 ||
            (entry.valid & fields) != fields || !entry.name) {
            return reject("Invalid ZIP entry metadata");
        }
        if (entry.encryption_method != ZIP_EM_NONE) {
            return reject("Encrypted ZIP entries are not supported");
        }
        if (entry.comp_method != ZIP_CM_STORE && entry.comp_method != ZIP_CM_DEFLATE) {
            return reject("Unsupported ZIP compression method");
        }
        if (entry.comp_method == ZIP_CM_STORE && entry.comp_size != entry.size) {
            return reject("Stored ZIP entry compressed and uncompressed sizes differ");
        }
        const std::string_view name = entry.name;
        // libzip guesses UTF-8 and converts legacy CP437. Both contracts require UTF-8 as stored.
        const char* decoded = zip_get_name(archive, index, ZIP_FL_ENC_GUESS);
        if (!decoded || name != decoded) {
            return reject("ZIP entry path is not UTF-8");
        }
        if (!path_is_safe(name, out_error)) {
            return false;
        }
        const bool directory = name.ends_with('/');
        if (!allowed_type(archive, index, directory) || (directory && entry.size != 0)) {
            return reject("ZIP entry is a symlink or unsupported file type");
        }

        const auto path = directory ? name.substr(0, name.size() - 1) : name;
        if (!paths.insert(ascii_lower(path)).second) {
            return reject("ZIP contains a case-insensitive duplicate path");
        }
        if (entry.size > limits.max_total_uncompressed_bytes - total_size) {
            return reject("ZIP uncompressed size limit exceeded");
        }
        total_size += entry.size;
        entries.push_back(entry);
    }
    return true;
}

bool exceeds_expansion_ratio(const zip_stat_t& entry, const ZipExtractLimits& limits) {
    return entry.comp_size > 4096 &&
           (limits.max_expansion_ratio == 0 ||
            (entry.size > 0 && (entry.size - 1) / limits.max_expansion_ratio >= entry.comp_size));
}

bool stream_entry(zip_t* archive, const zip_stat_t& entry,
                  const std::filesystem::path& dest_staging_file_path,
                  std::string_view expected_hash, std::string_view checksum_label,
                  std::string& out_extracted_sha256,
                  std::string& out_error, const std::atomic<bool>* cancel_flag = nullptr) {
    std::error_code fs_error;
    const auto reject = [&](std::string error) {
        out_error = std::move(error);
        return false;
    };
    std::unique_ptr<zip_file_t, decltype(&zip_fclose)> member(
        zip_fopen_index(archive, entry.index, 0), zip_fclose);
    if (!member) {
        return reject(std::string("Failed to open ZIP member: ") + zip_strerror(archive));
    }
    std::unique_ptr<std::FILE, FileCloser> output(std::fopen(dest_staging_file_path.c_str(), "wb"));
    if (!output) {
        return reject("Failed to create extracted entry staging file");
    }

    const auto fail = [&](std::string error) {
        output.reset();
        std::filesystem::remove(dest_staging_file_path, fs_error);
        return reject(std::move(error));
    };

    Sha256 hasher;
    std::uint64_t written = 0;
    std::vector<std::uint8_t> buffer(64 * 1024);
    for (;;) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) return fail("ZIP staging cancelled");
        const auto bytes = zip_fread(member.get(), buffer.data(), buffer.size());
        if (bytes < 0) {
            return fail(std::string("Invalid ZIP member data (size or CRC-32): ") +
                        zip_file_strerror(member.get()));
        }
        if (bytes == 0) {
            break;
        }
        const auto size = static_cast<std::size_t>(bytes);
        if (size > entry.size - written) {
            return fail("Extracted entry size or CRC-32 does not match the central directory");
        }
        if (std::fwrite(buffer.data(), 1, size, output.get()) != size) {
            return fail("Failed writing extracted entry");
        }
        hasher.update(std::span(buffer.data(), size));
        written += size;
    }
    if (zip_fclose(member.release()) != 0 || written != entry.size) {
        return fail("Extracted entry size or CRC-32 does not match the central directory");
    }

    const auto actual_hash = hasher.finalize_hex();
    if (!expected_hash.empty() && actual_hash != expected_hash) {
        return fail("Extracted entry SHA-256 does not match " + std::string(checksum_label));
    }
    if (std::fclose(output.release()) != 0) {
        return fail("Failed to close extracted entry staging file");
    }
    const int fd = ::open(dest_staging_file_path.c_str(), O_RDONLY);
    if (fd < 0) {
        return fail("Failed to sync extracted entry staging file");
    }
    const int sync_result = ::fsync(fd);
    ::close(fd);
    if (sync_result != 0) {
        return fail("Failed to sync extracted entry staging file");
    }
    out_extracted_sha256 = actual_hash;
    return true;
}
} // namespace

bool extract_single_nro_from_zip(const std::filesystem::path& zip_path,
                                 const std::filesystem::path& dest_staging_file_path,
                                 std::string_view expected_member_path,
                                 std::string_view expected_extracted_nro_sha256,
                                 const ZipExtractLimits& limits,
                                 std::string& out_extracted_sha256,
                                 std::uint64_t& out_extracted_size,
                                 std::string& out_error) {
    out_extracted_sha256.clear();
    out_extracted_size = 0;
    std::error_code fs_error;
    std::filesystem::remove(dest_staging_file_path, fs_error);
    const auto reject = [&](std::string error) {
        out_error = std::move(error);
        return false;
    };

    const auto expected_hash = normalize_sha256_hex(expected_extracted_nro_sha256);
    if (!expected_extracted_nro_sha256.empty() && !expected_hash) {
        return reject("expected_extracted_nro_sha256 is not valid SHA-256");
    }

    const auto archive = open_zip(zip_path, out_error);
    std::vector<zip_stat_t> entries;
    if (!archive || !inspect_zip(archive.get(), limits, entries, out_error)) return false;

    zip_stat_t nro{};
    bool found_nro = false;
    for (const auto& entry : entries) {
        const std::string_view name = entry.name;
        if (name.ends_with('/')) continue;
        if (!ascii_lower(name).ends_with(".nro")) {
            const auto base = name.substr(name.rfind('/') + 1);
            if (!is_documentation_name(base)) {
                return reject("Multi-file resource archive is not supported in Contract 1");
            }
            continue;
        }
        if (found_nro) {
            return reject("ZIP archive contains more than one .nro member");
        }
        if (entry.size > limits.max_single_nro_uncompressed_bytes) {
            return reject("NRO uncompressed size exceeds the Contract 1 limit");
        }
        if (exceeds_expansion_ratio(entry, limits)) {
            return reject("ZIP expansion ratio exceeds the Contract 1 limit");
        }
        nro = entry;
        found_nro = true;
    }

    if (!found_nro) {
        return reject("ZIP archive does not contain exactly one .nro member");
    }
    if (protected_nro_member(nro.name)) {
        return reject("ZIP .nro member targets a protected component");
    }
    if (!expected_member_path.empty() && expected_member_path != nro.name) {
        return reject("ZIP .nro member path does not match expected_zip_nro_member");
    }

    std::filesystem::create_directories(dest_staging_file_path.parent_path(), fs_error);
    if (!stream_entry(archive.get(), nro, dest_staging_file_path, expected_hash.value_or(""),
                      "expected_extracted_nro_sha256", out_extracted_sha256, out_error)) {
        return false;
    }
    out_extracted_size = nro.size;
    return true;
}

namespace {

bool component_path_is_allowed(std::string_view path) {
    if (path.ends_with('/')) path.remove_suffix(1);
    if (protected_nro_member(path)) return false;
    while (!path.empty()) {
        const auto slash = path.find('/');
        const auto component = path.substr(0, slash);
        const auto lower = ascii_lower(component);
        if (lower == "kaihen" || lower == "atmosphere" || lower == "bootloader" ||
            lower == "hbmenu.nro" || lower == "kaiupdater.nro" || lower.ends_with("-plugin") ||
            !is_eligible_component(component)) return false;
        if (slash == std::string_view::npos) break;
        path.remove_prefix(slash + 1);
    }
    return true;
}

bool writable_resource_path(std::string_view path) {
    // Use portable ASCII names for destinations to avoid FAT case aliases and
    // trailing-space/dot normalization. Archive member names may use UTF-8.
    while (!path.empty()) {
        const auto slash = path.find('/');
        const auto part = path.substr(0, slash);
        const auto lower = ascii_lower(part);
        if (part.empty() || part.front() == '.' || part.back() == '.' ||
            part.front() == ' ' || part.back() == ' ' ||
            lower == "save" || lower == "saves" || lower == "config" ||
            lower.ends_with(".ini") || lower.ends_with(".cfg") || lower.ends_with(".sav") ||
            !std::ranges::all_of(part, [](unsigned char ch) {
                return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                       (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == ' ';
            })) return false;
        if (slash == std::string_view::npos) break;
        path.remove_prefix(slash + 1);
    }
    return true;
}

bool has_file_ancestor(std::string_view path, const std::unordered_set<std::string>& files) {
    for (auto slash = path.find('/'); slash != std::string_view::npos; slash = path.find('/', slash + 1)) {
        if (files.contains(std::string(path.substr(0, slash)))) return true;
    }
    return false;
}

} // namespace

bool stage_managed_zip(const std::filesystem::path& zip_path,
                       const std::filesystem::path& staging_dir,
                       std::string_view main_target_rel,
                       std::string_view self_nro_rel,
                       std::span<const ManagedZipFile> files,
                       std::span<const std::string> excluded_members,
                       const ZipExtractLimits& limits,
                       std::vector<std::filesystem::path>& out_staged,
                       std::string& out_error,
                       const std::atomic<bool>* cancel_flag) {
    out_staged.clear();
    out_error.clear();
    const auto reject = [&](std::string error) {
        out_error = std::move(error);
        return false;
    };
    constexpr std::string_view switch_root = "switch/";
    const auto last_slash = main_target_rel.rfind('/');
    if (!main_target_rel.starts_with(switch_root) || !main_target_rel.ends_with(".nro") ||
        last_slash <= switch_root.size() || main_target_rel.find('/', switch_root.size()) != last_slash ||
        !is_authorized_v1_nro_target(main_target_rel, self_nro_rel)) {
        return reject("Managed ZIP requires a main NRO inside a dedicated switch app directory");
    }
    if (files.empty() || files.size() > limits.max_entries || excluded_members.size() > limits.max_entries) {
        return reject("Invalid number of Managed ZIP mappings or exclusions");
    }
    const auto target_root = main_target_rel.substr(0, last_slash + 1);
    std::map<std::string_view, std::size_t> mappings;
    std::unordered_set<std::string> targets;
    bool has_main_target = false;
    for (std::size_t index = 0; index < files.size(); ++index) {
        const auto& file = files[index];
        if (!path_is_safe(file.member_path, out_error) || file.member_path.ends_with('/') ||
            !component_path_is_allowed(file.member_path) ||
            !file.target_rel.starts_with(target_root) || file.target_rel.ends_with('/') ||
            !writable_resource_path(file.target_rel) || !component_path_is_allowed(file.target_rel) ||
            is_protected_path(file.target_rel, self_nro_rel) || !normalize_sha256_hex(file.sha256) ||
            !mappings.try_emplace(file.member_path, index).second ||
            !targets.insert(ascii_lower(file.target_rel)).second) {
            return reject("Invalid or duplicate Managed ZIP file mapping: " + file.target_rel);
        }
        has_main_target |= file.target_rel == main_target_rel;
    }
    if (!has_main_target) return reject("Managed ZIP contract does not map its main NRO");
    for (const auto& target : targets) {
        if (has_file_ancestor(target, targets)) return reject("Managed ZIP destinations conflict");
    }
    for (const auto& excluded : excluded_members) {
        if (!path_is_safe(excluded, out_error)) return false;
    }
    const auto is_excluded = [&](std::string_view name) {
        return std::ranges::any_of(excluded_members, [name](const auto& excluded) {
            return name == excluded || (excluded.ends_with('/') && name.starts_with(excluded));
        });
    };

    const auto archive = open_zip(zip_path, out_error);
    std::vector<zip_stat_t> entries;
    if (!archive || !inspect_zip(archive.get(), limits, entries, out_error)) return false;

    std::unordered_set<std::string> archived_files;
    for (const auto& entry : entries) {
        const std::string_view name = entry.name;
        if (!name.ends_with('/')) archived_files.insert(ascii_lower(name));
    }
    std::vector<const zip_stat_t*> selected(files.size(), nullptr);
    for (const auto& entry : entries) {
        auto name = std::string_view(entry.name);
        const bool directory = name.ends_with('/');
        if (directory) name.remove_suffix(1);
        if (!component_path_is_allowed(name) ||
            has_file_ancestor(ascii_lower(name), archived_files)) {
            return reject("Managed ZIP entry conflicts with a file or protected component: " + std::string(name));
        }
        if (directory) continue;
        const auto mapped = mappings.find(name);
        if (mapped == mappings.end()) {
            if (is_excluded(name)) continue;
            return reject("Unreviewed Managed ZIP member: " + std::string(name));
        }
        const auto& file = files[mapped->second];
        const auto is_nro = ascii_lower(file.target_rel).ends_with(".nro");
        if (is_excluded(name) || entry.size != file.size || exceeds_expansion_ratio(entry, limits) ||
            (is_nro && (entry.size == 0 || entry.size > limits.max_single_nro_uncompressed_bytes))) {
            return reject("Managed ZIP member violates its reviewed mapping: " + std::string(name));
        }
        selected[mapped->second] = &entry;
    }
    if (std::ranges::find(selected, nullptr) != selected.end()) {
        return reject("Managed ZIP is missing a required member");
    }

    std::error_code ec;
    if (!std::filesystem::create_directory(staging_dir, ec)) {
        return reject("Failed to create new Managed ZIP staging directory");
    }
    std::vector<std::filesystem::path> staged;
    const auto fail = [&] {
        std::filesystem::remove_all(staging_dir, ec);
        if (ec) out_error += " | Failed removing staging files: " + ec.message();
        return false;
    };
    staged.reserve(files.size());
    for (std::size_t index = 0; index < files.size(); ++index) {
        const auto& file = files[index];
        staged.push_back(staging_dir / std::to_string(index));
        std::string hash;
        const auto expected = normalize_sha256_hex(file.sha256);
        if (!stream_entry(archive.get(), *selected[index], staged.back(), *expected, "reviewed SHA-256",
                          hash, out_error, cancel_flag)) {
            return fail();
        }
        if (ascii_lower(file.target_rel).ends_with(".nro")) {
            const auto nro = parse_nro_file(staged.back());
            if (!nro.valid_nro || !nro.valid_aset || !nro.valid_nacp || nro.platform != NroPlatformTarget::Switch2) {
                out_error = "Managed ZIP NRO has invalid Switch 2 metadata: " + file.member_path;
                return fail();
            }
        }
    }
    out_staged = std::move(staged);
    return true;
}

} // namespace kaiupdater
