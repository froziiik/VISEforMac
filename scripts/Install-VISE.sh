#!/usr/bin/env bash
# VISE - VI Script Extender 1-Step Linux / SteamOS / PengVIn Installer.
#
# Supports:
#   - Native Linux runners (PengVIn native ELF, xmem, Linux Vesper) via LD_PRELOAD
#   - Proton / Wine runners on Linux (PengVIn run.sh, Windows forks under Wine/Proton)
#
# Delegates file verification, SHA-256 checks, backups, rollback, and manifests
# to tools/vise-manage.py (or scripts/vise-manage.py in a source checkout).

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"

usage() {
    cat <<'USAGE'
VISE - VI Script Extender (Linux / SteamOS / PengVIn Installer)

Usage:
  ./Install-VISE.sh                              Interactive menu (TTY) or auto-detect install
  ./Install-VISE.sh <runner_dir>                 Install / update VISE into <runner_dir>
  ./Install-VISE.sh --install [runner_dir]       Install / update VISE (auto-detects runner if omitted)
  ./Install-VISE.sh --pengvin [runner_dir]       Print the LD_PRELOAD command and write run-with-vise.sh
  ./Install-VISE.sh --doctor <runner_dir>        Verify installation, profiles, plugins, and vise.log
  ./Install-VISE.sh --uninstall <runner_dir>     Cleanly remove VISE files (keeps runner, saves, edits)

Options:
  -t, --target <dir>              Target runner directory (PengVIn, xmem, Vesper, or Proton runner root)
      --game-dir <dir>            Alias for --target (PengVIn game directory)
      --runner-dir <dir>          Alias for --target (PengVIn runner directory)
  -b, --bundle <path>             VISE bundle directory, .tar.gz (native Linux), or .zip (Proton/Wine)
  -p, --platform <auto|linux|windows>
                                  Target runtime layout (default: auto)
      --dry-run                   Preview planned file changes without modifying disk
      --force-config              Regenerate vise.ini (backs up existing vise.ini first)
      --no-trainer                Skip copying plugins/vise-menu.asi (Proton/Wine bundles)
      --json                      Emit machine-readable JSON from vise-manage
  -h, --help                      Show this help message

Examples:
  # PengVIn (Proton / Wine with run.sh — use VISE-Runner-Bundle-*-windows-x64.zip):
  ./Install-VISE.sh --install ~/Games/PengVIn
  cd ~/Games/PengVIn && ./run.sh play 'WINEDLLOVERRIDES=mmdevapi=b;d3dcompiler_47=n,b;xinput1_4=n,b;winemenubuilder.exe=d'

  # PengVIn / xmem (Native Linux ELF — use VISE-Linux-Runner-Bundle-*-linux-x64.tar.gz):
  ./Install-VISE.sh --install /opt/pengvin
  cd /opt/pengvin && ./run-with-vise.sh
  cd /opt/pengvin && LD_PRELOAD="$PWD/libvise_core.so" ./pengvin
  # Do not import libvise_core.so or plugins/libvise-luau.so in the PengVIn
  # launcher plugin UI. That ABI is different and reports "Built for an old PengVIn".

Environment:
  PENGVIN_DIR                     Explicit PengVIn directory for automatic runner detection
  VISE_LINUX_RUNNERS_DIR          Extra search directory (or colon-separated list) for auto-detection
USAGE
}

die() {
    printf 'Error: %s\n' "$1" >&2
    exit "${2:-1}"
}

find_python3() {
    local candidate
    for candidate in python3 python; do
        if command -v "$candidate" >/dev/null 2>&1; then
            if "$candidate" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 8) else 1)' >/dev/null 2>&1; then
                printf '%s' "$candidate"
                return 0
            fi
        fi
    done
    return 1
}

MANAGE_PY=""
if [ -f "${SCRIPT_DIR}/tools/vise-manage.py" ]; then
    MANAGE_PY="${SCRIPT_DIR}/tools/vise-manage.py"
elif [ -f "${SCRIPT_DIR}/vise-manage.py" ]; then
    MANAGE_PY="${SCRIPT_DIR}/vise-manage.py"
else
    die "Could not locate vise-manage.py next to Install-VISE.sh (expected tools/vise-manage.py). Extract the entire archive and retry." 2
