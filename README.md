# Ninebot TFT dashboard — QEMU fork

A fork of **[Margele/qemu](https://github.com/Margele/qemu)**, the QEMU 10.1.2
tree that adds two board models for the Ninebot TFT dashboard:

- **`bes2003-tft`** — the dashboard itself: a BES2003 SoC with a Cortex-M33
  application processor (AP), two Cortex-A7 cores, NOR flash, PSRAM, DMA,
  UARTs, TRANSQ mailboxes, a minimal Bluetooth controller, a Wi-Fi/WSM radio
  model, MIPI DSI and an LCDC scanout to an 854×480 console.
- **`gd32-dis`** — the GD32F460-class Cortex-M4 board on the vehicle bus that
  turns handlebar buttons into key words for the dashboard.

The fork also ships a **double-clickable Windows launcher** (`gui/`), so the
whole thing can be handed out as one folder: unzip, drop your two NOR dumps
into `firmware\`, double-click `start.cmd`.

The models are written against the firmware: they are complete enough to boot
the **original, unmodified 0.2.2.3 dashboard firmware** and reach the normal
dashboard UI on a desktop host, with TCG only (no KVM needed).

![Ninebot dashboard running in QEMU](docs/ninebot/dashboard.png)

> Not affiliated with Segway-Ninebot or Bestechnic. **No firmware, flash dump,
> key or vendor tool is included** — supply images from a device you own.

Margele's original `README.rst` is kept in the tree below this file; it still
has the macOS `--enable-cocoa` build notes and the upstream QEMU README.

---

## 中文摘要

本项目是 [Margele/qemu](https://github.com/Margele/qemu)（QEMU 10.1.2，新增
`bes2003-tft` / `gd32-dis` 两个九号电动车板级模型）的 fork，在原分支基础上补了
Windows/MSYS2 构建修复、显示扫描加速、宿主音频自检、截图行宽修复，以及一个
可直接使用的 VCU 模拟桥（`contrib/ninebot/`）。

- **不含固件**：`flash0` / `flash1` 各需 16 MiB，从自己的车/板子上读取。
- 仪表固件依赖车辆总线上的 VCU 应答才会启动 A7 和 UI，所以运行时需要一个
  “扮演 VCU”的进程；本仓库的 `contrib/ninebot/tools/vcu_bridge.py` 就是它。
- 已验证：真实 0.2.2.3 固件启动到仪表主页、SDL/VNC 显示、`persist` 回写、
  胎压 BLE 注入、离线控件。
- 未完成：仪表自身（guest）音频、蓝牙 OTA、稳定的 Wi-Fi 投屏 —— 详见
  [Known limitations](#known-limitations)，不要在它们完成前把功能说满。

---

## Status at a glance

| Area | State |
| --- | --- |
| Boot original 0.2.2.3 firmware to the dashboard UI | ✅ works (needs a VCU responder) |
| Double-clickable Windows package (no install) | ✅ `gui\make_release.ps1` |
| SDL window / VNC / headless | ✅ works |
| 16 MiB NOR pair, `persist=on` write-back | ✅ works |
| LCDC scanout, 854×480 rotated panel | ✅ works |
| RGB24 main-layer scanout fast path | ✅ opt-in, pixel-exact, ≈40 % less host CPU on the dashboard |
| Host synthesized tone (audio self-test) | ✅ opt-in, verified with WAV and DirectSound sinks |
| Guest (firmware) audio | ❌ no verified PCM/RPTUN contract yet |
| TPMS over BLE (external HCI controller) | ✅ via `bt-chardev` + `tpms_controller.py` |
| Bluetooth pairing / OTA | ⚠️ partial: external controller can model a peer, but no verified GATT/OTA flow |
| Wi-Fi desktop cast | ⚠️ experimental: visible but blocky/timeout-prone |
| Windows build | ✅ supported (MSYS2 UCRT64), patches included |

---

## Requirements

- QEMU 10.1.2 base, TCG (`-accel tcg,thread=multi`); KVM is not used.
- A host with SDL2 (for a window) or a VNC client, plus ~2 GB RAM.
- Firmware images you dumped yourself: two 16 MiB NOR files.
- Python 3.8+ for the helper tools (standard library only).

## Build

### Windows: one-click launcher (recommended)

`gui/` contains a Material 3 launcher that makes the whole thing a
**double-clickable Windows application**: pick the two NOR images, press
start, watch the firmware log, stop gracefully.

```powershell
# 1. build QEMU (see below or just use build.ps1)
# 2. build the launcher (needs MSYS2 UCRT64; Dear ImGui is bundled)
powershell -ExecutionPolicy Bypass -File gui\build_gui.ps1
# 3. assemble a portable folder to zip and hand out (no firmware inside)
powershell -ExecutionPolicy Bypass -File gui\make_release.ps1
```

`make_release.ps1` produces `release\ninebot-dashboard\` with the launcher,
the QEMU runtime, the Python helpers and an empty `firmware\` folder. Unzip it
anywhere, drop `flash0.bin`/`flash1.bin` into `firmware\`, double-click
`start.cmd`. Every path is resolved relative to the executable, so the folder
works from any drive and needs no installation.

First start scans `firmware\` and fills in the two images whose names start
with `flash0`/`flash1`; anything else has to be picked manually, because the
wrong image in `flash0` faults the guest immediately. The bundled VCU bridge is
enabled by default (the dashboard needs it to light up) and writes its traffic
log next to the launcher.

Launcher features: firmware folder scan, machine/display options, the
`lcdc-rgb24-fastpath` and `audio-selftest` switches, live QEMU log pane,
embedded NuttShell terminal, TPMS simulator toggle, persistent NOR workspace
with snapshots, and an opt-in desktop-cast experiment. Settings live in
`%LOCALAPPDATA%\ninebot-qemu\launcher.ini`, not next to the executable.

### Linux / macOS

```bash
./configure --target-list=arm-softmmu \
    --without-default-features --enable-tcg \
    --enable-sdl --enable-vnc --enable-pixman \
    --enable-fdt=system --enable-slirp
ninja
./build/qemu-system-arm --version
./build/qemu-system-arm -M help | grep -E 'bes2003-tft|gd32-dis'
```

Debian/Ubuntu equivalent of the dependencies:

```bash
sudo apt install build-essential ninja-build python3 python3-venv \
     libglib2.0-dev libpixman-1-dev libsdl2-dev libslirp-dev libfdt-dev
```

macOS: `brew install ninja pkg-config glib pixman sdl2 libslirp dtc`.

### Windows (MSYS2 UCRT64)

This fork contains the Windows fixes (see [changes](#changes-in-this-fork)), so
the build works in an MSYS2 UCRT64 shell without editing sources:

```bash
pacman -S --needed base-devel git python ninja \
    mingw-w64-ucrt-x86_64-toolchain \
    mingw-w64-ucrt-x86_64-glib2 \
    mingw-w64-ucrt-x86_64-pixman \
    mingw-w64-ucrt-x86_64-SDL2 \
    mingw-w64-ucrt-x86_64-slirp \
    mingw-w64-ucrt-x86_64-dtc

./configure --target-list=arm-softmmu \
    --without-default-features --enable-tcg \
    --enable-sdl --enable-vnc --enable-pixman \
    --enable-fdt=system --enable-slirp
ninja qemu-system-arm.exe
```

The resulting `qemu-system-arm.exe` needs its MinGW runtime DLLs next to it, or
the UCRT64 `bin` directory on `PATH`. Rebuild helper scripts from the original
author's workspace are not part of this repository.

> Build-time note: `scripts/symlink-install-tree.py` falls back to copying when
> the process lacks `SeCreateSymbolicLinkPrivilege` (Windows without Developer
> Mode). This only affects the convenience `qemu-bundle/` tree; the build and
> the produced binary do not depend on it.

## Firmware

`flash0` and `flash1` are **raw 16 MiB images**, laid out exactly as on the
device. `flash0` carries the AP/A7 images and the resource candidates;
`flash1` carries the second NOR, including the LittleFS `/res` partition the UI
reads its fonts from. Boot with both whenever you have them.

Nothing in this repository ships a dump. Keep your own copy and check its
SHA-256; a truncated or wrong-bank image shows up as an immediate AP fault.

## Run

The dashboard's AP only releases the A7 cores (and the UI) after a VCU answers
on the vehicle-bus UART. So there are always two processes: QEMU and something
playing the VCU. The helper in `contrib/ninebot/tools/` does that.

```bash
# 1. QEMU (headless example; drop -display none for a window)
qemu-system-arm \
  -M bes2003-tft,flash0=flash0.bin,flash1=flash1.bin,persist=off,pacer=on \
  -accel tcg,thread=multi -display sdl \
  -monitor tcp:127.0.0.1:5555,server=on,wait=off \
  -serial file:console.log -serial null \
  -serial tcp:127.0.0.1:4602,server=on,wait=off -serial null

# 2. in a second terminal: play the VCU
python3 contrib/ninebot/tools/vcu_bridge.py \
  --dashboard-port 4602 \
  --experimental-bootstrap --simulate-power-on \
  --log vcu-bus.log
```

`--experimental-bootstrap` answers the vendor queries the dashboard sends on
the bus; `--simulate-power-on` sends the TFT power-on mode once the dashboard
announces boot. Together they are enough for the 0.2.2.3 firmware to reach the
dashboard without any manual shell command.

The bridge retries until QEMU is listening, so the order of the two processes
does not matter. `console.log` then contains the firmware boot log, and the
window (or VNC display) shows the dashboard.

Optional extras:

```bash
# guest shell over the same UART, loopback only
python3 contrib/ninebot/tools/nsh_console.py --port 4601 --log nsh.log --control-port 4605

# simulated tire-pressure BLE sensors (needs the machine's bt-chardev)
python3 contrib/ninebot/tools/tpms_controller.py --port 4606 \
  --controls-file controls.json --log tpms-hci.jsonl
```

## Machine options

`bes2003-tft`

| Option | Default | Meaning |
| --- | --- | --- |
| `flash0=`, `flash1=` | — | raw 16 MiB NOR images |
| `persist=on\|off` | `off` | write NOR contents back on reset/exit |
| `pacer=on\|off` | `on` | wake the main loop at virtual-clock deadlines (matters on hosts without `ppoll`) |
| `bt-chardev=`, `wifi-chardev=`, `wifi-netdev=`, `ctl-chardev=` | — | external peers, see `docs/system/arm/ninebot.rst` |
| `lcdc-rgb24-fastpath=on\|off` | `off` | **this fork**: pixel-exact shortcut for the opaque full-screen RGB24 main layer |
| `audio-selftest=on\|off` | `off` | **this fork**: play a 100 ms 440 Hz host tone once the VM runs |
| `audiodev=<id>` | — | **this fork**: which `-audiodev` the self-test uses |

`gd32-dis` keeps the upstream options (`header=`, `pd2=`, `idle-fold=`,
`pacer=`, `status=`).

Full protocol documentation (UARTs, TRANSQ framing, Bluetooth HCI framing,
Wi-Fi station frames, control channel, CAN records) is in
[`docs/system/arm/ninebot.rst`](docs/system/arm/ninebot.rst).

## Changes in this fork

Everything below is on top of Margele's branch; the two board models and the
protocol documentation are his work.

| File | Change |
| --- | --- |
| `hw/arm/bes2003_tft.c` | New opt-in machine options `lcdc-rgb24-fastpath` and `audio-selftest`/`audiodev`; optional `BES_PROFILE_LCDC=1` host timings. The fast path only engages when the guest's layer exactly matches the dashboard's 480×854 opaque RGB24 full-screen main layer; every other configuration falls through to the generic path unchanged. |
| `ui/ui-qmp-cmds.c` | `screendump` writes `width * 3` bytes per row for 24-bpp surfaces instead of `pixman_image_get_stride()`. With an 854-pixel-wide surface the padded stride skewed PPM output. |
| `docs/system/arm/ninebot.rst` | Documents the fork options; the update commit marker `ZZZZ` is described at `0xFC0004` (later images) as well as `0xFC0000`. |
| `docs/ninebot/dashboard.png` | Dashboard screenshot for this README. |
| `python/scripts/mkvenv.py` | Use `Path(...).as_uri()` for `--find-links` so Windows paths become valid `file:///D:/...` URIs. |
| `scripts/symlink-install-tree.py` | Copy instead of symlink when the host disallows absolute-target symlinks; skip sources that do not exist yet. Build-system only. |
| `contrib/ninebot/` | VCU responder, guest-shell relay, TPMS BLE controller and notes. |
| `gui/` | Material 3 launcher for Windows: firmware scan, option toggles, live log, embedded shell, TPMS switch, persistent NOR workspace, opt-in cast experiment. Resolves every path from its own folder, so `make_release.ps1` can assemble a double-clickable, install-free package. |
| `gui/third_party/imgui/` | Bundled Dear ImGui snapshot (MIT) so the launcher builds without external checkouts. |

Measured effect of the RGB24 fast path (isolated A/B, identical frame hashes):
per 300 dashboard frames the LCDC convert/blend step drops from ≈464 ms to
≈127 ms of host CPU, and the whole scanout from ≈785 ms to ≈464 ms. This is a
host-CPU saving on the running dashboard; it does **not** shorten firmware boot
or the startup animation.

The audio self-test is a **host** path check only: QEMU generates the samples,
the backend consumes them, and the run reports `accepted=4800 frames`. With the
WAV sink that is exactly 9 600 bytes of mono S16 at 48 kHz. It proves the audio
backend works; it does not prove the dashboard itself can produce sound.

## Known limitations

- **Guest audio** — the firmware's audio path is not modelled. `audio_init`
  reports `nxplayer=00000000`, and there is no verified codec/I2S/PCM contract
  to feed the host backend. `audio-selftest` is explicitly a host tone, not
  dashboard audio.
- **Bluetooth OTA** — the built-in controller is minimal and has no GATT peer;
  an external `bt-chardev` model can provide one, but the dashboard's OTA
  handshake, signature/rollback rules are not verified here. Do not treat the
  presence of `/dev/audio`-style nodes or advertising reports as an OTA proof.
- **Wi-Fi desktop cast** — RTP video does reach the dashboard's navigation
  view (the guest screen shows recognisable desktop content), but the image is
  blocky, colours shift and the decoder can time out. Experimental.
- **Performance** — pure TCG. The dashboard runs in real time on a modern
  desktop, but this is not a cycle-accurate model and guest-side timing should
  not be compared across hosts.
- **Persistence** — `persist=on` rewrites the image on guest reset and on exit.
  Killing the process can lose the last writes; keep a pristine copy.
- **`gd32-dis`** needs a GD32 application image and its 1 KiB package header;
  without the header the application faults by design.

## Repository layout

```
hw/arm/bes2003_tft.c      # dashboard machine (upstream + fork changes)
hw/arm/gd32_dis.c         # vehicle-bus board
docs/system/arm/          # protocol/machine documentation
docs/ninebot/             # README screenshot
gui/                      # Material 3 launcher (Dear ImGui, DX11)
  launcher_m3.cpp         #   UI
  ninebot_core.h          #   command/config logic, portable path layout
  build_gui.ps1           #   build the launcher
  make_release.ps1        #   assemble the double-clickable folder
  third_party/            #   bundled Dear ImGui (MIT) + theme helper
contrib/ninebot/          # VCU responder and helper tools (stdlib only)
python/, scripts/         # build-system fixes for Windows
```

## Credits and license

The board models, the protocol reverse engineering and the original
`docs/system/arm/ninebot.rst` come from
**[Margele/qemu](https://github.com/Margele/qemu)**. This fork adds the items
listed above; corrections are welcome as issues or pull requests.

QEMU itself is licensed under **GPL-2.0-or-later** (see `COPYING`); the added
board code carries the same license. No firmware, no vendor binary and no key
material is distributed here.
