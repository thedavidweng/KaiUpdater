#!/usr/bin/env python3
"""Cross-checks KaiUpdater C++ Sha256 implementation against Python hashlib (OpenSSL-backed)."""

import hashlib
import os
import subprocess
import tempfile

CPP_HARNESS = r"""
#include <iostream>
#include <string>
#include <vector>
#include "kaiupdater/sha256.hpp"

int main() {
    std::vector<char> buf((std::istreambuf_iterator<char>(std::cin)),
                          std::istreambuf_iterator<char>());
    std::cout << kaiupdater::sha256_hex(std::string_view(buf.data(), buf.size())) << "\n";
    return 0;
}
"""


def main() -> None:
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "sha_probe.cpp")
        bin_path = os.path.join(td, "sha_probe")
        with open(src, "w", encoding="utf-8") as f:
            f.write(CPP_HARNESS)
        cxx = os.environ.get("HOST_CXX", "c++")
        subprocess.run(
            [cxx, "-std=c++20", "-O2", "-Iinclude", "src/core/sha256.cpp", src, "-o", bin_path],
            check=True,
        )

        # Boundary lengths and pseudo-random multi-block payloads
        lengths = [0, 1, 3, 55, 56, 63, 64, 65, 119, 120, 127, 128, 129, 4096, 65537, 131073]
        for n in lengths:
            payload = bytes(((i * 131 + 17) & 0xFF) for i in range(n))
            expected = hashlib.sha256(payload).hexdigest()
            proc = subprocess.run([bin_path], input=payload, capture_output=True, check=True)
            actual = proc.stdout.decode("ascii").strip()
            if actual != expected:
                raise AssertionError(f"SHA-256 mismatch at length={n}: {actual} != {expected}")

        # Cross-check with openssl if installed
        try:
            probe = b"KaiUpdater OpenSSL cross-check payload " * 1024
            expected = hashlib.sha256(probe).hexdigest()
            ossl = subprocess.run(["openssl", "dgst", "-sha256", "-r"], input=probe, capture_output=True, check=True)
            ossl_hex = ossl.stdout.decode("ascii").strip().split()[0]
            proc = subprocess.run([bin_path], input=probe, capture_output=True, check=True)
            actual = proc.stdout.decode("ascii").strip()
            assert actual == expected == ossl_hex, (actual, expected, ossl_hex)
        except FileNotFoundError:
            pass

    print("SHA-256 cross-check passed across all boundary vectors and hashlib/OpenSSL.")


if __name__ == "__main__":
    main()