fi

PYTHON_BIN="$(find_python3 || true)"
if [ -z "$PYTHON_BIN" ]; then
    die "Python 3.8+ is required. Install python3 (e.g. 'sudo pacman -S python' / 'sudo apt install python3') and retry." 1
fi

DEFAULT_BUNDLE=""
BUNDLE_KIND=""
if [ -f "${SCRIPT_DIR}/libvise_core.so" ]; then
    DEFAULT_BUNDLE="$SCRIPT_DIR"
    BUNDLE_KIND="linux"
elif [ -f "${SCRIPT_DIR}/vise_core.dll" ] && [ -f "${SCRIPT_DIR}/xinput1_4.dll" ]; then
    DEFAULT_BUNDLE="$SCRIPT_DIR"
    BUNDLE_KIND="windows"
fi

ACTION=""
TARGET_DIR=""
BUNDLE_PATH=""
PLATFORM="auto"
DRY_RUN=0
FORCE_CONFIG=0
NO_TRAINER=0
JSON_OUT=0
HAS_CLI_ARGS=0

if [ "$#" -gt 0 ]; then
    HAS_CLI_ARGS=1
fi

while [ "$#" -gt 0 ]; do
    case "$1" in
        --install|-i)
            ACTION="install"
            shift
            if [ "$#" -gt 0 ] && [[ "$1" != -* ]] && [ -z "$TARGET_DIR" ]; then
                TARGET_DIR="$1"
                shift
            fi
            ;;
        --uninstall|-u)
            ACTION="uninstall"
            shift
            if [ "$#" -gt 0 ] && [[ "$1" != -* ]] && [ -z "$TARGET_DIR" ]; then
                TARGET_DIR="$1"
                shift
            fi
            ;;
        --doctor|-d)
            ACTION="doctor"
            shift
            if [ "$#" -gt 0 ] && [[ "$1" != -* ]] && [ -z "$TARGET_DIR" ]; then
                TARGET_DIR="$1"
                shift
            fi
            ;;
        --pengvin)
            ACTION="pengvin"
            shift
            if [ "$#" -gt 0 ] && [[ "$1" != -* ]] && [ -z "$TARGET_DIR" ]; then
                TARGET_DIR="$1"
                shift
            fi
            ;;
        --game-dir|--runner-dir)
            [ "$#" -ge 2 ] || die "Missing value for $1"
            TARGET_DIR="$2"
            shift 2
            ;;
        --game-dir=*|--runner-dir=*)
            TARGET_DIR="${1#*=}"
            shift
            ;;
        -t|--target)
            [ "$#" -ge 2 ] || die "Missing value for $1"
            TARGET_DIR="$2"
            shift 2
            ;;
        --target=*)
            TARGET_DIR="${1#*=}"
            shift
            ;;
        -b|--bundle)
            [ "$#" -ge 2 ] || die "Missing value for $1"
            BUNDLE_PATH="$2"
            shift 2
            ;;
        --bundle=*)
            BUNDLE_PATH="${1#*=}"
            shift
            ;;
        -p|--platform)
            [ "$#" -ge 2 ] || die "Missing value for $1"
            PLATFORM="$2"
            shift 2
            ;;
        --platform=*)
            PLATFORM="${1#*=}"
            shift
            ;;
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        --force-config)
            FORCE_CONFIG=1
            shift
            ;;
        --no-trainer)
            NO_TRAINER=1
            shift
            ;;
        --json)
            JSON_OUT=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            die "Unknown option: $1 (use --help for usage)"
            ;;
        *)
            if [ -z "$TARGET_DIR" ]; then
                TARGET_DIR="$1"
                if [ -z "$ACTION" ]; then
                    ACTION="install"
                fi
                shift
            else
                die "Unexpected positional argument: $1 (use --help for usage)"
            fi
            ;;
    esac
done

case "$PLATFORM" in
    auto|linux|windows)
        ;;
    *)
        die "Invalid --platform '$PLATFORM' (expected auto, linux, or windows)."
        ;;
esac

