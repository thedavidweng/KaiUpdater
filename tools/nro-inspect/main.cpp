#include "kaiupdater/nro_parser.hpp"
#include "kaiupdater/sha256.hpp"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>

#include "yyjson.h"

namespace {

const char* platform_string(kaiupdater::NroPlatformTarget platform) {
    using enum kaiupdater::NroPlatformTarget;
    switch (platform) {
        case Switch1: return "switch1";
        case Switch2: return "switch2";
        case Unknown: return "unknown";
    }
    return "unknown";
}

bool add_metadata(yyjson_mut_doc* doc, yyjson_mut_val* root,
                  const kaiupdater::NroMetadata& meta, const std::string& sha256) {
    return yyjson_mut_obj_add_bool(doc, root, "valid_nro", meta.valid_nro) &&
           yyjson_mut_obj_add_bool(doc, root, "valid_aset", meta.valid_aset) &&
           yyjson_mut_obj_add_bool(doc, root, "valid_nacp", meta.valid_nacp) &&
           yyjson_mut_obj_add_str(doc, root, "platform", platform_string(meta.platform)) &&
           yyjson_mut_obj_add_uint(doc, root, "oun0_version", meta.oun0_version) &&
           yyjson_mut_obj_add_uint(doc, root, "abi_revision", meta.abi_revision) &&
           yyjson_mut_obj_add_int(doc, root, "nacp_lang_slot", meta.nacp_lang_slot) &&
           yyjson_mut_obj_add_str(doc, root, "title", meta.title.c_str()) &&
           yyjson_mut_obj_add_str(doc, root, "author", meta.author.c_str()) &&
           yyjson_mut_obj_add_str(doc, root, "normalized_title", meta.normalized_title.c_str()) &&
           yyjson_mut_obj_add_str(doc, root, "normalized_author", meta.normalized_author.c_str()) &&
           yyjson_mut_obj_add_str(doc, root, "display_version", meta.display_version.c_str()) &&
           yyjson_mut_obj_add_uint(doc, root, "nro_size", meta.nro_size) &&
           yyjson_mut_obj_add_uint(doc, root, "file_size", meta.file_size) &&
           yyjson_mut_obj_add_uint(doc, root, "icon_size", meta.icon_size) &&
           yyjson_mut_obj_add_str(doc, root, "sha256", sha256.c_str()) &&
           yyjson_mut_obj_add_str(doc, root, "error_code", nro_parse_error_code_string(meta.error_code)) &&
           yyjson_mut_obj_add_str(doc, root, "error", meta.error.c_str());
}

} // namespace

int main(int argc, char* argv[]) {
    using kaiupdater::NroParseErrorCode;
    if (argc != 2) {
        std::fputs("Usage: nro-inspect <path> | --version\n", stderr);
        return 64;
    }
    const bool version_only = std::string_view(argv[1]) == "--version";
    kaiupdater::NroMetadata meta;
    std::string sha256;
    if (!version_only) {
        const std::filesystem::path path(argv[1]);
        meta = kaiupdater::parse_nro_file(path);
        if (meta.error_code != NroParseErrorCode::StatFailed) {
            std::string hash_error;
            if (!kaiupdater::sha256_file(path, sha256, hash_error) &&
                meta.error_code == NroParseErrorCode::None) {
                meta.error_code = NroParseErrorCode::ReadFailed;
                meta.error = hash_error;
            }
        }
    }

    const std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc(
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
    auto* root = yyjson_mut_obj(doc.get());
    yyjson_mut_doc_set_root(doc.get(), root);
    if (!yyjson_mut_obj_add_uint(doc.get(), root, "parser_version", kaiupdater::kNroParserVersion) ||
        (!version_only && !add_metadata(doc.get(), root, meta, sha256))) {
        std::fputs("nro-inspect: unable to build JSON\n", stderr);
        return 2;
    }

    // Escape Unicode so malformed NACP text is emitted as replacement characters.
    constexpr auto flags = YYJSON_WRITE_NEWLINE_AT_END | YYJSON_WRITE_ESCAPE_UNICODE |
                           YYJSON_WRITE_ALLOW_INVALID_UNICODE;
    std::size_t size = 0;
    const std::unique_ptr<char, decltype(&std::free)> json(
        yyjson_mut_write(doc.get(), flags, &size), std::free);
    if (!json || std::fwrite(json.get(), 1, size, stdout) != size) {
        std::fputs("nro-inspect: unable to write JSON\n", stderr);
        return 2;
    }
    return version_only || (meta.valid_nro && meta.error_code == NroParseErrorCode::None) ? 0 : 2;
}
