# Third-Party Notices and Research Attribution

KaiUpdater is independently authored under the MIT License ([`LICENSE`](LICENSE)).
It does not copy source code from GPL-licensed reference projects, nor does it
distribute proprietary Nintendo firmware, fonts, keys, or binaries.

---

## 1. Upstream Engineering & Research References (No Code Copied)

The following projects were audited for Switch 2 compatibility, ABI contracts,
lifecycle pitfalls, and UX conventions. Zero source code or assets were copied
from GPL-licensed repositories:

- **`ouncebrew` (`ounce-devkit`, `libounce`, `kaihen`, `ounce-hbmenu`, `ounce-hbloader`, `pacman`)**
  - URL: <https://github.com/ouncebrew>
  - Role: Official Switch 2 SDK (`OUN0`, `NACP`, `Framebuffer`, `pl`, `socket`, `nifm`, `ssl`),
    protected `kaiHEN` SD layout, and `hbmenu` interaction conventions.
- **`thedavidweng/kailocale`** (`ca08eea46fb46d5f7194af033f87f439597243cb`, MIT)
  - URL: <https://github.com/thedavidweng/kailocale>
  - Role: Engineering baseline for `Dockerfile`, `Makefile`, artifact auditing,
    release packaging, ADRs, physical-device acceptance gates, and the
    Horizon-styled Framebuffer UI (palette, layout, and drawing primitives).
- **`thedavidweng/wiliwili-plus`** (`0a3b1299c9a8c6abd227d17c031c542bf2a79a0d`, GPL-3.0)
  - Role: Reference for Switch 2 `socket`/`nifm` sleep-wake handling and DNS cache reset.
- **`NaGaa95/sphaira`** (`85249671daea22b01a769efaae88c10decd023b3`, GPL-3.0)
  - Role: Reference for Switch 2 `MOD0`/`OUN0` inspection and conditional ETag caching patterns.
- **`fortheusers/libget`** (`3afaee173d27cd1d11764d93e282aa59a7b36ca6`, GPL-3.0)
- **`fortheusers/hb-appstore`** (`61d7ccb679b2d2ad97a604e10f70f553a757fb36`, GPL-3.0)
- **`HamletDuFromage/aio-switch-updater`** (`3d38eaa8c60dbcd123838ef7d1e63a996a05a9a6`, GPL-3.0)
  - Role: Reference for package ownership, queue teardown ordering, and save/config preservation pitfalls.
- **`ouncebrew/hblist`** (Unlicense): Switch 2 homebrew discovery reference.
- **`Malev0/seedsow-fs-kaihen`** (no repository license identified): historical kaiHEN SD layout reference.
- **`ImranR98/Obtainium`** (GPL-3.0): custom source update UX reference.
- **`Homebrew/homebrew-cask`** (BSD-2-Clause): reviewed package registry governance reference.

---

## 2. Official Switch 2 SDK (`[ounce]`)

- **`libounce` (`20261127-1`)**: Licensed under the ISC License
  ([`LICENSES/libounce-ISC.txt`](LICENSES/libounce-ISC.txt), derived
  [`LICENSES/libnx-ISC.txt`](LICENSES/libnx-ISC.txt)), with bundled `mimalloc`
  under the MIT License ([`LICENSES/mimalloc-MIT.txt`](LICENSES/mimalloc-MIT.txt)).
- **`libkaihen` (`20261127.1-1`)**: Licensed under the ISC License
  ([`LICENSES/kaihen-ISC.txt`](LICENSES/kaihen-ISC.txt); read-only client headers `<kaihen.h>` / `kaihen/protocol.h` used for live runtime diagnostics; KaiUpdater never mutates kaiHEN).

`switch-libarchive` (`3.7.2-7`, BSD-2-Clause) is installed but not linked.
See the [ZIP dependency evaluation](docs/zip-dependency-evaluation.md) for the port's build and reader results.

---

## 3. Vendored Libraries