resolve_bundle_arg() {
    if [ -n "$BUNDLE_PATH" ]; then
        printf '%s' "$BUNDLE_PATH"
    elif [ -n "$DEFAULT_BUNDLE" ]; then
        printf '%s' "$DEFAULT_BUNDLE"
    else
        printf ''
    fi
}

# vise-manage.py only allowlists plugins/locales/README.txt on Windows, so the
# official *.json packs have to be copied here. A custom .json that is not in
# the bundle is never replaced or deleted.
sync_menu_locales() {
    local mode="$1"
    local target="$2"
    local bundle="$3"
    [ -n "$target" ] || return 0
    "$PYTHON_BIN" - "$mode" "$target" "$bundle" "$SCRIPT_DIR" "$DRY_RUN" "$JSON_OUT" <<'PY'
import os
import re
import sys
import tarfile
import zipfile
from pathlib import Path

mode, target_raw, bundle_raw, script_dir, dry_run, json_out = sys.argv[1:7]
dry_run = dry_run == "1"
json_out = json_out == "1"
SAFE_JSON = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}\.json\Z")
MAX_LOCALE_BYTES = 2 * 1024 * 1024


def accept_name(name: str) -> bool:
    return name == "README.txt" or SAFE_JSON.fullmatch(name) is not None


def locale_name_from_member(raw: str):
    norm = raw.replace("\\", "/").lstrip("/")
    parts = norm.split("/")
    if any(part in ("", ".", "..") for part in parts):
        return None
    for marker in ("plugins/locales/", "plugins/vise-menu/locales/"):
        idx = norm.find(marker)
        if idx < 0:
            continue
        if idx > 0 and norm[idx - 1] != "/":
            continue
        rest = norm[idx + len(marker):]
        if "/" in rest or not accept_name(rest):
            return None
        return rest, marker.startswith("plugins/locales/")
    return None


def add_payload(store, name, data, prefer_packaged):
    if not accept_name(name) or len(data) > MAX_LOCALE_BYTES:
        return
    current = store.get(name)
    if current is None or (prefer_packaged and not current[1]):
        store[name] = (data, prefer_packaged)


def from_directory(path: Path, store) -> None:
    if not path.is_dir():
        return
    packaged = path.name == "locales" and path.parent.name == "plugins"
    try:
        entries = sorted(path.iterdir(), key=lambda item: item.name)
    except OSError:
        return
    for entry in entries:
        try:
            if not entry.is_file() or entry.is_symlink():
                continue
            data = entry.read_bytes()
        except OSError:
            continue
        add_payload(store, entry.name, data, packaged)


def from_zip(path: Path, store) -> None:
    with zipfile.ZipFile(path) as archive:
        for info in archive.infolist():
            if info.is_dir():
                continue
            parsed = locale_name_from_member(info.filename)
            if parsed is None or info.file_size > MAX_LOCALE_BYTES:
                continue
            name, packaged = parsed
            with archive.open(info, "r") as handle:
                data = handle.read(MAX_LOCALE_BYTES + 1)
            add_payload(store, name, data, packaged)


def from_tar(path: Path, store) -> None:
    with tarfile.open(path, "r:*") as archive:
        for member in archive.getmembers():
            if not member.isfile():
                continue
            parsed = locale_name_from_member(member.name)
            if parsed is None or member.size > MAX_LOCALE_BYTES:
                continue
            name, packaged = parsed
            extracted = archive.extractfile(member)
            if extracted is None:
                continue
            data = extracted.read(MAX_LOCALE_BYTES + 1)
            add_payload(store, name, data, packaged)


def load_locales(bundle: str, script: str):
    store = {}
    if bundle:
        path = Path(bundle)
        if path.is_dir():
            from_directory(path / "plugins" / "locales", store)
            if not store:
                from_directory(path / "plugins" / "vise-menu" / "locales", store)
        elif path.is_file():
            low = path.name.lower()
            if low.endswith(".zip"):
                from_zip(path, store)
            elif low.endswith((".tar.gz", ".tgz", ".tar", ".tar.xz", ".tar.bz2")):
                from_tar(path, store)
        return {name: payload for name, (payload, _prefer) in store.items()}

    root = Path(script)
    from_directory(root / "plugins" / "locales", store)
    if not store:
        from_directory(root.parent / "plugins" / "vise-menu" / "locales", store)
    if not store:
        from_directory(root.parent / "plugins" / "locales", store)
    return {name: payload for name, (payload, _prefer) in store.items()}


