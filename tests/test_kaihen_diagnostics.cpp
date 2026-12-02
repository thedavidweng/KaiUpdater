#include "kaiupdater/fs_utils.hpp"
#include "kaiupdater/kaihen_diagnostics.hpp"
#include "kaiupdater/sha256.hpp"
#include "yyjson.h"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace kaiupdater;

namespace {

struct ScratchDirectory {
    std::filesystem::path path;

    ScratchDirectory()
        : path(std::filesystem::temp_directory_path() /
               ("kaihen-diag-" + std::to_string(std::random_device{}()))) {
        assert(std::filesystem::create_directory(path));
    }

    ~ScratchDirectory() { std::filesystem::remove_all(path); }
};

void write_bytes(const std::filesystem::path& path, std::string_view bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    assert(file);
}

void expect(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << message << "\n";
        assert(false);
    }
}

void test_official_20261128_1_system_json_fixture() {
    std::string raw_fixture;
    std::string err;
    assert(read_file_bounded("tests/fixtures/kaihen_20261128_1_system.json", 65536, raw_fixture, err));

    // 1. Verbatim upstream 20261128.1 system.json parses cleanly; with absent .so files -> ChecksumMismatch.
    {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen/system.json", raw_fixture);
        const auto got = inspect_kaihen_sd_diagnostics(sd.path);
        expect(got.system_json_status == SystemJsonStatus::ChecksumMismatch, "verbatim fixture missing libs");
        expect(got.system_json_version == "20261128.1", "official version");
        expect(got.declared_components.size() == 2, "libounce + ouncevk");
        expect(got.declared_components[0].name == "libounce" && got.declared_components[0].version == "20261127-1",
               "libounce component");
        expect(got.declared_components[1].name == "ouncevk" && got.declared_components[1].version == "20261123.1-1",
               "ouncevk component");
        expect(got.declared_shared_libraries.size() == 8, "8 declared shared libs");
        expect(got.missing_shared_libraries.size() == 8, "all 8 missing when disk empty");
    }

    // 2. Populate all 8 declared paths from the upstream 20261128.1 fixture structure and verify Verified,
    //    then test SHA-256 mismatch, size mismatch, missing file, unsupported schema, and malformed cases.
    {
        ScratchDirectory sd;
        std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
            yyjson_read(raw_fixture.data(), raw_fixture.size(), 0), yyjson_doc_free);
        assert(doc);
        std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> mut(
            yyjson_doc_mut_copy(doc.get(), nullptr), yyjson_mut_doc_free);
        auto* root = yyjson_mut_doc_get_root(mut.get());
        auto* comps = yyjson_mut_obj_get(root, "components");
        std::size_t ci, cc;
        yyjson_mut_val* comp;
        yyjson_mut_arr_foreach(comps, ci, cc, comp) {
            auto* files = yyjson_mut_obj_get(comp, "files");
            std::size_t fi, fc;
            yyjson_mut_val* fobj;
            yyjson_mut_arr_foreach(files, fi, fc, fobj) {
                const std::string rel(yyjson_mut_get_str(yyjson_mut_obj_get(fobj, "path")));
                const std::string payload = "elf-shared-object:" + rel;
                write_bytes(sd.path / rel, payload);
                const std::string hex = sha256_hex(payload);
                yyjson_mut_obj_replace(fobj, yyjson_mut_str(mut.get(), "sha256"),
                                       yyjson_mut_strcpy(mut.get(), hex.c_str()));
                yyjson_mut_obj_replace(fobj, yyjson_mut_str(mut.get(), "size"),
                                       yyjson_mut_uint(mut.get(), payload.size()));
            }
        }
        std::size_t json_len = 0;
        std::unique_ptr<char, decltype(&std::free)> serialized(
            yyjson_mut_write(mut.get(), YYJSON_WRITE_PRETTY, &json_len), std::free);
        assert(serialized);
        const std::string populated_json(serialized.get(), json_len);
        write_bytes(sd.path / "kaihen/system.json", populated_json);
        write_bytes(sd.path / "kaihen/plugins/ftpd.nso", "plugin");

        const auto verified = inspect_kaihen_sd_diagnostics(sd.path);
        expect(verified.system_json_status == SystemJsonStatus::Verified, "all 8 libs verified");
        expect(verified.missing_shared_libraries.empty(), "0 missing");
        expect(verified.mismatched_shared_libraries.empty(), "0 mismatched");
        expect(verified.present_lib_files.size() == 8, "8 present lib files");
        expect(verified.present_plugin_files == std::vector<std::string>{"ftpd.nso"}, "plugin listed");

        // Same-size 1-byte corruption in libouncevk-gl.so.1 -> ChecksumMismatch
        std::string corrupted = "elf-shared-object:kaihen/lib/libouncevk-gl.so.1";
        corrupted.back() = 'X';
        write_bytes(sd.path / "kaihen/lib/libouncevk-gl.so.1", corrupted);
        const auto sha_bad = inspect_kaihen_sd_diagnostics(sd.path);
        expect(sha_bad.system_json_status == SystemJsonStatus::ChecksumMismatch, "1-byte corruption detected");
        expect(sha_bad.mismatched_shared_libraries == std::vector<std::string>{"kaihen/lib/libouncevk-gl.so.1"},
               "mismatched file pinpointed");

        // Remove libEGL.so.1 -> ChecksumMismatch with both missing and mismatched tracked
        assert(std::filesystem::remove(sd.path / "kaihen/lib/libEGL.so.1"));
        const auto missing_one = inspect_kaihen_sd_diagnostics(sd.path);
        expect(missing_one.system_json_status == SystemJsonStatus::ChecksumMismatch, "missing + mismatch");
        expect(missing_one.missing_shared_libraries == std::vector<std::string>{"kaihen/lib/libEGL.so.1"},
               "missing libEGL.so.1");
    }

    // 3. Unsupported schema is reported as Unverified, NEVER Verified!
    for (const std::string_view unsupported : {
             std::string_view{R"({})"},
             std::string_view{R"({"libraries":["libounce.so.1"]})"},
             std::string_view{R"({"schema_version":2,"entries":[]})"},
         }) {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen/lib/libounce.so.1", "ounce-lib");
        write_bytes(sd.path / "kaihen/system.json", unsupported);
        const auto got = inspect_kaihen_sd_diagnostics(sd.path);
        expect(got.system_json_status == SystemJsonStatus::Unverified, "unsupported schema -> unverified");
        expect(got.system_json_status != SystemJsonStatus::Verified, "never marked verified");
    }

    // 4. Malformed JSON, non-object root, empty components, bad sha256, unsafe traversal path
    for (const std::string_view bad : {
             std::string_view{"{ not json"},
             std::string_view{"[1,2,3]"},
             std::string_view{R"({"version":"20261128.1","components":[]})"},
             std::string_view{R"({"version":"20261128.1","components":[{"name":"x","version":"1","files":[{"path":"kaihen/lib/a.so","sha256":"short"}]}]})"},
             std::string_view{R"({"version":"20261128.1","components":[{"name":"x","version":"1","files":[{"path":"kaihen/lib/../evil.so","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}]})"},
             std::string_view{R"({"version":"20261128.1","components":[{"name":"x","version":"1","files":[{"path":"switch/app.nro","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}]})"},
         }) {
        ScratchDirectory sd;
        write_bytes(sd.path / "kaihen/system.json", bad);
        const auto got = inspect_kaihen_sd_diagnostics(sd.path);
        expect(got.system_json_status == SystemJsonStatus::Malformed, "malformed system.json");
    }
}