- **libzip (1.12.1)** uses the BSD 3-Clause License ([`LICENSES/libzip-BSD-3-Clause.txt`](LICENSES/libzip-BSD-3-Clause.txt)).
  KaiUpdater builds the pinned [upstream source release](https://libzip.org/download/libzip-1.12.1.tar.xz) and applies the local entry ceiling and strict consistency checks in `third_party/libzip-contract-limits.patch`.
- **`yyjson` (`0.12.0`)**: Licensed under the MIT License
  ([`LICENSES/yyjson-MIT.txt`](LICENSES/yyjson-MIT.txt)).
  Source: <https://github.com/ibireme/yyjson> (`third_party/yyjson/`).

---

## 4. Linked Permissive Portlibs (Statically Linked into `KaiUpdater.nro`)

### libcurl (`switch-curl` `7.69.1-5`)
- URL: <https://curl.se/>
- License: curl License (MIT/X-style permissive license, [`LICENSES/curl-LICENSE.txt`](LICENSES/curl-LICENSE.txt)).

### libjpeg-turbo (`switch-libjpeg-turbo` `2.1.2-2`)
- URL: <https://libjpeg-turbo.org/>
- License: IJG License + Modified 3-clause BSD License + zlib License
  ([`LICENSES/libjpeg-turbo-LICENSE.md`](LICENSES/libjpeg-turbo-LICENSE.md)).
- Required IJG acknowledgment:
  > This software is based in part on the work of the Independent JPEG Group.

### FreeType (`switch-freetype` `2.13.3-1`)
- URL: <https://www.freetype.org/>
- License: Dual-licensed under the **FreeType License (FTL)** or GNU GPLv2+.
  KaiUpdater elects the **FreeType License (FTL)** ([`LICENSES/FTL.TXT`](LICENSES/FTL.TXT)).
- Required FTL acknowledgment:
  > Portions of this software are copyright © 2024 The FreeType Project
  > (www.freetype.org). All rights reserved.

### HarfBuzz (`switch-harfbuzz` `10.0.1-1`)
- URL: <https://harfbuzz.github.io/>
- License: Old MIT permissive license ([`LICENSES/harfbuzz-Old-MIT.txt`](LICENSES/harfbuzz-Old-MIT.txt)).

### libpng (`switch-libpng` `1.6.48-1`)
- URL: <http://www.libpng.org/pub/png/libpng.html>
- License: libpng License ([`LICENSES/libpng-LICENSE.txt`](LICENSES/libpng-LICENSE.txt)).

### zlib (`switch-zlib` `1.3.1-1`)
- URL: <https://zlib.net/>
- License: zlib License ([`LICENSES/zlib-LICENSE.txt`](LICENSES/zlib-LICENSE.txt)).

### bzip2 (`switch-bzip2` `1.0.8-1`)
- URL: <https://sourceware.org/bzip2/>
- License: bzip2-1.0.6 BSD-style permissive license ([`LICENSES/bzip2-LICENSE.txt`](LICENSES/bzip2-LICENSE.txt)).

---

## 5. Bundled Fallback Fonts (SIL Open Font License 1.1)

No proprietary Nintendo font binaries are bundled in this repository or in `KaiUpdater.nro`.
At runtime on Switch 2 Horizon OS, `pl:u` shared system fonts supply CJK, Japanese, and Korean glyphs directly from the console, while the bundled SIL OFL-1.1 fonts serve Latin, Cyrillic, Thai, and fallback text:

- **[`assets/fonts/NotoSans-Regular.ttf`](assets/fonts/NotoSans-Regular.ttf)**
  - License: **SIL Open Font License, Version 1.1** ([`assets/fonts/OFL-1.1.txt`](assets/fonts/OFL-1.1.txt))
- **[`assets/fonts/NotoSansThai-Regular.ttf`](assets/fonts/NotoSansThai-Regular.ttf)**
  - License: **SIL Open Font License, Version 1.1** ([`assets/fonts/OFL-1.1.txt`](assets/fonts/OFL-1.1.txt))