def dest_for(target: Path, name: str) -> Path:
    dest_dir = (target / "plugins" / "locales").resolve()
    dest = (dest_dir / name).resolve()
    if dest.parent != dest_dir:
        raise SystemExit(f"Refusing locale path outside plugins/locales: {name}")
    return dest


def say(line: str) -> None:
    if not json_out:
        print(line)


try:
    locales = load_locales(bundle_raw, script_dir)
except (OSError, zipfile.BadZipFile, tarfile.TarError, ValueError) as exc:
    print(f"Error: could not read menu locale packs: {exc}", file=sys.stderr)
    sys.exit(1)

if not locales:
    sys.exit(0)

target = Path(target_raw)
if not target.is_dir():
    if dry_run and mode == "install":
        for name in sorted(locales):
            say(f"  would install plugins/locales/{name}")
        sys.exit(0)
    print(f"Error: locale target is not a directory: {target}", file=sys.stderr)
    sys.exit(1)

try:
    if mode == "install":
        for name in sorted(locales):
            dest = dest_for(target, name)
            if dest.is_symlink():
                raise SystemExit(f"Refusing to replace symlink: {dest}")
            if dest.is_file() and dest.read_bytes() == locales[name]:
                say(f"  locale unchanged plugins/locales/{name}")
                continue
            say(f"  {'would install' if dry_run else 'installed'} plugins/locales/{name}")
            if dry_run:
                continue
            dest.parent.mkdir(parents=True, exist_ok=True)
            tmp = dest.parent / (".vise-locale-" + name)
            if tmp.is_symlink() or tmp.parent.resolve() != dest.parent.resolve():
                raise SystemExit(f"Refusing locale temp path: {tmp}")
            try:
                with open(tmp, "wb") as handle:
                    handle.write(locales[name])
                os.replace(tmp, dest)
            finally:
                if tmp.exists():
                    try:
                        tmp.unlink()
                    except OSError:
                        pass
            try:
                os.chmod(dest, 0o644)
            except OSError:
                pass
    elif mode == "uninstall":
        removed_dir = False
        for name in sorted(locales):
            dest = dest_for(target, name)
            if dest.is_symlink() or not dest.is_file():
                continue
            current = dest.read_bytes()
            if current != locales[name]:
                say(f"  kept edited plugins/locales/{name}")
                continue
            say(f"  {'would remove' if dry_run else 'removed'} plugins/locales/{name}")
            if not dry_run:
                dest.unlink()
                removed_dir = True
        if removed_dir and not dry_run:
            locale_dir = target / "plugins" / "locales"
            try:
                locale_dir.rmdir()
            except OSError:
                pass
    else:
        raise SystemExit(f"Unknown locale sync mode: {mode}")
except OSError as exc:
    print(f"Error: menu locale sync failed: {exc}", file=sys.stderr)
    sys.exit(1)
PY
}

extract_installed_target() {
    local output_file="$1"
    "$PYTHON_BIN" -c '
import json, re, sys
text = open(sys.argv[1], encoding="utf-8", errors="replace").read()
target = ""
try:
    data = json.loads(text)
except json.JSONDecodeError:
    data = None
if isinstance(data, dict) and isinstance(data.get("target"), str):
    target = data["target"]
if not target:
    matches = re.findall(r"VISE install \([^)]*\) -> (.+)", text)
    if matches:
        target = matches[-1].strip()
sys.stdout.write(target)
' "$output_file"
}

resolve_runner_target() {
    local raw="$1"
    [ -n "$raw" ] || return 1
    "$PYTHON_BIN" -c '
import importlib.util, sys
spec = importlib.util.spec_from_file_location("vise_manage", sys.argv[1])
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
try:
    resolved, _requested, _redirected, _exes = mod.resolve_runner_dir(sys.argv[2])
except Exception as exc:
    print(exc, file=sys.stderr)
    sys.exit(1)
sys.stdout.write(str(resolved))
' "$MANAGE_PY" "$raw"
}

