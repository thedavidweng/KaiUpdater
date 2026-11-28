import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


CLI = Path(sys.argv[1] if len(sys.argv) > 1 else "build-host/nro-inspect").resolve()
NRO_SIZE = 0x10000
ASET_SIZE = 0x38
NACP_SIZE = 0x4000


def synthetic_nro():
    data = bytearray(NRO_SIZE + ASET_SIZE + NACP_SIZE)
    struct.pack_into("<I", data, 4, 0x80)
    struct.pack_into("<4sII", data, 0x10, b"NRO0", 0, NRO_SIZE)
    struct.pack_into("<4s", data, 0x80, b"MOD0")
    struct.pack_into("<4sII4sII4sII", data, 0x9C,
                     b"EXT0", 0, 0, b"OUN0", 2, 1, b"LNY2", 2, 0)
    struct.pack_into("<4sI6Q", data, NRO_SIZE, b"ASET", 0, 0, 0, ASET_SIZE, NACP_SIZE, 0, 0)
    nacp = NRO_SIZE + ASET_SIZE
    title = "  テスト  App \n".encode()
    author = b" Author  Name "
    slot = nacp + 2 * 0x300
    data[slot:slot + len(title)] = title
    data[slot + 0x200:slot + 0x200 + len(author)] = author
    data[nacp + 0x3060:nacp + 0x3065] = b"1.2.3"
    return data


def run(*args, expected):
    result = subprocess.run([CLI, *args], capture_output=True, encoding="utf-8",
                            timeout=10)
    assert result.returncode == expected, result
    if expected == 64:
        assert not result.stdout and result.stderr, result
        return None
    assert not result.stderr and len(result.stdout.splitlines()) == 1, result
    return json.loads(result.stdout)


def main():
    assert run("--version", expected=0) == {"parser_version": 2}
    run(expected=64)
    run("too", "many", expected=64)

    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "fixture.nro"
        missing = run(path, expected=2)
        assert missing["error_code"] == "stat_failed" and missing["sha256"] == ""

        data = synthetic_nro()
        path.write_bytes(data)
        assert run(path, expected=0) == {
            "parser_version": 2,
            "valid_nro": True,
            "valid_aset": True,
            "valid_nacp": True,
            "platform": "switch2",
            "oun0_version": 1,
            "abi_revision": 2,
            "nacp_lang_slot": 2,
            "title": "  テスト  App",
            "author": " Author  Name",
            "normalized_title": "テスト app",
            "normalized_author": "author name",
            "display_version": "1.2.3",
            "nro_size": NRO_SIZE,
            "file_size": len(data),
            "icon_size": 0,
            "sha256": hashlib.sha256(data).hexdigest(),
            "error_code": "none",
            "error": "",
        }

        path.write_bytes(data[:NRO_SIZE])
        bare = run(path, expected=0)
        assert bare["valid_nro"] and not bare["valid_aset"] and bare["error_code"] == "none"

        malformed_title = bytearray(data)
        malformed_title[NRO_SIZE + ASET_SIZE + 2 * 0x300] = 0xFF
        path.write_bytes(malformed_title)
        assert run(path, expected=0)["title"].startswith("\ufffd")

        for fixture, error_code, valid_nro in (
            (data[:64], "too_small", False),
            (data[:NRO_SIZE - 1], "invalid_nro_size", False),
            (bytes(0x80), "missing_nro_magic", False),
            (data[:NRO_SIZE + 1], "invalid_aset_header", True),
            (data[:NRO_SIZE] + b"BAD!" + data[NRO_SIZE + 4:], "invalid_aset_header", True),
            (data[:-1], "invalid_aset_ranges", True),
        ):
            path.write_bytes(fixture)
            result = run(path, expected=2)
            assert result["error_code"] == error_code and result["error"], result
            assert result["valid_nro"] == valid_nro and not result["valid_aset"], result
            assert result["sha256"] == hashlib.sha256(fixture).hexdigest(), result


if __name__ == "__main__":
    main()
