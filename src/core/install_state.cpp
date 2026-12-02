#include "kaiupdater/install_state.hpp"

#include <cstdio>

#include "kaiupdater/fs_utils.hpp"
#include "kaiupdater/sha256.hpp"
#include "yyjson.h"

namespace kaiupdater {

namespace {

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

std::string target_key(std::string_view key) {
    const auto separator = key.find('|');
    if (separator != std::string_view::npos) key.remove_prefix(separator + 1);
    return normalize_sdmc_relative_path(key).value_or("");
}

} // namespace

bool InstallStateStore::load(const std::filesystem::path& path, std::string& out_error) {
    records_.clear();
    needs_migration_ = false;
    const MetadataReconcileResult reconciled = reconcile_metadata_file(path);
    if (reconciled.presence == MetadataPresence::Unresolved) {
        out_error = reconciled.error.empty()
            ? ("Unresolved state recovery metadata for " + path.string())
            : reconciled.error;
        return false;
    }
    if (reconciled.presence == MetadataPresence::Absent) {
        out_error.clear();
        return true;
    }

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        out_error = "State metadata reconcile reported a file that is not readable: " + path.string();
        return false;
    }

    std::string text;
    if (!read_file_bounded(path, 8u * 1024u * 1024u, text, out_error)) {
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
    const auto schema = get_u64(root, "schema_version");
    if ((schema != 1 && schema != 2) || !yyjson_is_obj(recs)) {
        yyjson_doc_free(doc);
        out_error = "Unsupported state.json schema or missing records";
        return false;
    }

    needs_migration_ = schema == 1;
    yyjson_val* k = nullptr;
    yyjson_val* v = nullptr;
    yyjson_obj_iter iter = yyjson_obj_iter_with(recs);
    while ((k = yyjson_obj_iter_next(&iter))) {
        v = yyjson_obj_iter_get_val(k);
        if (!yyjson_is_obj(v)) {
            yyjson_doc_free(doc);
            out_error = "Invalid installation record in state.json";
            return false;
        }
        InstallationRecord rec;
        const std::string_view key(yyjson_get_str(k), yyjson_get_len(k));
        rec.package_id = get_str(v, "package_id");
        rec.github_repo_id = get_u64(v, "github_repo_id");
        rec.nacp_version = get_str(v, "nacp_version");
        rec.repo = get_str(v, "repo");
        rec.target_path = get_str(v, "target_path");
        if (rec.repo.empty() && key.find('|') != std::string_view::npos) {
            rec.repo = key.substr(0, key.find('|'));
        }
        rec.canonical_target_rel = target_key(rec.target_path.empty() ? key : rec.target_path);
        if (rec.canonical_target_rel.empty()) {
            yyjson_doc_free(doc);
            out_error = "Invalid target in state.json";
            return false;
        }
        needs_migration_ |= key != rec.canonical_target_rel || rec.target_path != rec.canonical_target_rel ||
                            get_str(v, "canonical_target_rel") != rec.canonical_target_rel;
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
        const auto previous = records_.find(rec.canonical_target_rel);
        if (previous == records_.end() || rec.installed_at > previous->second.installed_at ||
            (rec.installed_at == previous->second.installed_at &&
             previous->second.installed_sha256.empty() && !rec.installed_sha256.empty())) {
            upsert(std::move(rec));
        }
    }

    yyjson_doc_free(doc);
    // Primary parsed. A leftover `.prev` is the pre-commit copy and is safe to drop.
    if (!discard_metadata_predecessor(path, out_error)) {
        return false;
    }
    out_error.clear();
    return true;
}

bool InstallStateStore::save(const std::filesystem::path& path, std::string& out_error) const {
    if (metadata_sidecar_exists(path)) {
        out_error = "Unresolved state recovery metadata; refusing to overwrite " + path.string();
        return false;
    }
    std::error_code exists_ec;
    if (std::filesystem::exists(path, exists_ec)) {
        InstallStateStore existing;
        std::string existing_err;
        if (!existing.load(path, existing_err)) {
            out_error = "Refusing to overwrite unreadable state.json: " + existing_err;
            return false;
        }
    } else if (exists_ec) {
        out_error = "Failed probing state.json: " + exists_ec.message();
        return false;
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    if (!doc) {
        out_error = "Out of memory allocating state.json";
        return false;
    }
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_int(doc, root, "schema_version", 2);
    yyjson_mut_val* recs = yyjson_mut_obj_add_obj(doc, root, "records");

    for (const auto& [id, rec] : records_) {
        yyjson_mut_val* obj = yyjson_mut_obj(doc);
        yyjson_mut_obj_add(recs, yyjson_mut_strcpy(doc, id.c_str()), obj);
        yyjson_mut_obj_add_strcpy(doc, obj, "repo", rec.repo.c_str());
        yyjson_mut_obj_add_strcpy(doc, obj, "target_path", rec.target_path.c_str());
        yyjson_mut_obj_add_strcpy(doc, obj, "canonical_target_rel", id.c_str());
        yyjson_mut_obj_add_strcpy(doc, obj, "package_id", rec.package_id.c_str());
        yyjson_mut_obj_add_uint(doc, obj, "github_repo_id", rec.github_repo_id);
        yyjson_mut_obj_add_strcpy(doc, obj, "nacp_version", rec.nacp_version.c_str());
        yyjson_mut_obj_add_uint(doc, obj, "release_id", rec.release_id);
        yyjson_mut_obj_add_strcpy(doc, obj, "release_tag", rec.release_tag.c_str());
        yyjson_mut_obj_add_uint(doc, obj, "asset_id", rec.asset_id);
        yyjson_mut_obj_add_strcpy(doc, obj, "asset_name", rec.asset_name.c_str());
        yyjson_mut_obj_add_strcpy(doc, obj, "installed_sha256", rec.installed_sha256.c_str());
        yyjson_mut_obj_add_uint(doc, obj, "installed_at", rec.installed_at);
        yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc, obj, "installed_paths");
        for (const auto& p : rec.installed_paths) {
            yyjson_mut_arr_add_strcpy(doc, arr, p.c_str());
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

std::optional<InstallationRecord> InstallStateStore::find(const std::string& canonical_target_rel,
                                                          bool allow_case_fold) const {
    const std::string key = target_key(canonical_target_rel);
    const auto it = records_.find(key);
    if (it != records_.end()) {
        return it->second;
    }
    if (!allow_case_fold || key.empty()) {
        return std::nullopt;
    }
    const InstallationRecord* match = nullptr;
    for (const auto& [k, rec] : records_) {
        if (equal_ignore_ascii_case(k, key)) {
            if (match != nullptr) return std::nullopt; // Ambiguous case variants in store
            match = &rec;
        }
    }
    return match ? std::optional<InstallationRecord>(*match) : std::nullopt;
}

void InstallStateStore::upsert(InstallationRecord record, bool replace_case_equivalent) {
    const std::string id = target_key(record.canonical_target_rel.empty() ? record.target_path :
                                     record.canonical_target_rel);
    if (id.empty()) return;
    if (replace_case_equivalent) {
        std::erase_if(records_, [&](const auto& item) {
            return item.first != id && equal_ignore_ascii_case(item.first, id);
        });
    }
    record.canonical_target_rel = id;
    record.target_path = id;
    records_.insert_or_assign(id, std::move(record));
}

void InstallStateStore::remove(const std::string& canonical_target_rel, bool remove_case_equivalent) {
    const std::string key = target_key(canonical_target_rel);
    records_.erase(key);
    if (remove_case_equivalent && !key.empty()) {
        std::erase_if(records_, [&](const auto& item) {
            return equal_ignore_ascii_case(item.first, key);
        });
    }
}

void InstallStateStore::merge_missing_from(const InstallStateStore& other) {
    for (const auto& [id, rec] : other.records_) {
        if (records_.find(id) == records_.end()) {
            records_.emplace(id, rec);
        }
    }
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

        const auto stored = state.find(entry.canonical_target_rel);
        if (!item.installed) {
            if (stored.has_value()) {
                item.state_invalidated_externally = true;
                if (persist_invalidations) {
                    state.remove(entry.canonical_target_rel);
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
                    state.remove(entry.canonical_target_rel);
                }
            }
        }

        if (item.nro.valid_nacp) {
            item.effective_local_version = item.nro.display_version;
        }

        out.push_back(std::move(item));
    }

    return out;
}

} // namespace kaiupdater