run_manage_capturing() {
    local out_file err_file status
    out_file="$(mktemp)"
    err_file="$(mktemp)"
    set +e
    "$@" >"$out_file" 2>"$err_file"
    status=$?
    set -e
    if [ -s "$err_file" ]; then
        cat -- "$err_file" >&2
    fi
    cat -- "$out_file"
    MANAGE_STDOUT_FILE="$out_file"
    rm -f -- "$err_file"
    return "$status"
}

# True for /, //, and Windows drive roots. Never scan these.
is_filesystem_root() {
    local dir="$1"
    case "$dir" in
        ""|/|//|.)
            return 0
            ;;
    esac
    local parent
    parent="$(dirname -- "$dir")"
    [ "$parent" = "$dir" ]
}

# Nearest PengVIn root at or above start. Generic run.sh files do not qualify.
pengvin_tree_root() {
    local start="$1"
    local probe parent base base_lc
    [ -n "$start" ] || return 1
    [ -d "$start" ] || return 1
    probe="$(cd -- "$start" && pwd -P)" || return 1
    while ! is_filesystem_root "$probe"; do
        base="$(basename -- "$probe")"
        base_lc="$(printf '%s' "$base" | tr '[:upper:]' '[:lower:]')"
        if [ -f "$probe/pengvin.toml" ] || [ -e "$probe/pengvin" ] || \
           [ -e "$probe/pengvin-linux" ] || [ -e "$probe/pengvin.exe" ]; then
            printf '%s' "$probe"
            return 0
        fi
        case "$base_lc" in
            pengvin*)
                printf '%s' "$probe"
                return 0
                ;;
        esac
        if [ -f "$probe/run.sh" ] && grep -q -i 'pengvin' "$probe/run.sh" 2>/dev/null; then
            printf '%s' "$probe"
            return 0
        fi
        parent="$(dirname -- "$probe")"
        [ "$parent" = "$probe" ] && return 1
        probe="$parent"
    done
    return 1
}

# Warn when libvise_core.so / libvise-luau.so was copied into PengVIn's manager folder.
warn_pengvin_mods_manager_drop() {
    local start="$1"
    local root path
    local -a hits=()
    root="$(pengvin_tree_root "$start" || true)"
    [ -n "$root" ] || return 0
    while IFS= read -r -d '' path; do
        case "$path" in
            */mods/*|*/mods|*/Mods/*|*/Mods)
                hits+=("$path")
                ;;
        esac
    done < <(find "$root" -maxdepth 6 -type f \
        \( -name 'libvise_core.so' -o -name 'libvise-luau.so' \) -print0 2>/dev/null || true)
    [ "${#hits[@]}" -gt 0 ] || return 0
    printf 'Warning: VISE libraries were found inside a PengVIn mods/ manager folder:\n' >&2
    for path in "${hits[@]}"; do
        printf '  %s\n' "$path" >&2
    done
    printf 'That folder uses PengVIn'\''s own plugin ABI. VISE does not load from mods/ or Mods/.\n' >&2
    printf 'Move the libraries out of the manager folder.\n' >&2
    printf 'Native ELF: place libvise_core.so beside the runner and launch with LD_PRELOAD:\n' >&2
    printf '  LD_PRELOAD="$PWD/libvise_core.so" ./pengvin\n' >&2
    printf '  or ./run-with-vise.sh\n' >&2
    printf 'Do not import libvise_core.so or plugins/libvise-luau.so in the PengVIn launcher plugin UI ("Built for an old PengVIn").\n' >&2
    printf 'Proton / Wine (PengVIn run.sh): install the Windows bundle beside the .exe and launch with:\n' >&2
    printf '  ./run.sh play '\''WINEDLLOVERRIDES=mmdevapi=b;d3dcompiler_47=n,b;xinput1_4=n,b;winemenubuilder.exe=d'\''\n' >&2
    return 0
}

