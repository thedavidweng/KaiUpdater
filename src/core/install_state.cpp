#include "kaiupdater/install_state.hpp"

#include <cstdio>

#include "kaiupdater/sha256.hpp"
#include "yyjson.h"

namespace kaiupdater {

namespace {

bool read_file_str(const std::filesystem::path& path, std::string& out, std::string& err) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        err = "Unable to stat state file: " + path.string();
        return false;
    }
    if (sz > 8u * 1024u * 1024u) {
        err = "State file too large";
        return false;
    }
    std::FILE* fp = std::fopen(path.string().c_str(), "rb");
    if (!fp) {
        err = "Unable to open state file: " + path.string();
        return false;
    }
    out.resize(static_cast<std::size_t>(sz));
    if (sz > 0 && std::fread(out.data(), 1, out.size(), fp) != out.size()) {
        std::fclose(fp);
        err = "Failed reading state file";
        return false;
    }
    std::fclose(fp);
    return true;
}

bool write_file_atomic(const std::filesystem::path& path, std::string_view content, std::string& err) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            err = "Failed creating directory: " + path.parent_path().string();
            return false;
        }
    }

    std::filesystem::path tmp = path;
    tmp += ".tmp";

    std::FILE* fp = std::fopen(tmp.string().c_str(), "wb");
    if (!fp) {
        err = "Unable to open temp state file for write: " + tmp.string();
        return false;
    }
    if (!content.empty() && std::fwrite(content.data(), 1, content.size(), fp) != content.size()) {
        std::fclose(fp);
        std::filesystem::remove(tmp, ec);
        err = "Failed writing temp state file";
        return false;
    }
    std::fflush(fp);
    std::fclose(fp);

    // Note: on Horizon FAT/exFAT, rename over an existing file may fail unless removed first.
    std::filesystem::remove(path, ec);
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        err = "Failed renaming state file into place: " + ec.message();
        return false;
    }
    err.clear();
    return true;
}

std::string get_str(yyjson_val* obj, const char* key) {
    yyjson_val* v = yyjson_obj_get(obj, key);
    if (v && yyjson_is_str(v)) {
        const char* s = yyjson_get_str(v);
        return s ? std::string(s, yyjson_get_len(v)) : std::string{};
    }
    return {};
}

std::uint64_t get_u64(yyjson_val* obj, const char* key) {
    yyjson_val* v = yyjson_obj_get(obj, key);
    return (v && yyjson_is_uint(v)) ? yyjson_get_uint(v) : 0;
}

} // namespace

bool InstallStateStore::load(const std::filesystem::path& path, std::string& out_error) {
    records_.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        out_error.clear();
        return true;
    }

    std::string text;
    if (!read_file_str(path, text, out_error)) {
        return false;
    }

    yyjson_read_err err{};
    yyjson_doc* doc = yyjson_read_opts(text.data(), text.size(), 0, nullptr, &err);
    if (!doc) {
        out_error = std::string("Invalid state.json: ") + (err.msg ? err.msg : "parse error");
        return false;
    }

    yyjson_val* root = yyjson_doc_get_root(doc);
    yyjson_val* recs = yyjson_is_obj(root) ? yyjson_obj_get(root, "records") : nullptr;
    if (!recs || !yyjson_is_obj(recs)) {
        yyjson_doc_free(doc);
        out_error = "state.json missing 'records' object";
        return false;
    }

    yyjson_val* k = nullptr;
    yyjson_val* v = nullptr;
    yyjson_obj_iter iter = yyjson_obj_iter_with(recs);
    while ((k = yyjson_obj_iter_next(&iter))) {
        v = yyjson_obj_iter_get_val(k);
        if (!yyjson_is_obj(v)) {
            continue;
        }
        InstallationRecord rec;
        rec.repo_id = yyjson_get_str(k);
        rec.repo = get_str(v, "repo");
        rec.target_path = get_str(v, "target_path");
        rec.release_id = get_u64(v, "release_id");
        rec.release_tag = get_str(v, "release_tag");
        rec.asset_id = get_u64(v, "asset_id");
        rec.asset_name = get_str(v, "asset_name");
        rec.installed_sha256 = get_str(v, "installed_sha256");
        rec.installed_at = get_u64(v, "installed_at");

        if (yyjson_val* paths = yyjson_obj_get(v, "installed_paths"); paths && yyjson_is_arr(paths)) {
            std::size_t idx = 0, max = 0;
            yyjson_val* elem = nullptr;
            yyjson_arr_foreach(paths, idx, max, elem) {
                if (yyjson_is_str(elem)) {
                    rec.installed_paths.emplace_back(yyjson_get_str(elem), yyjson_get_len(elem));
                }
            }
        }
        if (!rec.repo_id.empty()) {
            records_.insert_or_assign(rec.repo_id, std::move(rec));
        }
    }

    yyjson_doc_free(doc);
    out_error.clear();
    return true;
}

