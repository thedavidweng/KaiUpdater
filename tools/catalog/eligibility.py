"""Eligibility and path rules shared by the catalog and custom repositories.

Path normalization mirrors `normalize_sdmc_relative_path` in
`src/core/repo_config.cpp`. Protected destinations mirror `is_protected_path`.
Authorized NRO targets follow the official hbmenu convention: `switch/<file>.nro`
or one subdirectory, `switch/<appdir>/<file>.nro`.
"""

from __future__ import annotations

PROTECTED_REPO_SLUGS = frozenset({
    "ouncebrew/kaihen",
    "ouncebrew/ounce-hbmenu",
    "ouncebrew/ounce-hbloader",
    "thedavidweng/kaiupdater",
})

_PROTECTED_PREFIXES = (
    "kaihen",
    "atmosphere",
    "bootloader",
    "hbmenu.nro",
    "switch/hbmenu.nro",
    "switch/kaiupdater/kaiupdater.nro",
    "config/kaiupdater",
)

_PROTECTED_NAME_TOKENS = (
    "hbmenu.nro",
    "hbloader",
    "bootstrap.bin",
    "payload.bin",
    "ftpd-plugin",
)

_PLUGIN_OR_MODULE_SUFFIXES = (
    ".nso",
    ".kip",
    ".ovl",
    ".so",
    ".a",
)


def _lower_ascii(value: str) -> str:
    return value.lower()


def normalize_sd_rel_path(raw_path: str) -> str | None:
    """Strip optional `sdmc:` or a leading slash and reject unsafe paths.

    Returns the SD-relative path, or `None` when the input uses another URI
    scheme, a backslash, a control character, or an empty / `.` / `..` segment
    that cannot be reduced. `.` segments are dropped, matching the C++ helper.
    An SD root (`sdmc:/` or `/`) normalizes to an empty string.
    """
    if not isinstance(raw_path, str):
        return None
    raw = raw_path.strip()
    if not raw:
        return None
    for ch in raw:
        if ch == "\\" or ord(ch) < 0x20 or ord(ch) == 0x7F:
            return None

    colon = raw.find(":")
    if colon != -1:
        scheme = raw[:colon].lower()
        if scheme != "sdmc":
            return None
        raw = raw[colon + 1:]

    while raw.startswith("/"):
        raw = raw[1:]
    if not raw:
        return ""

    segments: list[str] = []
    for seg in raw.split("/"):
        if seg == "..":
            return None
        if seg == "" or seg == ".":
            continue
        segments.append(seg)
    return "/".join(segments)


def _has_prefix(lower: str, prefix: str) -> bool:
    return lower == prefix or (len(lower) > len(prefix) and lower.startswith(prefix + "/"))


def is_protected_sd_path(
    raw_or_rel_path: str,
    self_nro_rel: str = "switch/kaiupdater/kaiupdater.nro",
) -> bool:
    """True for Protected Paths and for inputs that fail SD normalization.

    Non-sdmc schemes, traversal, and the SD root are denied, matching
    `is_protected_path`. Prefix checks are case-insensitive.
    """
    rel = normalize_sd_rel_path(raw_or_rel_path)
    if rel is None:
        return True
    lower = _lower_ascii(rel)
    if not lower:
        return True
    for prefix in _PROTECTED_PREFIXES:
        if _has_prefix(lower, prefix):
            return True
    self_rel = normalize_sd_rel_path(self_nro_rel)
    if self_rel is None:
        self_rel = self_nro_rel.strip()
    if self_rel and lower == _lower_ascii(self_rel):
        return True
    return False


