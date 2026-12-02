"""Differential tests comparing C++ zip_nro_extractor against Python zipfile."""

from __future__ import annotations

import hashlib
import io
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import zipfile
import zlib

from tools.catalog import refresh

ROOT = Path(__file__).resolve().parents[1]
CPP_BINS = [
    ROOT / "build-host" / "test_installer",
    ROOT / "build-host" / "test_installer_asan",
]


def make_switch2_nro(version: str = "1.0.0", pad_bytes: int = 0) -> bytes:
    nro_size = 0x200
    aset_hdr = 0x38
    nacp_size = 0x4000
    buf = bytearray(nro_size + aset_hdr + nacp_size + pad_bytes)
    struct.pack_into("<I", buf, 4, 0x80)
    struct.pack_into("<I", buf, 0x10, 0x304F524E)
    struct.pack_into("<I", buf, 0x18, nro_size)
    struct.pack_into("<I", buf, 0x80, 0x30444F4D)
    struct.pack_into("<I", buf, 0x9C, 0x304E554F)
    struct.pack_into("<I", buf, 0xA0, 2)
    struct.pack_into("<I", buf, 0xA4, 1)
    struct.pack_into("<I", buf, nro_size, 0x54455341)
    struct.pack_into("<Q", buf, nro_size + 24, aset_hdr)
    struct.pack_into("<Q", buf, nro_size + 32, nacp_size)
    nacp = nro_size + aset_hdr
    buf[nacp:nacp + 7] = b"DiffApp"
    ver = version.encode("ascii")
    buf[nacp + 0x3060:nacp + 0x3060 + len(ver)] = ver
    if pad_bytes:
        pattern = (b"KaiUpdater-Switch2-Differential-" * ((pad_bytes // 32) + 1))[:pad_bytes]
        buf[nacp + nacp_size:] = pattern
    return bytes(buf)


def build_streaming_data_descriptor_zip(member_name: str, payload: bytes) -> bytes:
    """Build a valid bit-3 streaming Deflate ZIP where LFH has zeroed CRC/sizes."""
    comp_obj = zlib.compressobj(6, zlib.DEFLATED, -zlib.MAX_WBITS)
    compressed = comp_obj.compress(payload) + comp_obj.flush()
    crc = zlib.crc32(payload) & 0xFFFFFFFF
    name_bytes = member_name.encode("utf-8")
    flags = 0x0008  # bit 3: sizes/CRC in data descriptor + authoritative CD

    lfh = struct.pack(
        "<IHHHHHIIIHH",
        0x04034B50, 20, flags, zipfile.ZIP_DEFLATED, 0, 0,
        0, 0, 0, len(name_bytes), 0,
    ) + name_bytes
    descriptor = struct.pack("<IIII", 0x08074B50, crc, len(compressed), len(payload))
    cd_offset = len(lfh) + len(compressed) + len(descriptor)
    cd = struct.pack(
        "<IHHHHHHIIIHHHHHII",
        0x02014B50, 20, 20, flags, zipfile.ZIP_DEFLATED, 0, 0,
        crc, len(compressed), len(payload), len(name_bytes), 0, 0, 0, 0, 0, 0,
    ) + name_bytes
    eocd = struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, 1, 1, len(cd), cd_offset, 0)
    return lfh + compressed + descriptor + cd + eocd


class ZipDifferentialTests(unittest.TestCase):
    def active_bins(self) -> list[Path]:
        bins = [b for b in CPP_BINS if b.exists()]
        self.assertTrue(bins, "build-host/test_installer must be built before running differential tests")
        return bins

    def assert_valid_parity(self, archive_bytes: bytes, member: str, expected_nro: bytes) -> None:
        expected_sha = hashlib.sha256(expected_nro).hexdigest()
        with tempfile.TemporaryDirectory(prefix="kai-zip-diff-") as tmp:
            tdir = Path(tmp)
            zpath = tdir / "sample.zip"
            zpath.write_bytes(archive_bytes)

            py_out = tdir / "py.nro"
            py_size, py_sha = refresh.extract_nro(zpath, member, py_out)
            self.assertEqual(py_size, len(expected_nro))
            self.assertEqual(py_sha, expected_sha)
            self.assertEqual(py_out.read_bytes(), expected_nro)

            for binary in self.active_bins():
                cpp_out = tdir / f"{binary.name}.nro"
                proc = subprocess.run(
                    [binary, "--extract-zip", zpath, cpp_out, member, expected_sha],
                    capture_output=True,
                    text=True,
                    timeout=15,
                )
                self.assertEqual(proc.returncode, 0, msg=f"{binary}: {proc.stderr}")
                self.assertEqual(proc.stdout.strip(), f"{expected_sha} {len(expected_nro)}")
                self.assertEqual(cpp_out.read_bytes(), py_out.read_bytes())

    def assert_both_reject(self, archive_bytes: bytes, member: str) -> None:
        with tempfile.TemporaryDirectory(prefix="kai-zip-reject-") as tmp:
            tdir = Path(tmp)
            zpath = tdir / "bad.zip"
            zpath.write_bytes(archive_bytes)

            py_out = tdir / "py.nro"
            with self.assertRaises(refresh.ARTIFACT_ERRORS):
                refresh.extract_nro(zpath, member, py_out)

            for binary in self.active_bins():
                cpp_out = tdir / f"{binary.name}.nro"
                proc = subprocess.run(
                    [binary, "--extract-zip", zpath, cpp_out, member],
                    capture_output=True,
                    text=True,
                    timeout=15,
                )
                self.assertEqual(proc.returncode, 1, msg=f"{binary} exit={proc.returncode} stderr={proc.stderr!r}")
                self.assertTrue(proc.stderr.strip(), msg=f"{binary} rejected {member} without diagnostic")
                self.assertFalse(cpp_out.exists())

    def test_valid_store_deflate_zip64_docs_and_streaming_parity(self) -> None:
        small_nro = make_switch2_nro("1.0.0")
        multi_chunk_nro = make_switch2_nro("2.3.4", pad_bytes=200 * 1024)

        # 1. ZIP_STORED with explicit directory entries and archive comment
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_STORED) as zf:
            zf.mkdir("switch/")
            zf.mkdir("switch/demo/")
            zf.writestr("switch/demo/demo.nro", small_nro)
            zf.comment = b"KaiUpdater Contract 1 comment"
        self.assert_valid_parity(buf.getvalue(), "switch/demo/demo.nro", small_nro)

        # 2. ZIP_DEFLATED multi-chunk (>192 KiB) with all allowed documentation filenames
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("README.md", b"# Demo\n")
            zf.writestr("LICENSE", b"MIT\n")
            zf.writestr("LICENCE.txt", b"MIT UK\n")
            zf.writestr("NOTICE.md", b"Notice\n")
            zf.writestr("COPYING.txt", b"Copy\n")
            zf.writestr("CHANGELOG", b"v2.3.4\n")
            zf.writestr("switch/demo/demo.nro", multi_chunk_nro)
        self.assert_valid_parity(buf.getvalue(), "switch/demo/demo.nro", multi_chunk_nro)

        # 3. Force a ZIP64 local header and ZIP64 central directory/end records.
        buf = io.BytesIO()
        with patch.object(zipfile, "ZIP64_LIMIT", 128), zipfile.ZipFile(buf, "w") as zf:
            info = zipfile.ZipInfo("switch/zip64/app.nro")
            info.compress_type = zipfile.ZIP_DEFLATED
            with zf.open(info, "w", force_zip64=True) as member_out:
                member_out.write(multi_chunk_nro)
        self.assertIn(b"PK\x06\x06", buf.getvalue())
        self.assertIn(b"PK\x06\x07", buf.getvalue())
        self.assert_valid_parity(buf.getvalue(), "switch/zip64/app.nro", multi_chunk_nro)

        # 4. Streaming Deflate with bit-3 data descriptor
        streaming_zip = build_streaming_data_descriptor_zip("switch/stream.nro", small_nro)
        self.assert_valid_parity(streaming_zip, "switch/stream.nro", small_nro)

        # A UTF-8 filename outside CP437 with a Unicode comment preserves the member name.
        info = zipfile.ZipInfo("switch/雪.nro")
        info.comment = b"Release notes"
        comment = "Édition".encode("utf-8")
        info.extra = struct.pack("<HHBI", 0x6375, len(comment) + 5, 1,
                                 zlib.crc32(info.comment)) + comment
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w") as zf:
            zf.writestr(info, small_nro)
        with zipfile.ZipFile(io.BytesIO(buf.getvalue()), "r") as zf_in:
            self.assertTrue(zf_in.getinfo("switch/雪.nro").flag_bits & 0x800)
        self.assert_valid_parity(buf.getvalue(), "switch/雪.nro", small_nro)

    def test_rejected_policy_and_corrupt_archives_parity(self) -> None:
        nro = make_switch2_nro("1.0.0")

        # 1. Extra resource file (Contract 2 payload)
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("switch/app.nro", nro)
            zf.writestr("switch/assets/data.pak", b"resource")
        self.assert_both_reject(buf.getvalue(), "switch/app.nro")

        # 2. Disguised documentation prefix ("readme_extra.bin")
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_STORED) as zf:
            zf.writestr("readme_extra.bin", b"sneaky")
            zf.writestr("switch/app.nro", nro)
        self.assert_both_reject(buf.getvalue(), "switch/app.nro")

        # 3. Case-insensitive duplicate path
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_STORED) as zf:
            zf.writestr("switch/app.nro", nro)
            zf.writestr("switch/APP.NRO", nro)
        self.assert_both_reject(buf.getvalue(), "switch/app.nro")

        # 4. Unix symlink entry
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_STORED) as zf:
            sym = zipfile.ZipInfo("switch/app.nro")
            sym.create_system = 3
            sym.external_attr = 0o120777 << 16
            zf.writestr(sym, b"../kaihen/bootstrap.bin")
        self.assert_both_reject(buf.getvalue(), "switch/app.nro")

        # 5. Path traversal & BZIP2 unsupported compression method
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_STORED) as zf:
            zf.writestr("../evil.nro", nro)
        self.assert_both_reject(buf.getvalue(), "../evil.nro")

        buf = io.BytesIO()
        try:
            with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_BZIP2) as zf:
                zf.writestr("switch/app.nro", nro)
        except RuntimeError:
            buf = None
        if buf is not None:
            # C++ Contract 1 strictly rejects BZIP2 (method 12); verify C++ rejects cleanly
            with tempfile.TemporaryDirectory(prefix="kai-zip-bz2-") as tmp:
                zpath = Path(tmp) / "bz2.zip"
                zpath.write_bytes(buf.getvalue())
                for binary in self.active_bins():
                    out = Path(tmp) / "out.nro"
                    proc = subprocess.run([binary, "--extract-zip", zpath, out, "switch/app.nro"],
                                          capture_output=True, text=True, timeout=15)
                    self.assertEqual(proc.returncode, 1, msg=f"{binary} exit={proc.returncode} stderr={proc.stderr!r}")
                    self.assertTrue(proc.stderr.strip())
                    self.assertFalse(out.exists())

        # 6. Corrupted payload byte (CRC mismatch)
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_STORED) as zf:
            zf.writestr("switch/app.nro", nro)
        corrupted = bytearray(buf.getvalue())
        corrupted[60] ^= 0xFF
        self.assert_both_reject(bytes(corrupted), "switch/app.nro")

        # An Info-ZIP Unicode Path extra field cannot replace the stored member name.
        raw_name = "../app.nro"
        alias = "switch/Étude.nro"
        alias_bytes = alias.encode("utf-8")
        info = zipfile.ZipInfo(raw_name)
        info.extra = struct.pack("<HHBI", 0x7075, len(alias_bytes) + 5, 1,
                                 zlib.crc32(raw_name.encode("ascii"))) + alias_bytes
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w") as zf:
            zf.writestr(info, nro)
        self.assert_both_reject(buf.getvalue(), alias)

if __name__ == "__main__":
    unittest.main()
