#!/usr/bin/env bash
# Install ESP-IDF for the ESP32 Plane Radar project inside a CoderFlow task
# container (Debian, no sudo, code-server). Safe to re-run: every step is
# skipped when already done. See RUNBOOK.md in this folder.
#
#   bash docs/esp32-plane-radar/container/setup-esp-idf.sh            # install + verify
#   bash docs/esp32-plane-radar/container/setup-esp-idf.sh --no-verify
#
# Overrides (environment variables): IDF_VERSION, IDF_TARGET, EIM_VERSION.
# The install location is fixed at ~/.espressif: EIM writes its tools and
# activation scripts there even when given another path.

set -eo pipefail

IDF_VERSION="${IDF_VERSION:-v5.5.2}"     # Waveshare 4.3B examples require v5.5.2
IDF_TARGET="${IDF_TARGET:-esp32s3}"
EIM_VERSION="${EIM_VERSION:-v0.23.0}"    # ESP-IDF Installation Manager (CLI)
ESP_BASE="$HOME/.espressif"
VERIFY=1; [ "${1:-}" = "--no-verify" ] && VERIFY=0

ACTIVATE="$ESP_BASE/tools/activate_idf_${IDF_VERSION}.sh"
IDF_DIR="$ESP_BASE/${IDF_VERSION}/esp-idf"
EIM_BIN="$HOME/.local/bin/eim"
CS_SETTINGS="$HOME/.local/share/code-server/User/settings.json"

say()  { printf '\n\033[1;32m==> %s\033[0m\n' "$*"; }
warn() { printf '\033[1;33mWARN: %s\033[0m\n' "$*"; }
die()  { printf '\033[1;31mERROR: %s\033[0m\n' "$*"; exit 1; }
activate() { set +u; # shellcheck disable=SC1090
  source "$ACTIVATE" >/dev/null 2>&1; }

# 1. Prerequisites the container must already have (no sudo here) ------------
say "Checking prerequisites"
for c in git curl unzip python3; do command -v "$c" >/dev/null || die "$c is missing and cannot be installed without sudo"; done
python3 -c "import venv, ensurepip" 2>/dev/null || die "python3 venv/ensurepip missing"
case "$(uname -m)" in
  aarch64|arm64) EIM_ARCH=linux-aarch64 ;;
  x86_64|amd64)  EIM_ARCH=linux-x64 ;;
  *) die "unsupported CPU $(uname -m)" ;;
esac
echo "ok: $(uname -m), $(python3 --version), $(df -h "$HOME" | awk 'NR==2{print $4" free"}')"

# 2. ESP-IDF Installation Manager CLI ----------------------------------------
if [ -x "$EIM_BIN" ] && "$EIM_BIN" --version 2>/dev/null | grep -q "${EIM_VERSION#v}"; then
  say "EIM ${EIM_VERSION} already present"
else
  say "Downloading EIM ${EIM_VERSION} (${EIM_ARCH})"
  tmp="$(mktemp -d)"
  curl -fsSL -o "$tmp/eim.zip" "https://github.com/espressif/idf-im-ui/releases/download/${EIM_VERSION}/eim-cli-${EIM_ARCH}.zip"
  unzip -q -o "$tmp/eim.zip" -d "$tmp"
  mkdir -p "$(dirname "$EIM_BIN")"; install -m 0755 "$tmp/eim" "$EIM_BIN"; rm -rf "$tmp"
  "$EIM_BIN" --version
fi

# 3. ESP-IDF itself ------------------------------------------------------------
if [ -f "$ACTIVATE" ] && [ -d "$IDF_DIR" ]; then
  say "ESP-IDF ${IDF_VERSION} already installed in ${IDF_DIR}"
else
  say "Installing ESP-IDF ${IDF_VERSION} for ${IDF_TARGET} (about 4 to 10 minutes)"
  # --skip-prerequisites-check: the container lacks flex/bison/gperf/ccache/dfu-util
  # and has no sudo. None are needed for CMake builds; cmake and ninja are
  # handled in step 4.
  # Run from a temp dir: eim writes eim_config.toml into the current directory.
  ( cd "$(mktemp -d)" && "$EIM_BIN" install -i "$IDF_VERSION" -t "$IDF_TARGET" -p "$ESP_BASE" \
      --esp-idf-json-path "$ESP_BASE/tools" \
      -n true --skip-prerequisites-check true --do-not-track true --cleanup true \
      --log-file /tmp/eim-install.log \
  ) || die "eim install failed; see /tmp/eim-install.log"
  # A "Downloading required components failed" warning at the end is harmless:
  # components download on first build.
