# Ninebot dashboard launcher (Windows)

Material 3 launcher for the `bes2003-tft` / `gd32-dis` machines. It is a thin
front end over `qemu-system-arm.exe` plus the helper scripts in
`../contrib/ninebot/tools/`; all command construction lives in
`ninebot_core.h` so the GUI and the command tests share one implementation.

## Build

```powershell
powershell -ExecutionPolicy Bypass -File .\build_gui.ps1
# optional: point at a different MSYS2 tree
powershell -ExecutionPolicy Bypass -File .\build_gui.ps1 -Msys2Root C:\msys64
```

Requirements: MSYS2 UCRT64 g++ (MinGW-w64). Dear ImGui, the Material 3 helper
and the D3D compiler shim are bundled in `third_party/`, so no external
checkout is needed.

## Make a double-clickable package

```powershell
powershell -ExecutionPolicy Bypass -File .\make_release.ps1
```

Produces `release\ninebot-dashboard\`:

```
ninebot-qemu-launcher.exe      this launcher
qemu-system-arm.exe + DLLs     the emulator (from ..\qemu\dist or ..\dist)
share\keymaps\                 QEMU data files
tools\                         VCU bridge, shell relay, TPMS controller, ...
firmware\                      EMPTY — put your own flash0.bin / flash1.bin here
start.cmd                      double-click entry point
README-zh.txt                  short Chinese quick start
```

Nothing is installed and no firmware is included. Unzip anywhere; every path is
resolved relative to the executable, so it works from any drive.

## Portable path layout

`nb::InitLayout()` runs once at start-up and recognises two shapes:

| Layout | Detected by |
| --- | --- |
| flat package | `qemu-system-arm.exe` and `tools\` next to the launcher |
| source tree | `..\qemu\dist\qemu-system-arm.exe` and `..\contrib\ninebot\tools` above `gui\` |

The launcher folder, then its parent, then the grandparent are probed for
`firmware\`, `tools\`, `contrib\ninebot\tools`, so both a packaged folder and a development
checkout work without configuration. QEMU is looked up beside the launcher
first, then at the root, then in `qemu\dist`, `dist`, `qemu\build`, `build`.

Settings are stored in `%LOCALAPPDATA%\ninebot-qemu\launcher.ini`, never next
to the executable, so a packaged folder stays read-only-safe.

## First run

With nothing configured yet the launcher:

1. points QEMU at the bundled binary,
2. sets the firmware folder to `firmware\` and scans it,
3. fills `flash0`/`flash1` from files that are named `flash0*`/`flash1*` and are
   exactly 16 MiB (other names must be picked manually — the wrong image in
   `flash0` faults the guest immediately),
4. enables the bundled VCU bridge, `--experimental-bootstrap` and
   `--simulate-power-on`, because the dashboard does not light up until a VCU
   answers on the vehicle bus.

Press **启动模拟器** and the guest log appears in the pane. **停止** sends
`quit` to the QEMU monitor first so `persist=on` can flush.

## Options worth knowing

| Option | Default | Notes |
| --- | --- | --- |
| 回写闪存镜像 (`persist`) | off | writes the NOR images on guest reset and exit |
| 使用持久工作盘 | off | runs from `firmware\persistent-d2x\live\*` with snapshots |
| 定时器节拍修正 (`pacer`) | on | keep on unless you are measuring |
| RGB24主页扫描加速 | off | pixel-exact scanout fast path, ≈40 % less host CPU |
| 宿主合成音自检 | off | plays a 100 ms host tone; **not** dashboard audio |
| 启用 NuttShell 终端 | on | loopback-only guest shell over UART0 |
| 同时启动 VCU 桥 | on | required for the dashboard to start |
| 模拟胎压蓝牙控制器 | off | needs `bt-chardev` and the TPMS script |
| 本机WiFi/桌面投屏实验通道 | off | experimental, blocky, needs local credentials |

## Tests

`core_controls_test.cpp` and `layout_test.cpp` (in the author's development
tree) drive `BuildCmdLine()`/`ValidateConfig()` and the portable layout without
opening a window. They are not required to build or run the launcher.