windows_bundle_on_proton() {
    local target="$1"
    local dir="$target"
    local i
    local has_windows=0
    local has_proton=0
    [ -n "$target" ] || return 1
    [ -d "$target" ] || return 1
    if [ -f "$target/xinput1_4.dll" ] || [ -f "$target/vise_core.dll" ]; then
        has_windows=1
    fi
    for i in 1 2 3 4 5 6 7 8; do
        is_filesystem_root "$dir" && break
        if [ -f "$dir/run.sh" ] || [ -e "$dir/pengvin.exe" ] || [ -f "$dir/pengvin.toml" ]; then
            has_proton=1
        fi
        local parent
        parent="$(dirname -- "$dir")"
        [ "$parent" = "$dir" ] && break
        dir="$parent"
    done
    if [ "$has_windows" -eq 0 ] && [ "$has_proton" -eq 1 ]; then
        local dll
        dll="$(find "$target" -maxdepth 5 -type f \( -name 'xinput1_4.dll' -o -name 'vise_core.dll' \) -print 2>/dev/null | head -n 1 || true)"
        if [ -n "$dll" ]; then
            has_windows=1
        fi
    fi
    [ "$has_windows" -eq 1 ] && [ "$has_proton" -eq 1 ]
}

check_proton_winedlloverrides() {
    local target="$1"
    local overrides
    windows_bundle_on_proton "$target" || return 0
    overrides="${WINEDLLOVERRIDES-}"
    case "$overrides" in
        *xinput1_4=n,b*)
            printf 'Wine/Proton WINEDLLOVERRIDES includes xinput1_4=n,b.\n'
            ;;
        *)
            printf 'Warning: Windows VISE bundle on Proton/Wine is missing WINEDLLOVERRIDES="xinput1_4=n,b".\n' >&2
            printf 'Current WINEDLLOVERRIDES: %s\n' "${overrides:-<unset>}" >&2
            printf 'Launch PengVIn with Proton run.sh:\n' >&2
            printf '  ./run.sh play '\''WINEDLLOVERRIDES=mmdevapi=b;d3dcompiler_47=n,b;xinput1_4=n,b;winemenubuilder.exe=d'\''\n' >&2
            ;;
    esac
    return 0
}

check_libvise_core_executable() {
    local target="$1"
    local so="$target/libvise_core.so"
    [ -n "$target" ] || return 0
    [ -f "$so" ] || return 0
    if [ -L "$so" ]; then
        printf 'Warning: %s is a symlink. Keep a regular libvise_core.so beside the runner for LD_PRELOAD.\n' "$so" >&2
        return 0
    fi
    if [ -x "$so" ]; then
        printf 'libvise_core.so is executable.\n'
    else
        printf 'Warning: %s is not executable.\n' "$so" >&2
        printf 'Fix: chmod +x "%s"\n' "$so" >&2
        printf 'Native launch: LD_PRELOAD="$PWD/libvise_core.so" ./pengvin\n' >&2
    fi
    return 0
}

warn_overlay_disabled_with_vicehook() {
    local target="$1"
    local ini="$target/vise.ini"
    [ -n "$target" ] || return 0
    [ -f "$ini" ] || return 0
    "$PYTHON_BIN" - "$ini" "$target" <<'PY'
import sys
from pathlib import Path

ini_path, target_raw = sys.argv[1], sys.argv[2]
try:
    text = Path(ini_path).read_text(encoding="utf-8", errors="replace")
except OSError as exc:
    print(f"Warning: could not read vise.ini: {exc}", file=sys.stderr)
    sys.exit(0)

last = None
for raw_line in text.splitlines():
    line = raw_line.split("#", 1)[0].split(";", 1)[0].strip()
    if "=" not in line:
        continue
    key, _, value = line.partition("=")
    if key.strip().lower() != "enable_overlay":
        continue
    last = value.strip().strip("\"'").lower()

if last not in {"false", "0", "no", "off"}:
    sys.exit(0)

plugins = Path(target_raw) / "plugins"
if not plugins.is_dir():
    sys.exit(0)

found = []
try:
    entries = sorted(plugins.iterdir(), key=lambda item: item.name.lower())
except OSError:
    sys.exit(0)

for entry in entries:
    try:
        if entry.is_symlink() or not entry.is_file():
            continue
        if entry.parent.name == ".disabled":
            continue
    except OSError:
        continue
    name = entry.name.lower()
    hit = "vicehook" in name or "kerosene" in name
    if not hit:
        try:
            size = entry.stat().st_size
        except OSError:
            continue
        if size > 8 * 1024 * 1024:
            continue
        try:
            blob = entry.read_bytes()
        except OSError:
            continue
        hit = b"ViceHook" in blob
    if hit:
        found.append(entry)

if not found:
    sys.exit(0)

print(
    "Warning: vise.ini has enable_overlay = false but ViceHook plugins are present.",
    file=sys.stderr,
)
for entry in found:
    print(f"  {entry}", file=sys.stderr)
print(
    "Set enable_overlay = true in vise.ini so ViceHook plugins (such as Kerosene) can render.",
    file=sys.stderr,
)
PY
    return 0
}

