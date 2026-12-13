# Bundled third-party code

Everything here is required to build `ninebot-qemu-launcher.exe` from source.
Nothing in this directory is modified; the build script compiles it as-is.

| Path | Project | License | Origin |
| --- | --- | --- | --- |
| `imgui/` | [Dear ImGui](https://github.com/ocornut/imgui) | MIT (see `imgui/LICENSE.txt`) | `imgui-master` snapshot, includes the Win32 + DX11 backends |
| `material3_expression_ui.h` | Material 3 Expression UI helper layer | see `material3-README.md` | single-header helper used for the card/toggle widgets |
| `d3dcompile_runtime.cpp` | tiny shim written for this launcher | GPL-2.0-or-later (same as this fork) | loads `d3dcompiler_47.dll` lazily so the launcher links without the D3D compiler import library |

The shim exists only because MinGW does not ship `d3dcompiler.lib`: the real
`D3DCompile` entry point is resolved from the system `d3dcompiler_47.dll` at
first use, and the launcher degrades to a plain colour if that fails.

Dear ImGui is MIT-licensed and is redistributed here under those terms; its
`LICENSE.txt` is the authoritative copy. It is used unmodified.

If you replace the imgui snapshot, keep the Win32 and DX11 backends together —
both are compiled into the launcher.