void test_runtime_and_unverified_default_formatting() {
    KaihenDiagnosticsReport uninspected;
    expect(uninspected.sd.system_json_status == SystemJsonStatus::Unverified, "default unverified");
    expect(uninspected.format_system_json_summary().find("unverified") != std::string::npos, "unverified label");

    KaihenDiagnosticsReport report;
    report.runtime.queried = true;
    report.runtime.ro_session_available = true;
    report.runtime.hen_session_available = true;
    report.runtime.protocol_version = 13;
    report.runtime.compiled_protocol_version = 7;
    report.runtime.published_plugins = {"ftpd", "sys-clk"};
    report.sd.inspected = true;
    report.sd.system_json_status = SystemJsonStatus::Verified;
    report.sd.system_json_version = "20261128.1";
    report.sd.declared_components = {{"libounce", "20261127-1"}};
    report.sd.declared_shared_libraries = {"kaihen/lib/libounce.so.1"};

    const auto runtime = report.format_runtime_summary();
    expect(runtime.find("active") != std::string::npos, "active");
    expect(runtime.find("protocol 13") != std::string::npos, "protocol");
    expect(runtime.find("compiled 7") != std::string::npos, "compiled");
    expect(runtime.find("ftpd, sys-clk") != std::string::npos, "plugins");
    expect(runtime.find('\xE2') == std::string::npos, "no em dash bytes");

    expect(report.format_system_json_summary().find("verified (manifest version 20261128.1)") != std::string::npos,
           "verified summary");

    report.runtime.ro_session_available = false;
    expect(report.format_runtime_summary().find("ldr:ro unavailable") != std::string::npos, "no ro");

    report.runtime.ro_session_available = true;
    report.runtime.initialization_result = 0x4a2;
    expect(report.format_runtime_summary().find("initialization failed") != std::string::npos, "init");
    expect(report.format_runtime_summary().find("1186") != std::string::npos, "init code");
}

} // namespace

int main() {
    test_official_20261128_1_system_json_fixture();
    test_runtime_and_unverified_default_formatting();
    std::cout << "kaiHEN diagnostics tests passed.\n";
    return 0;
}
