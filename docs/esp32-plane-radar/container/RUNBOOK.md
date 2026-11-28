# Runbook: ESP-IDF in a CoderFlow task container

Sets up ESP-IDF **v5.5.2** for the **ESP32-S3** (Waveshare ESP32-S3-Touch-LCD-4.3B-BOX)
inside the task container, including code-server's ESP-IDF extension. Every new
CoderFlow task starts from a fresh container, so run this whenever a task needs
to build ESP32 firmware.

Verified 27 Nov 2026 on the gj-eaasite container (Debian 12, aarch64, no sudo,
code-server 4.145 / VS Code 1.145, ESP-IDF extension 2.3.0): fresh install to a
passing build in **about 5 minutes**; re-runs take about 35 seconds.

## 1. Is it already installed?

```bash
test -f ~/.espressif/tools/activate_idf_v5.5.2.sh && echo installed || echo missing
```

## 2. Install (or repair) with one command

From the repo root (`/workspace/eaa-chapter-site`):

```bash
bash docs/esp32-plane-radar/container/setup-esp-idf.sh
```

Safe to re-run; finished steps are skipped. `--no-verify` skips the test build.
Run it in the foreground (it needs up to 10 minutes on a slow network).

What it does, in order:

1. Checks `git`, `curl`, `unzip`, `python3` with `venv` (all present in the image).
2. Downloads the **ESP-IDF Installation Manager CLI** (`eim` v0.23.0, from
   github.com/espressif/idf-im-ui releases) to `~/.local/bin/eim`.
3. `eim install -i v5.5.2 -t esp32s3 -n true --skip-prerequisites-check true --do-not-track true`.
   ESP-IDF lands in `~/.espressif/v5.5.2/esp-idf`, tools in `~/.espressif/tools`,
   and `~/.espressif/tools/eim_idf.json` records it for the VS Code extension.
4. Makes sure **cmake** (Espressif's 3.30.2) and **ninja** (PyPI wheel) are on PATH
   by placing them in ESP-IDF's Python venv `bin`, which the activation script
   always puts on PATH.
5. Sets code-server user settings: `idf.currentSetup` = the ESP-IDF folder,
   `idf.flashType` = `UART`. Installs the extension if it is missing.
6. Adds `alias get_idf='source ~/.espressif/tools/activate_idf_v5.5.2.sh'` to `~/.bashrc`.
7. Builds ESP-IDF's `hello_world` for esp32s3 as proof.

Success ends with `==> Done. ESP-IDF v5.5.2 for esp32s3.`

## 3. Use it

Terminal:

```bash
get_idf                      # or: source ~/.espressif/tools/activate_idf_v5.5.2.sh
cd <project> && idf.py set-target esp32s3 && idf.py build
```

code-server: run **Developer: Reload Window**, then open an ESP-IDF project
folder. If the extension asks, choose **Activate Anyway**, and pick **v5.5.2** in
**ESP-IDF: Select Current ESP-IDF Version**.

Optional acceptance check (Waveshare's own demo for this board, about 2 minutes):

```bash
get_idf
git clone -q --depth 1 --filter=blob:none --sparse https://github.com/waveshareteam/ESP32-S3-Touch-LCD-4.3B /tmp/ws43b
git -C /tmp/ws43b sparse-checkout set examples/ESP-IDF/08_lvgl_v8_demo
cd /tmp/ws43b/examples/ESP-IDF/08_lvgl_v8_demo && idf.py build
```

## 4. What the container cannot do

- **No USB.** The board is plugged into Gary's PC (COM5), not the container, so
  `idf.py flash` and `idf.py monitor` do not work here. Use the container to
  build and check code; flash from the PC (VS Code + ESP-IDF there), or download
  the `build/` binaries and flash them from the PC.
- No sudo, so no apt packages, no udev rules (only matter for USB JTAG adapters).

## 5. Known quirks (all handled by the script)

| Symptom | Cause | Handling |
|---|---|---|
| eim prerequisite check fails | `flex`, `bison`, `gperf`, `ccache`, `dfu-util`, `cmake`, `ninja` not in the image; no sudo | `--skip-prerequisites-check true`; none of the first five are needed for CMake builds |
| `"cmake" must be available on the PATH` | eim does not always install cmake, and its activation script never adds cmake to PATH | `idf_tools.py install cmake`, then link `cmake`/`ctest`/`cpack` into the venv `bin` |
| `ninja ... no versions compatible with platform linux-arm64` | ESP-IDF ships no ninja for arm64 Linux | `pip install ninja` into the ESP-IDF venv |
| `Downloading required components failed` at the end of eim | optional component pre-download | harmless; components download on first build |
| `OpenOCD udev rules not installed` | no sudo | harmless without a USB JTAG adapter |
| Installing to another folder breaks the main install | eim writes tools and activation scripts to `~/.espressif/tools` even with `-p` | the script always uses `~/.espressif`; do not point it elsewhere |

## 6. Changing versions

Edit the pinned values at the top of `setup-esp-idf.sh` (`IDF_VERSION`,
`IDF_TARGET`, `EIM_VERSION`) or override them per run, for example
`IDF_VERSION=v5.5.6 bash .../setup-esp-idf.sh`. Keep **v5.5.2** while following
Waveshare's 4.3B examples (they require it); do not upgrade mid-build.

## 7. Troubleshooting

- Logs: `/tmp/eim-install.log` (install), `/tmp/esp-cmake.log` (cmake),
  `/tmp/esp-verify.log` (test build).
- Start over: `rm -rf ~/.espressif ~/.local/bin/eim`, then run the script again.
- Disk: the install uses about 7 GB.