fi
[ -f "$ACTIVATE" ] || die "activation script not found: $ACTIVATE"

# 4. cmake + ninja. EIM does not reliably install cmake, and its activation
#    script never adds cmake to PATH; ESP-IDF ships no ninja for linux-arm64.
#    Both get linked/installed into ESP-IDF's Python venv, which IS on PATH.
activate
VENV_BIN="$IDF_PYTHON_ENV_PATH/bin"
[ -d "$VENV_BIN" ] || die "ESP-IDF Python environment not found"
if ! command -v cmake >/dev/null; then
  say "Installing Espressif's cmake"
  python "$IDF_PATH/tools/idf_tools.py" install cmake >/tmp/esp-cmake.log 2>&1 || warn "idf_tools could not install cmake (see /tmp/esp-cmake.log)"
  # idf_tools.py puts it under $IDF_TOOLS_PATH/tools/cmake/<ver>/bin; EIM under tools/cmake
  cm="$(find "$ESP_BASE/tools" -maxdepth 4 -type d -path '*cmake/*/bin' 2>/dev/null | sort -V | tail -1 || true)"
  if [ -n "$cm" ]; then
    for b in cmake ctest cpack; do [ -x "$cm/$b" ] && ln -sf "$cm/$b" "$VENV_BIN/$b"; done
  else
    warn "falling back to the cmake wheel from PyPI"; python -m pip install -q "cmake>=3.24,<3.31"
  fi
  command -v cmake >/dev/null || die "cmake still missing"
fi
say "cmake present: $(cmake --version | head -1)"
if ! command -v ninja >/dev/null; then
  say "Installing ninja into the ESP-IDF Python environment"
  python -m pip install -q ninja
  command -v ninja >/dev/null || die "ninja install failed"
fi
say "ninja present: $(ninja --version)"
idf.py --version | grep -q "${IDF_VERSION#v}" || die "idf.py does not report ${IDF_VERSION}"

# 5. code-server: point the ESP-IDF extension at this install -------------------
if [ -d "$(dirname "$CS_SETTINGS")" ]; then
  say "Configuring code-server settings (idf.currentSetup)"
  python3 - "$CS_SETTINGS" "$IDF_DIR" <<'PY'
import json, os, sys
path, idf = sys.argv[1], sys.argv[2]
try:
    data = json.load(open(path)) if os.path.exists(path) else {}
except json.JSONDecodeError:
    sys.exit("settings.json is not plain JSON (comments?); add idf.currentSetup by hand")
data["idf.currentSetup"] = idf
data.setdefault("idf.flashType", "UART")
json.dump(data, open(path, "w"), indent=2)
print("idf.currentSetup =", idf)
PY
  if command -v code-server >/dev/null && ! code-server --list-extensions 2>/dev/null | grep -qi '^espressif.esp-idf-extension$'; then
    code-server --install-extension espressif.esp-idf-extension >/dev/null 2>&1 \
      && echo "installed ESP-IDF extension" || warn "could not install the ESP-IDF extension in code-server"
  fi
else
  warn "code-server settings folder not found; skipped editor configuration"
fi

# 6. Shell helper -------------------------------------------------------------
if ! grep -q "get_idf" "$HOME/.bashrc" 2>/dev/null; then
  printf '\n# ESP-IDF (ESP32 Plane Radar)\nalias get_idf=%q\n' "source $ACTIVATE" >> "$HOME/.bashrc"
  say "Added 'get_idf' alias to ~/.bashrc"
fi

# 7. Verify with a real build -------------------------------------------------
if [ "$VERIFY" = 1 ]; then
  say "Verifying: building hello_world for ${IDF_TARGET}"
  work="$(mktemp -d)"; cp -r "$IDF_PATH/examples/get-started/hello_world" "$work/"
  ( cd "$work/hello_world" && idf.py set-target "$IDF_TARGET" >/tmp/esp-verify.log 2>&1 && idf.py build >>/tmp/esp-verify.log 2>&1 ) \
    || die "hello_world build failed; see /tmp/esp-verify.log"
  ls -la "$work/hello_world/build/hello_world.bin"; rm -rf "$work"
fi

say "Done. ESP-IDF $(idf.py --version | awk '{print $2}') for ${IDF_TARGET}."
echo "In a new terminal run:  get_idf   (or: source $ACTIVATE)"
echo "In code-server: Developer: Reload Window, then open an ESP-IDF project folder."