linux_install_checks() {
    local target="$1"
    [ -n "$target" ] || return 0
    [ -d "$target" ] || return 0
    warn_pengvin_mods_manager_drop "$target"
    check_proton_winedlloverrides "$target"
    check_libvise_core_executable "$target"
    warn_overlay_disabled_with_vicehook "$target"
    return 0
}

run_install() {
    local target="$1"
    local effective_bundle
    effective_bundle="$(resolve_bundle_arg)"
    linux_install_checks "$target"

    local cmd=("$PYTHON_BIN" "$MANAGE_PY" install --platform "$PLATFORM")
    if [ -n "$target" ]; then
        cmd+=(--target "$target")
    fi
    if [ -n "$effective_bundle" ]; then
        cmd+=(--bundle "$effective_bundle")
    fi
    if [ "$DRY_RUN" -eq 1 ]; then
        cmd+=(--dry-run)
    fi
    if [ "$FORCE_CONFIG" -eq 1 ]; then
        cmd+=(--force-config)
    fi
    if [ "$NO_TRAINER" -eq 1 ]; then
        cmd+=(--no-trainer)
    fi
    if [ "$JSON_OUT" -eq 1 ]; then
        cmd+=(--json)
    fi

    local status out_file resolved
    MANAGE_STDOUT_FILE=""
    set +e
    run_manage_capturing "${cmd[@]}"
    status=$?
    set -e
    out_file="$MANAGE_STDOUT_FILE"
    if [ "$status" -ne 0 ]; then
        rm -f -- "$out_file"
        return "$status"
    fi
    resolved=""
    if [ -n "$out_file" ] && [ -f "$out_file" ]; then
        resolved="$(extract_installed_target "$out_file" || true)"
    fi
    rm -f -- "$out_file"
    if [ -z "$resolved" ] && [ -n "$target" ]; then
        resolved="$(resolve_runner_target "$target" || true)"
    fi
    if [ -n "$resolved" ]; then
        sync_menu_locales install "$resolved" "$effective_bundle"
        if [ "$resolved" != "$target" ]; then
            linux_install_checks "$resolved"
        fi
    fi
}

run_doctor() {
    local target="$1"
    [ -n "$target" ] || die "Specify a runner directory for --doctor (e.g. ./Install-VISE.sh --doctor ~/Games/PengVIn)."

    linux_install_checks "$target"

    local cmd=("$PYTHON_BIN" "$MANAGE_PY" doctor --target "$target" --platform "$PLATFORM")
    if [ "$JSON_OUT" -eq 1 ]; then
        cmd+=(--json)
    fi
    "${cmd[@]}"
}

run_pengvin() {
    local target="$1"
    local cmd=("$PYTHON_BIN" "$MANAGE_PY" pengvin)
    if [ -n "$target" ]; then
        cmd+=(--target "$target")
    fi
    if [ "$DRY_RUN" -eq 1 ]; then
        cmd+=(--dry-run)
    fi
    if [ "$JSON_OUT" -eq 1 ]; then
        cmd+=(--json)
    fi
    "${cmd[@]}"
}

run_uninstall() {
    local target="$1"
    [ -n "$target" ] || die "Specify a runner directory for --uninstall (e.g. ./Install-VISE.sh --uninstall ~/Games/PengVIn)."

    local resolved effective_bundle
    resolved="$(resolve_runner_target "$target" || true)"
    if [ -z "$resolved" ]; then
        resolved="$target"
    fi
    effective_bundle="$(resolve_bundle_arg)"

    local cmd=("$PYTHON_BIN" "$MANAGE_PY" uninstall --target "$target")
    if [ "$DRY_RUN" -eq 1 ]; then
        cmd+=(--dry-run)
    fi
    if [ "$JSON_OUT" -eq 1 ]; then
        cmd+=(--json)
    fi

    local status
    MANAGE_STDOUT_FILE=""
    set +e
    run_manage_capturing "${cmd[@]}"
    status=$?
    set -e
    rm -f -- "$MANAGE_STDOUT_FILE"
    if [ "$status" -ne 0 ]; then
        return "$status"
    fi
    sync_menu_locales uninstall "$resolved" "$effective_bundle"
}