def is_authorized_nro_target(raw_or_rel_path: str) -> bool:
    """True only for a non-protected `switch/*.nro` or `switch/<dir>/*.nro` path.

    The suffix is matched case-insensitively and the canonical spelling is
    `.nro`. Deeper than one subdirectory is not an hbmenu target.
    """
    rel = normalize_sd_rel_path(raw_or_rel_path)
    if not rel or is_protected_sd_path(rel):
        return False
    parts = rel.split("/")
    if len(parts) not in (2, 3) or parts[0] != "switch":
        return False
    if any(part in (".", "..", "") for part in parts):
        return False
    filename = parts[-1]
    if not filename.lower().endswith(".nro"):
        return False
    if not filename.endswith(".nro"):
        return False
    if len(parts) == 3 and parts[1].lower() == "hbmenu.nro":
        return False
    return True


def _contains_token(text: str, token: str) -> bool:
    return token in _lower_ascii(text)


def _filename(path: str) -> str:
    normalized = path.replace("\\", "/")
    return normalized.rsplit("/", 1)[-1]


def _is_protected_component_name(name: str) -> str | None:
    lower = _lower_ascii(name)
    if not lower:
        return None
    filename = _filename(lower)
    for token in _PROTECTED_NAME_TOKENS:
        if token in filename or filename == token:
            return token
    if filename.endswith("-plugin"):
        return filename
    for suffix in _PLUGIN_OR_MODULE_SUFFIXES:
        if filename.endswith(suffix):
            return suffix
    if filename.endswith(".nro") and "/kaihen/lib/" in f"/{lower}":
        return "kaihen/lib"
    if "/kaihen/plugins/" in f"/{lower}" or lower.startswith("kaihen/plugins/"):
        return "kaihen/plugins"
    if "/atmosphere/contents/" in f"/{lower}" or lower.startswith("atmosphere/contents/"):
        return "atmosphere/contents"
    return None


def _unsafe_member_path(member_path: str) -> str | None:
    if not isinstance(member_path, str) or not member_path:
        return "member_path is empty"
    if "\\" in member_path or member_path.startswith("/") or ":" in member_path:
        return "member_path is absolute or uses a separator or scheme"
    for ch in member_path:
        if ord(ch) < 0x20 or ord(ch) == 0x7F:
            return "member_path contains a control character"
    parts = member_path.split("/")
    if any(part in ("", ".", "..") for part in parts):
        return "member_path contains an empty, '.' or '..' segment"
    if not parts[-1].endswith(".nro"):
        return "member_path must end with .nro"
    reason = _is_protected_component_name(member_path)
    if reason is not None:
        return f"member_path names a protected component ({reason})"
    return None


def check_repo_and_asset_eligibility(
    repo_slug: str,
    asset_name: str = "",
    target_rel: str = "",
    member_path: str = "",
    platform: str = "switch2",
) -> tuple[bool, str]:
    """Reject protected repos, components, platforms, and destinations.

    Used for both reviewed catalog entries and custom user repositories.
    Empty optional path arguments are skipped. Returns `(True, "")` when
    every supplied field is eligible.
    """
    if not isinstance(repo_slug, str) or "/" not in repo_slug:
        return False, "repo_slug is not owner/repo"
    slug = repo_slug.strip()
    if _lower_ascii(slug) in PROTECTED_REPO_SLUGS:
        return False, f"protected repository {slug}"
    repo_reason = _is_protected_component_name(slug)
    if repo_reason is not None:
        return False, f"repository names a protected component ({repo_reason})"

    if platform != "switch2":
        return False, f"platform {platform!r} is not switch2"

    if asset_name:
        asset_reason = _is_protected_component_name(asset_name)
        if asset_reason is not None:
            return False, f"asset names a protected component ({asset_reason})"

    if target_rel:
        if not is_authorized_nro_target(target_rel):
            if is_protected_sd_path(target_rel):
                return False, f"target_rel is protected: {target_rel}"
            return False, f"target_rel is not an authorized switch NRO path: {target_rel}"
        target_reason = _is_protected_component_name(target_rel)
        if target_reason is not None:
            return False, f"target_rel names a protected component ({target_reason})"

    if member_path:
        member_error = _unsafe_member_path(member_path)
        if member_error is not None:
            return False, member_error

    return True, ""
