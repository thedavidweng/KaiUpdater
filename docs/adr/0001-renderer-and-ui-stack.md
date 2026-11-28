# ADR 0001: Native Renderer & UI Stack (`libounce` Linear `Framebuffer` + `switch-freetype`)

- **Status:** Accepted
- **Date:** 2026-11-27

## Context

KaiUpdater presents a controller-native homebrew updater UI styled after Horizon System Settings and shared with `KaiLocale` (Basic Black / Basic White color sets, settings sidebar, ruled list with a rounded focus frame, centered dialogs, round button-glyph footer hints): an application list with embedded 256×256 `.nro` icons, update status labels, release notes dialog, progress indicator, and confirmation dialogs.

Evaluated Switch 2 rendering paths against `libounce` (`20261127-1`) and `devkitpro/devkita64:20260219`:
1. **`libounce` linear `Framebuffer` + `switch-freetype` + `pl:u` shared fonts + `switch-libjpeg-turbo`** (proven in `KaiLocale`).
2. **`SDL2` + `SDL2_ttf` over `OunceVK` (`EGL`/`GLESv2`)** (adds ~114 MiB `ouncevk` package / ~30 MB+ static Mesa Zink/NVK/Rust runtime).
3. **Direct `OunceVK` Vulkan 1.4** (`ounce-hbmenu` pattern, requires SPIR-V shaders and swapchain boilerplate).

## Decision

Adopt **`libounce` native linear `Framebuffer` (`PIXEL_FORMAT_RGBA_8888`, double-buffered) + `switch-freetype` (`2.13.3-1`, FTL) + `pl:u` shared fonts + bundled OFL-1.1 Noto fallbacks + `switch-libjpeg-turbo` (`2.1.2-2`)** for embedded NRO icon decoding.

## Consequences

- Minimal binary footprint (~2–3 MB vs 30+ MB with `OunceVK`), zero GPU driver/shader surface, instant compile/link, and near-zero idle power (redraw on dirty state or progress tick).
- Dock/undock resolution changes via `appletGetDefaultDisplayResolutionChangeEvent` must close and recreate the `Framebuffer` (`framebufferClose` -> `framebufferCreate` + `framebufferMakeLinear`).
- Core UI state (`UpdaterModel` / `AppShell`) remains 100% host-testable without graphics dependencies.
- **Revisit trigger:** Only revisit toward `SDL2`/`OunceVK` if physical-console testing finds unacceptable CPU frame conversion latency at 4K docked output that dirty-rect or 1080p presentation cannot resolve.