strip_path_quotes() {
    local raw="$1"
    # Trim leading/trailing whitespace and matching single/double quotes (drag-and-drop friendly).
    raw="${raw#"${raw%%[![:space:]]*}"}"
    raw="${raw%"${raw##*[![:space:]]}"}"
    if [ "${#raw}" -ge 2 ]; then
        if { [ "${raw:0:1}" = '"' ] && [ "${raw: -1}" = '"' ]; } || \
           { [ "${raw:0:1}" = "'" ] && [ "${raw: -1}" = "'" ]; }; then
            raw="${raw:1:${#raw}-2}"
        fi
    fi
    # Expand leading ~/
    if [[ "$raw" == "~/"* ]]; then
        raw="${HOME}/${raw#~/}"
    elif [ "$raw" = "~" ]; then
        raw="$HOME"
    fi
    printf '%s' "$raw"
}

interactive_menu() {
    local bundle_label="auto-discover (checkout / --bundle)"
    if [ "$BUNDLE_KIND" = "linux" ]; then
        bundle_label="Native Linux LD_PRELOAD bundle (${DEFAULT_BUNDLE})"
    elif [ "$BUNDLE_KIND" = "windows" ]; then
        bundle_label="Windows / Proton / Wine bundle (${DEFAULT_BUNDLE})"
    fi

    printf '\n'
    printf '======================================================================\n'
    printf '  VISE - VI Script Extender (Linux / SteamOS / PengVIn Installer)\n'
    printf '======================================================================\n'
    printf '  Bundle : %s\n' "$bundle_label"
    printf '  Guide  : https://letilav0.github.io/VISE/\n\n'
    printf '  [1] Install / Update VISE   (PengVIn, xmem, Linux Vesper, Proton/Wine)\n'
    printf '  [2] Run Diagnostics         (vise-manage doctor)\n'
    printf '  [3] Uninstall VISE          (clean removal; keeps runner & saves)\n'
    printf '  [Q] Quit\n\n'

    local choice=""
    printf '  Select an option [1/2/3/Q]: '
    IFS= read -r choice || return 0
    case "$choice" in
        1)
            local raw_target=""
            printf '\n  Enter runner folder (e.g. ~/Games/PengVIn or /opt/xmem),\n'
            printf '  or press Enter to auto-detect: '
            IFS= read -r raw_target || return 0
            raw_target="$(strip_path_quotes "$raw_target")"
            run_install "$raw_target"
            ;;
        2)
            local raw_target=""
            printf '\n  Enter runner folder to diagnose: '
            IFS= read -r raw_target || return 0
            raw_target="$(strip_path_quotes "$raw_target")"
            run_doctor "$raw_target"
            ;;
        3)
            local raw_target=""
            printf '\n  Enter runner folder to uninstall VISE from: '
            IFS= read -r raw_target || return 0
            raw_target="$(strip_path_quotes "$raw_target")"
            run_uninstall "$raw_target"
            ;;
        q|Q|"")
            printf '  Bye.\n'
            return 0
            ;;
        *)
            die "Unrecognized selection '$choice'."
            ;;
    esac
}

if [ "$HAS_CLI_ARGS" -eq 0 ] && [ -t 0 ] && [ -t 1 ]; then
    interactive_menu
    exit $?
fi

if [ -z "$ACTION" ]; then
    ACTION="install"
fi

case "$ACTION" in
    install)
        run_install "$TARGET_DIR"
        ;;
    doctor)
        run_doctor "$TARGET_DIR"
        ;;
    uninstall)
        run_uninstall "$TARGET_DIR"
        ;;
    pengvin)
        run_pengvin "$TARGET_DIR"
        ;;
    *)
        die "Unsupported action '$ACTION'."
        ;;
esac