bool InstallStateStore::save(const std::filesystem::path& path, std::string& out_error) const {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    if (!doc) {
        out_error = "Out of memory allocating state.json";
        return false;
    }
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_int(doc, root, "schema_version", 1);
    yyjson_mut_val* recs = yyjson_mut_obj_add_obj(doc, root, "records");

    for (const auto& [id, rec] : records_) {
        yyjson_mut_val* obj = yyjson_mut_obj_add_obj(doc, recs, id.c_str());
        yyjson_mut_obj_add_str(doc, obj, "repo", rec.repo.c_str());
        yyjson_mut_obj_add_str(doc, obj, "target_path", rec.target_path.c_str());
        yyjson_mut_obj_add_uint(doc, obj, "release_id", rec.release_id);
        yyjson_mut_obj_add_str(doc, obj, "release_tag", rec.release_tag.c_str());
        yyjson_mut_obj_add_uint(doc, obj, "asset_id", rec.asset_id);
        yyjson_mut_obj_add_str(doc, obj, "asset_name", rec.asset_name.c_str());
        yyjson_mut_obj_add_str(doc, obj, "installed_sha256", rec.installed_sha256.c_str());
        yyjson_mut_obj_add_uint(doc, obj, "installed_at", rec.installed_at);
        yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc, obj, "installed_paths");
        for (const auto& p : rec.installed_paths) {
            yyjson_mut_arr_add_str(doc, arr, p.c_str());
        }
    }

    std::size_t len = 0;
    char* json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, &len);
    yyjson_mut_doc_free(doc);
    if (!json) {
        out_error = "Failed serializing state.json";
        return false;
    }
    const bool ok = write_file_atomic(path, std::string_view(json, len), out_error);
    std::free(json);
    return ok;
}

std::optional<InstallationRecord> InstallStateStore::find(const std::string& repo_id) const {
    const auto it = records_.find(repo_id);
    if (it == records_.end()) {
        return std::nullopt;
    }
    return it->second;
}

void InstallStateStore::upsert(InstallationRecord record) {
    const std::string id = record.repo_id;
    records_.insert_or_assign(id, std::move(record));
}

void InstallStateStore::remove(const std::string& repo_id) {
    records_.erase(repo_id);
}

std::vector<LocalInventoryItem> inspect_local_inventory(
    const std::vector<RepositoryEntry>& entries,
    InstallStateStore& state,
    const std::filesystem::path& sdmc_root,
    bool persist_invalidations) {
    std::vector<LocalInventoryItem> out;
    out.reserve(entries.size());

    for (const auto& entry : entries) {
        LocalInventoryItem item;
        item.entry = entry;

        const std::filesystem::path local_path =
            resolve_sdmc_path(entry.canonical_target_rel, sdmc_root);
        std::error_code ec;
        item.installed = std::filesystem::is_regular_file(local_path, ec);

        const auto stored = state.find(entry.id);
        if (!item.installed) {
            if (stored.has_value()) {
                item.state_invalidated_externally = true;
                if (persist_invalidations) {
                    state.remove(entry.id);
                }
            }
            out.push_back(std::move(item));
            continue;
        }

        item.nro = parse_nro_file(local_path);
        std::string hash_err;
        (void)sha256_file(local_path, item.disk_sha256, hash_err);

        if (stored.has_value()) {
            if (!item.disk_sha256.empty() &&
                !stored->installed_sha256.empty() &&
                item.disk_sha256 == stored->installed_sha256) {
                item.state_valid = true;
                item.record = stored;
            } else {
                item.state_invalidated_externally = true;
                if (persist_invalidations) {
                    state.remove(entry.id);
                }
            }
        }

        if (item.state_valid && item.record.has_value() && !item.record->release_tag.empty()) {
            item.effective_local_version = item.record->release_tag;
        } else if (item.nro.valid_nacp && !item.nro.display_version.empty()) {
            item.effective_local_version = item.nro.display_version;
        }

        out.push_back(std::move(item));
    }

    return out;
}

} // namespace kaiupdater
