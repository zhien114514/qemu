/*
 * ninebot_core.h - pure (UI-free) command-line / config logic for the Ninebot
 * QEMU dashboard launcher.  Shared by launcher_m3.cpp (GUI) and
 * m3_selftest.cpp (console self test), so both exercise exactly the same
 * command-line builder.
 *
 * Header-only; requires C++17 and <windows.h> already included.
 */
#pragma once

#include <windows.h>
#include <string>
#include <vector>

namespace nb {

constexpr int MAXP = 1024;

/* ---- ports and file names (fixed facts about the board models) ---- */
inline constexpr int NSH_CONTROL_PORT = 4605;
inline constexpr int TPMS_PORT = 4606;
inline constexpr int WIFI_STATION_PORT = 4607;
inline constexpr int CONSOLE_PORT = 4601; /* offline QEMU serial0 guest shell */
inline constexpr int MON_PORT    = 5555; /* -monitor tcp            */
inline constexpr int CTL_PORT    = 4604; /* bes2003 ctl-chardev     */
inline constexpr int BUS_PORT    = 4602; /* bes2003 serial2 / bridge */
inline constexpr int GD32_PORT0  = 7001; /* gd32 serial0 handlebar  */
inline constexpr int GD32_PORT1  = 7002; /* gd32 serial1 TFT link   */
inline constexpr int GD32_PORT2  = 7003; /* gd32 serial2 CAN        */
inline constexpr int GD32_PORT3  = 7004; /* gd32 serial3 control    */
inline constexpr int VNC_DISPLAY = 0;
inline constexpr const wchar_t* CONSOLE_LOG_NAME = L"bes2003-console.log";
inline constexpr const wchar_t* DEFAULT_LOG_NAME = L"ninebot-qemu.log";

enum Machine { MACHINE_BES2003 = 0, MACHINE_GD32 = 1 };
enum Display { DISP_SDL = 0, DISP_VNC = 1, DISP_NONE = 2 };

struct Config {
    std::wstring qemu;
    std::wstring dir;
    std::wstring flash0;
    std::wstring flash1;
    std::wstring dis_app;    /* -kernel for gd32-dis        */
    std::wstring dis_header; /* header= for gd32-dis        */
    std::wstring logpath;    /* host stdout/stderr log      */
    int machine = MACHINE_BES2003;
    int display = DISP_SDL;
    int monitor_port = MON_PORT;
    bool persist = false;
    bool persistent_workspace = false;
    std::wstring workspace_dir; /* filled by DefaultConfig() from the layout */
    bool lcdc_rgb24_fastpath = false; /* opt-in, exact RGB24 main-layer scanout only */
    bool audio_selftest = false; /* host-only synthesized tone; never guest audio */
    bool pacer = true;
    bool idle_fold = true;
    bool pd2 = false;
    bool status = true;
    bool bridge = false;
    bool offline_controls = false; /* experimental offline QEMU controls, opt-in */
    bool experimental_bootstrap = false; /* emulated VCU only; never default */
    bool wifi_station = false; /* local test station; opt-in */
    bool tpms_controller = false;
    bool nsh_terminal = true; /* loopback-only guest shell */
    bool auto_rptun = false; /* emulated guest shell, never real hardware */
    bool simulate_power_on = false; /* send TFT mode 0x25=1, offline only */
};

/* ------------------------------------------------------------------ */
/* path helpers                                                       */
/* ------------------------------------------------------------------ */
inline bool IsSep(wchar_t c) { return c == L'\\' || c == L'/'; }

inline std::wstring BaseName(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return (i == std::wstring::npos) ? p : p.substr(i + 1);
}

inline std::wstring DirNameOf(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    if (i == std::wstring::npos) return L"";
    if (i == 2 && p.size() >= 3 && p[1] == L':') return p.substr(0, 3); /* "D:\" */
    return p.substr(0, i);
}

inline std::wstring PathJoin(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    if (IsSep(dir.back())) return dir + name;
    return dir + L"\\" + name;
}

inline std::wstring ExtensionOf(const std::wstring& p) {
    std::wstring base = BaseName(p);
    size_t dot = base.find_last_of(L'.');
    if (dot == std::wstring::npos) return L"";
    return base.substr(dot + 1);
}

inline bool FileExistsW(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool IsDirW(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

inline std::wstring CanonicalPath(const std::wstring& p) {
    if (p.empty()) return {};
    DWORD n = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (!n) return p;
    std::wstring full((size_t)n, wchar_t{});
    DWORD got = GetFullPathNameW(p.c_str(), n, &full[0], nullptr);
    if (!got || got >= n) return p;
    full.resize(got);
    /* Existing paths can have different spellings through 8.3 names or links;
     * use the normalized absolute name for the common accidental-collision case. */
    for (auto& ch : full) if (ch == L'/') ch = L'\\';
    while (full.size() > 3 && full.back() == L'\\') full.pop_back();
    return full;
}

inline bool SamePath(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    const auto ca = CanonicalPath(a);
    const auto cb = CanonicalPath(b);
    if (CompareStringOrdinal(ca.c_str(), -1, cb.c_str(), -1, TRUE) == CSTR_EQUAL) return true;
    // Detect existing hard links, short names and junction aliases before truncation.
    HANDLE ha = CreateFileW(a.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    HANDLE hb = CreateFileW(b.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    BY_HANDLE_FILE_INFORMATION ia{}, ib{};
    bool same = ha != INVALID_HANDLE_VALUE && hb != INVALID_HANDLE_VALUE &&
        GetFileInformationByHandle(ha, &ia) && GetFileInformationByHandle(hb, &ib) &&
        ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber &&
        ia.nFileIndexHigh == ib.nFileIndexHigh && ia.nFileIndexLow == ib.nFileIndexLow;
    if (ha != INVALID_HANDLE_VALUE) CloseHandle(ha);
    if (hb != INVALID_HANDLE_VALUE) CloseHandle(hb);
    return same;
}

inline unsigned long long FileSizeOf(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (p.empty() || !GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return 0;
    if (fad.nFileSizeHigh == 0xFFFFFFFFu) return 0;
    return ((unsigned long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
}

/* ------------------------------------------------------------------ */
/* portable layout                                                     */
/* ------------------------------------------------------------------ */
/* The launcher runs both inside the source tree and from a flat folder
 * that can be zipped and double-clicked.  Every path is resolved from the
 * launcher's own directory once at start-up; nothing is hard-coded, so the
 * package can live on any drive or under any parent directory.
 *
 * Recognised layouts (first match wins):
 *
 *   <dir>\qemu-system-arm.exe           flat package: qemu beside launcher
 *   <dir>\tools\vcu_bridge.py           flat package: helpers in tools\
 *   <dir>\firmware\                     user images
 *
 *   <dir>\..\qemu\dist\qemu-system-arm.exe     source tree (gui\ subdir)
 *   <dir>\..\contrib\ninebot\tools\vcu_bridge.py  source tree helpers
 *   <dir>\..\firmware\                         source tree images
 */
struct Layout {
    std::wstring root;      /* folder holding tools/ and firmware/       */
    std::wstring tools;     /* python helper scripts                     */
    std::wstring firmware;  /* user-supplied 16 MiB images               */
    std::wstring qemu;      /* qemu-system-arm.exe (may be empty)        */
    std::wstring qemuAlt;   /* secondary candidate, e.g. build tree      */
    std::wstring lfsDir;    /* LittleFS / font resources                 */
};

inline Layout& LayoutRef() { static Layout layout; return layout; }
inline const Layout& Lay() { return LayoutRef(); }

/* Root candidates: the launcher folder, then up to two parents.  The first
 * one that looks like a project directory wins, so `gui\` and a flat release
 * folder both resolve correctly. */
inline std::wstring ResolveRoot(const std::wstring& exeDir) {
    std::vector<std::wstring> candidates{exeDir};
    std::wstring up = exeDir;
    for (int i = 0; i < 2; ++i) {
        up = DirNameOf(up);
        if (up.empty() || up == candidates.back()) break;
        candidates.push_back(up);
    }
    for (const auto& c : candidates) {
        if (IsDirW(PathJoin(c, L"firmware")) || IsDirW(PathJoin(c, L"tools")) ||
            IsDirW(PathJoin(c, L"nbflash")) || FileExistsW(PathJoin(c, L"qemu-system-arm.exe")) ||
            FileExistsW(PathJoin(PathJoin(PathJoin(c, L"contrib"), L"ninebot"), L"tools\\vcu_bridge.py")))
            return c;
    }
    return exeDir;
}

inline void InitLayout(const std::wstring& exeDir) {
    Layout& l = LayoutRef();
    l.root = ResolveRoot(exeDir);
    const std::wstring r = l.root;

    /* helpers: flat package uses tools\ (vcu_bridge.py next to the other
     * scripts); the source tree keeps them in contrib\ninebot\tools\. */
    const std::vector<std::wstring> toolCandidates{
        PathJoin(r, L"tools"),
        PathJoin(PathJoin(PathJoin(r, L"contrib"), L"ninebot"), L"tools"),
        PathJoin(exeDir, L"tools"),
        PathJoin(PathJoin(PathJoin(exeDir, L"contrib"), L"ninebot"), L"tools"),
        PathJoin(r, L"nbflash"),          /* legacy author tree */
        PathJoin(exeDir, L"nbflash"),
    };
    l.tools = toolCandidates[0];
    for (const auto& c : toolCandidates) {
        if (FileExistsW(PathJoin(c, L"vcu_bridge.py"))) { l.tools = c; break; }
    }

    l.firmware = PathJoin(r, L"firmware");
    l.lfsDir = PathJoin(l.firmware, L"backup\\fonts");

    /* QEMU binary: prefer one shipped beside the launcher / at the root of a
     * packaged folder, then the source-tree dist and build directories. */
    const std::vector<std::wstring> qemuCandidates{
        PathJoin(exeDir, L"qemu-system-arm.exe"),
        PathJoin(r, L"qemu-system-arm.exe"),
        PathJoin(PathJoin(r, L"qemu"), L"dist\\qemu-system-arm.exe"),
        PathJoin(PathJoin(r, L"dist"), L"qemu-system-arm.exe"),
    };
    for (const auto& c : qemuCandidates) {
        if (FileExistsW(c)) { l.qemu = c; break; }
    }
    const std::vector<std::wstring> altCandidates{
        PathJoin(PathJoin(r, L"qemu"), L"build\\qemu-system-arm.exe"),
        PathJoin(PathJoin(r, L"build"), L"qemu-system-arm.exe"),
    };
    for (const auto& c : altCandidates) {
        if (FileExistsW(c)) { l.qemuAlt = c; break; }
    }
    if (l.qemu.empty()) l.qemu = l.qemuAlt;
    if (l.qemuAlt.empty()) l.qemuAlt = l.qemu;
}

inline std::wstring ToolPath(const wchar_t* name) { return PathJoin(Lay().tools, name); }
inline std::wstring QemuDefault() { return Lay().qemu; }
inline std::wstring QemuAlt() { return Lay().qemuAlt; }
inline std::wstring WorkspaceDefault() { return PathJoin(Lay().firmware, L"persistent-d2x"); }
inline std::wstring BridgeScript() { return ToolPath(L"vcu_bridge.py"); }
inline std::wstring RptunScript() { return ToolPath(L"rptun_autostart.py"); }
inline std::wstring NshScript() { return ToolPath(L"nsh_console.py"); }
inline std::wstring TpmsScript() { return ToolPath(L"tpms_controller.py"); }
inline std::wstring DesktopCastScript() { return ToolPath(L"desktop_cast.py"); }
inline std::wstring NorWorkspaceScript() { return ToolPath(L"nor_workspace.py"); }
inline std::wstring TelemetryScript() { return ToolPath(L"offline_telemetry.py"); }
inline std::wstring TelemetryTopics() { return ToolPath(L"telemetry_topics.json"); }

/* True when `path` is one of the pristine images kept under firmware\ — the
 * two top-level dumps, or anything inside a firmware\backup folder.  Used to
 * stop a writable workspace "live" file from aliasing a master copy. */
inline bool IsProtectedFirmwareImage(const std::wstring& path) {
    if (path.empty()) return false;
    const std::wstring fw = Lay().firmware;
    if (SamePath(path, PathJoin(fw, L"flash0.bin"))) return true;
    if (SamePath(path, PathJoin(fw, L"flash1.bin"))) return true;
    const std::wstring backup = PathJoin(fw, L"backup");
    if (!IsDirW(backup)) return false;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(PathJoin(backup, L"*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return false;
    bool hit = false;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (SamePath(path, PathJoin(backup, fd.cFileName))) { hit = true; break; }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return hit;
}

inline constexpr unsigned MAGIC_RAW = 0x20574152u; /* "RAW " little endian */

inline unsigned ReadMagic(const std::wstring& path) {
    unsigned m = 0;
    if (path.empty()) return 0;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    unsigned char b[4];
    DWORD got = 0;
    if (ReadFile(h, b, 4, &got, nullptr) && got == 4) {
        m = (unsigned)b[0] | ((unsigned)b[1] << 8) | ((unsigned)b[2] << 16) | ((unsigned)b[3] << 24);
    }
    CloseHandle(h);
    return m;
}

/* ------------------------------------------------------------------ */
/* command line quoting (CRT / CommandLineToArgvW rules)              */
/* ------------------------------------------------------------------ */
inline bool NeedsQuote(const std::wstring& s) {
    for (wchar_t c : s)
        if (c == L' ' || c == L'\t' || c == L'"' || c == L'\n') return true;
    return false;
}

inline std::wstring QuoteArg(const std::wstring& s) {
    if (!NeedsQuote(s)) return s;
    std::wstring out;
    out.reserve(s.size() + 4);
    out.push_back(L'"');
    size_t i = 0;
    while (i < s.size()) {
        size_t bs = 0;
        while (i + bs < s.size() && s[i + bs] == L'\\') bs++;
        if (i + bs < s.size() && s[i + bs] == L'"') {
            out.append(bs * 2, L'\\');
            out.push_back(L'\\');
            out.push_back(L'"');
            i += bs + 1;
        } else if (i + bs >= s.size()) {
            out.append(bs * 2, L'\\');
            i += bs;
        } else {
            out.append(bs, L'\\');
            out.push_back(s[i + bs]);
            i += bs + 1;
        }
    }
    out.push_back(L'"');
    return out;
}

inline std::wstring BoolStr(bool b) { return b ? L"on" : L"off"; }

/* ------------------------------------------------------------------ */
/* defaults / paths                                                   */
/* ------------------------------------------------------------------ */
inline void DefaultConfig(Config& c, const std::wstring& exeDir) {
    c = Config{};
    c.qemu = QemuDefault();
    c.workspace_dir = WorkspaceDefault();
    c.dir = Lay().firmware; /* first-run convenience: scan the bundled folder */
    c.logpath = PathJoin(exeDir, DEFAULT_LOG_NAME);
    /* The dashboard only lights up once a VCU answers on the vehicle bus, so a
     * freshly unpacked folder starts with the bundled bridge enabled.  Both
     * switches are offline-only and documented in the release notes. */
    c.bridge = FileExistsW(BridgeScript());
    c.experimental_bootstrap = c.bridge;
    c.simulate_power_on = c.bridge;
}

inline std::wstring ConsoleLogPath(const Config& c, const std::wstring& exeDir) {
    std::wstring dir = c.logpath.empty() ? exeDir : DirNameOf(c.logpath);
    if (dir.empty()) dir = exeDir;
    return PathJoin(dir, CONSOLE_LOG_NAME);
}

inline std::wstring BridgeLogPath(const Config& c, const std::wstring& exeDir) {
    std::wstring dir = c.logpath.empty() ? exeDir : DirNameOf(c.logpath);
    if (dir.empty()) dir = exeDir;
    return PathJoin(dir, L"vcu-bus.log");
}

inline std::wstring OfflineControlsPath(const Config& c, const std::wstring& exeDir) {
    std::wstring dir = c.logpath.empty() ? exeDir : DirNameOf(c.logpath);
    if (dir.empty()) dir = exeDir;
    return PathJoin(dir, L"offline-controls.json");
}

/* ------------------------------------------------------------------ */
/* machine option / serials / full command line                       */
/* ------------------------------------------------------------------ */
inline std::wstring BuildMachineOption(const Config& c) {
    std::wstring s;
    if (c.machine == MACHINE_BES2003) {
        s = L"bes2003-tft";
        if (c.persistent_workspace) {
            s += L",flash0=" + PathJoin(PathJoin(c.workspace_dir, L"live"), L"flash0.bin");
            s += L",flash1=" + PathJoin(PathJoin(c.workspace_dir, L"live"), L"flash1.bin");
        } else {
            if (!c.flash0.empty()) s += L",flash0=" + c.flash0;
            if (!c.flash1.empty()) s += L",flash1=" + c.flash1;
        }
        s += L",persist=" + BoolStr(c.persistent_workspace ? true : c.persist) + L",pacer=" + BoolStr(c.pacer);
        if (c.lcdc_rgb24_fastpath)
            s += L",lcdc-rgb24-fastpath=on";
        if (c.audio_selftest)
            s += L",audio-selftest=on,audiodev=bes-selftest";
        if (c.status) s += L",ctl-chardev=ctl";
        if (c.tpms_controller) s += L",bt-chardev=tpms";
        if (c.wifi_station) s += L",wifi-chardev=station";
    } else {
        s = L"gd32-dis";
        if (!c.dis_header.empty()) s += L",header=" + c.dis_header;
        s += L",pacer=" + BoolStr(c.pacer) + L",idle-fold=" + BoolStr(c.idle_fold) +
             L",pd2=" + BoolStr(c.pd2) + L",status=" + BoolStr(c.status);
    }
    return s;
}

inline std::wstring BuildSerials(const Config& c, const std::wstring& exeDir) {
    std::wstring s;
    if (c.machine == MACHINE_BES2003) {
        /* An omitted hidden NOR is optional in this QEMU machine model; do not
         * invent a placeholder path. Only attach serial0/2 as documented. */
        if (c.auto_rptun || c.nsh_terminal)
            s += L" -serial tcp:127.0.0.1:" + std::to_wstring(CONSOLE_PORT) + L",server=on,wait=off";
        else
            s += L" -serial " + QuoteArg(L"file:" + ConsoleLogPath(c, exeDir));
        s += L" -serial null";
        s += L" -serial tcp:127.0.0.1:" + std::to_wstring(BUS_PORT) + L",server=on,wait=off";
        s += L" -serial null";
    } else {
        const int ports[4] = { GD32_PORT0, GD32_PORT1, GD32_PORT2, GD32_PORT3 };
        for (int p : ports)
            s += L" -serial tcp:127.0.0.1:" + std::to_wstring(p) + L",server=on,wait=off,nodelay=on";
    }
    return s;
}

/* The one function both the GUI and the self test call. */
inline std::wstring BuildCmdLine(const Config& c, const std::wstring& exeDir) {
    if (c.qemu.empty()) return L"";
    std::wstring cmd = QuoteArg(c.qemu);
    cmd += L" -M " + QuoteArg(BuildMachineOption(c));
    if (c.machine == MACHINE_GD32 && !c.dis_app.empty())
        cmd += L" -kernel " + QuoteArg(c.dis_app);
    cmd += L" -accel tcg,thread=multi";
    if (c.machine == MACHINE_BES2003 && c.audio_selftest)
        cmd += L" -audiodev dsound,id=bes-selftest";
    switch (c.display) {
    case DISP_VNC:  cmd += L" -display vnc=127.0.0.1:" + std::to_wstring(VNC_DISPLAY); break;
    case DISP_NONE: cmd += L" -display none"; break;
    default:        cmd += L" -display sdl"; break;
    }
    cmd += L" -monitor tcp:127.0.0.1:" + std::to_wstring(c.monitor_port) + L",server=on,wait=off";
    if (c.machine == MACHINE_BES2003 && c.status) {
        cmd += L" -chardev socket,id=ctl,host=127.0.0.1,port=" + std::to_wstring(CTL_PORT) +
               L",server=on,wait=off";
    }
    if (c.machine == MACHINE_BES2003 && c.tpms_controller)
        cmd += L" -chardev socket,id=tpms,host=127.0.0.1,port=" + std::to_wstring(TPMS_PORT) + L",server=on,wait=off";
    if (c.machine == MACHINE_BES2003 && c.wifi_station)
        cmd += L" -chardev socket,id=station,host=127.0.0.1,port=" + std::to_wstring(WIFI_STATION_PORT) + L",server=on,wait=off";
    cmd += BuildSerials(c, exeDir);
    return cmd;
}

/* Relay QEMU UART0 to an isolated guest-shell helper when explicitly chosen. */
inline std::wstring BuildRptunCmd(const Config& c, const std::wstring& exeDir,
                                  const std::wstring& pythonExe, bool isPyLauncher) {
    std::wstring cmd = QuoteArg(pythonExe);
    if (isPyLauncher) cmd += L" -3";
    cmd += L" " + QuoteArg(RptunScript());
    cmd += L" --port " + std::to_wstring(CONSOLE_PORT);
    cmd += L" --log " + QuoteArg(ConsoleLogPath(c, exeDir));
    return cmd;
}

inline std::wstring BuildNshCmd(const Config& c, const std::wstring& exeDir,
                                const std::wstring& pythonExe, bool isPyLauncher) {
    std::wstring cmd = QuoteArg(pythonExe);
    if (isPyLauncher) cmd += L" -3";
    cmd += L" " + QuoteArg(NshScript());
    cmd += L" --port " + std::to_wstring(CONSOLE_PORT);
    cmd += L" --control-port " + std::to_wstring(NSH_CONTROL_PORT);
    cmd += L" --log " + QuoteArg(ConsoleLogPath(c, exeDir));
    return cmd;
}

inline std::wstring BuildTpmsCmd(const Config& c, const std::wstring& exeDir,
                                 const std::wstring& pythonExe, bool isPyLauncher) {
    std::wstring cmd = QuoteArg(pythonExe);
    if (isPyLauncher) cmd += L" -3";
    cmd += L" " + QuoteArg(TpmsScript());
    cmd += L" --port " + std::to_wstring(TPMS_PORT);
    cmd += L" --controls-file " + QuoteArg(OfflineControlsPath(c, exeDir));
    cmd += L" --log " + QuoteArg(PathJoin(DirNameOf(OfflineControlsPath(c, exeDir)), L"tpms-hci.jsonl"));
    return cmd;
}

/* vcu_bridge.py has no default ports: give it the ones matching the machine. */
inline std::wstring BuildBridgeCmd(const Config& c, const std::wstring& exeDir,
                                   const std::wstring& pythonExe, bool isPyLauncher) {
    std::wstring cmd = QuoteArg(pythonExe);
    if (isPyLauncher) cmd += L" -3";
    cmd += L" " + QuoteArg(BridgeScript());
    if (c.machine == MACHINE_GD32) {
        cmd += L" --listen-port " + std::to_wstring(BUS_PORT);
        cmd += L" --upstream-port " + std::to_wstring(GD32_PORT1);
    } else {
        cmd += L" --dashboard-port " + std::to_wstring(BUS_PORT);
        if (c.experimental_bootstrap) cmd += L" --experimental-bootstrap";
        if (c.simulate_power_on) cmd += L" --simulate-power-on";
        if (c.bridge && c.offline_controls)
            cmd += L" --controls-file " + QuoteArg(OfflineControlsPath(c, exeDir));
    }
    cmd += L" --log " + QuoteArg(BridgeLogPath(c, exeDir));
    return cmd;
}

/* ------------------------------------------------------------------ */
/* validation / warnings                                              */
/* ------------------------------------------------------------------ */
inline bool ValidateConfig(const Config& c, std::wstring& err,
                           const std::wstring& exeDir = std::wstring()) {
    err.clear();
    if (c.qemu.empty()) {
        err = L"请先指定 qemu-system-arm.exe 的路径。\n\n默认位置：";
        err += QemuDefault();
        err += L"\n（若尚未构建，请先在 qemu\\build 构建或使用 qemu\\dist 目录。）";
    } else if (!FileExistsW(c.qemu)) {
        err = L"找不到 QEMU 程序：\n" + c.qemu +
              L"\n\n请点“浏览”选择 qemu-system-arm.exe。";
    } else if (c.machine == MACHINE_BES2003 && c.persistent_workspace) {
        const std::wstring workspace = CanonicalPath(c.workspace_dir);
        const std::wstring expected = CanonicalPath(WorkspaceDefault());
        const std::wstring live0 = PathJoin(PathJoin(c.workspace_dir, L"live"), L"flash0.bin");
        const std::wstring live1 = PathJoin(PathJoin(c.workspace_dir, L"live"), L"flash1.bin");
        const std::wstring base0 = PathJoin(PathJoin(c.workspace_dir, L"base"), L"flash0.bin");
        const std::wstring base1 = PathJoin(PathJoin(c.workspace_dir, L"base"), L"flash1.bin");
        const std::wstring manifest = PathJoin(c.workspace_dir, L"manifest.json");
        if (workspace.empty() || expected.empty() || CompareStringOrdinal(workspace.c_str(), -1, expected.c_str(), -1, TRUE) != CSTR_EQUAL)
            err = L"持久化工作盘目录固定为 " + WorkspaceDefault() + L"。";
        else if (!FileExistsW(manifest))
            err = L"找不到工作盘 manifest.json；请先初始化工作盘。";
        else if (!FileExistsW(live0) || !FileExistsW(live1) || FileSizeOf(live0) != 16ULL * 1024 * 1024 || FileSizeOf(live1) != 16ULL * 1024 * 1024)
            err = L"工作盘 live/flash0.bin 与 live/flash1.bin 必须存在且各为 16 MiB。";
        else if (GetFileAttributesW(live0.c_str()) & FILE_ATTRIBUTE_READONLY || GetFileAttributesW(live1.c_str()) & FILE_ATTRIBUTE_READONLY)
            err = L"工作盘 live 镜像必须可写；请检查文件只读属性。";
        else if (SamePath(live0, live1) || SamePath(live0, base0) || SamePath(live0, base1) || SamePath(live1, base0) || SamePath(live1, base1))
            err = L"工作盘 live 镜像不能与只读 base 快照为同一文件或硬链接。";
        else if (IsProtectedFirmwareImage(live0) || IsProtectedFirmwareImage(live1))
            err = L"工作盘 live 镜像不能指向 firmware 目录下的原始镜像或备份。";
    } else if (c.machine == MACHINE_BES2003) {
        if (c.flash0.empty())
            err = L"bes2003-tft 需要 flash0 镜像（16 MiB 原始 NOR 转储）。\n请选择固件目录或手动指定 flash0。";
        else if (!FileExistsW(c.flash0))
            err = L"找不到 flash0 镜像：\n" + c.flash0;
        else if (FileSizeOf(c.flash0) != 16ULL * 1024 * 1024)
            err = L"flash0 必须是准确的 16 MiB 原始 NOR 镜像。\n当前大小：" + std::to_wstring(FileSizeOf(c.flash0)) + L" 字节。";
        else if (!c.flash1.empty() && !FileExistsW(c.flash1))
            err = L"找不到 flash1 镜像：\n" + c.flash1;
        else if (!c.flash1.empty() && FileSizeOf(c.flash1) != 16ULL * 1024 * 1024)
            err = L"flash1 必须是准确的 16 MiB 原始 NOR 镜像；也可以留空使用擦除态 flash。";
    } else {
        if (c.dis_app.empty())
            err = L"gd32-dis 需要 -kernel 应用镜像（dis_app.bin 或解密后的 RAW 包）。\n请选择固件目录或手动指定 DIS 应用。";
        else if (!FileExistsW(c.dis_app))
            err = L"找不到 DIS 应用镜像：\n" + c.dis_app;
        else if (!c.dis_header.empty() && !FileExistsW(c.dis_header))
            err = L"找不到 DIS 包头文件：\n" + c.dis_header;
        else if (FileSizeOf(c.dis_app) < 256)
            err = L"DIS 应用镜像太小，至少需要 256 字节。";
        else {
            const auto appBytes = FileSizeOf(c.dis_app);
            const bool wholePackage = ReadMagic(c.dis_app) == MAGIC_RAW;
            const auto maxBytes = wholePackage ? (1024ULL * 1024 - 0x10000ULL)
                                               : (1024ULL * 1024 - 0x10400ULL);
            if (appBytes > maxBytes)
                err = L"DIS 输入超出 1 MiB GD32 flash 可装载区域。";
            else if (wholePackage && appBytes <= 1024)
                err = L"RAW DIS 整包必须大于 1 KiB，且包含应用代码。";
            else if (!c.dis_header.empty() && FileSizeOf(c.dis_header) < 1024)
                err = L"DIS 包头必须至少 1 KiB。";
            else if (!c.dis_header.empty() && ReadMagic(c.dis_header) != MAGIC_RAW)
                err = L"DIS 包头必须以 RAW 空格标识开头。";
            else if (!c.dis_header.empty() && !wholePackage && FileSizeOf(c.dis_header) >= 1032) {
                unsigned char appHead[8]{}, hdrAppHead[8]{};
                auto read8 = [](const std::wstring& path, unsigned long long offset, unsigned char* dst) {
                    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (h == INVALID_HANDLE_VALUE) return false;
                    LARGE_INTEGER pos{}; pos.QuadPart = (LONGLONG)offset;
                    bool ok = SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) != 0;
                    DWORD got = 0;
                    ok = ok && ReadFile(h, dst, 8, &got, nullptr) && got == 8;
                    CloseHandle(h); return ok;
                };
                if (read8(c.dis_app, 0, appHead) && read8(c.dis_header, 1024, hdrAppHead) &&
                    memcmp(appHead, hdrAppHead, 8) != 0)
                    err = L"DIS 包头与应用不匹配（包头中偏移 1024 后的前 8 字节和应用不一致）。";
            }
            if (err.empty()) {
                unsigned char vec[8]{};
                const unsigned long long vecOff = wholePackage ? 1024ULL : 0ULL;
                HANDLE h = CreateFileW(c.dis_app.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                DWORD got = 0;
                bool readOK = false;
                if (h != INVALID_HANDLE_VALUE) {
                    LARGE_INTEGER pos{}; pos.QuadPart = (LONGLONG)vecOff;
                    readOK = SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) && ReadFile(h, vec, sizeof(vec), &got, nullptr) && got == sizeof(vec);
                    CloseHandle(h);
                }
                if (readOK) {
                    const unsigned sp = (unsigned)vec[0] | ((unsigned)vec[1] << 8) | ((unsigned)vec[2] << 16) | ((unsigned)vec[3] << 24);
                    const unsigned pc = (unsigned)vec[4] | ((unsigned)vec[5] << 8) | ((unsigned)vec[6] << 16) | ((unsigned)vec[7] << 24);
                    if (sp < 0x20000000u || sp > 0x20080000u || !(pc & 1u) || pc < 0x08010400u || pc >= 0x08100000u)
                        err = L"DIS 应用向量表无效（SP 应在 0x20000000–0x20080000，PC 应为 0x08010400 起的 Thumb 地址）。";
                }
            }
        }
    }
    if (err.empty() && c.machine == MACHINE_BES2003 && c.persist && !c.persistent_workspace) {
        for (const auto* p : { &c.flash0, &c.flash1 }) {
            const DWORD attr = p->empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(p->c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY)) {
                err = L"当前镜像为只读，不能启用回写。请关闭“回写闪存镜像”，或另建可写实验副本。";
                break;
            }
        }
    }
    if (err.empty() && c.wifi_station && (c.machine != MACHINE_BES2003 || !c.bridge || !c.offline_controls || !c.nsh_terminal))
        err = L"本机WiFi实验需要 BES2003、VCU桥、离线控制和NuttShell终端。";
    if (err.empty() && c.tpms_controller && (c.machine != MACHINE_BES2003 || !c.bridge || !c.offline_controls))
        err = L"模拟胎压需要 BES2003、VCU 桥和离线控制同时开启。";
    if (err.empty() && c.tpms_controller && !FileExistsW(TpmsScript()))
        err = L"找不到胎压蓝牙控制器脚本。";
    if (err.empty() && c.machine == MACHINE_BES2003 && c.nsh_terminal && c.auto_rptun)
        err = L"NuttShell 终端与旧自动 RPTUN 辅助不能同时连接 UART0；请关闭自动 RPTUN。";
    if (err.empty() && c.machine == MACHINE_BES2003 && c.nsh_terminal && !FileExistsW(NshScript()))
        err = L"找不到 NuttShell 辅助脚本：\n" + NshScript();
    if (err.empty() && c.machine == MACHINE_BES2003 && c.auto_rptun && !FileExistsW(RptunScript()))
        err = L"找不到离线 RPTUN 启动辅助脚本：\n" + RptunScript();
    if (err.empty()) {
        std::vector<std::wstring> outputs;
        const auto baseDir = exeDir.empty() ? DirNameOf(c.qemu) : exeDir;
        const auto logDir = DirNameOf(c.logpath);
        const auto effectiveLog = c.logpath.empty() ? PathJoin(baseDir, DEFAULT_LOG_NAME) : c.logpath;
        outputs.push_back(effectiveLog);
        if (c.machine == MACHINE_BES2003) {
            outputs.push_back(PathJoin(logDir.empty() ? baseDir : logDir, CONSOLE_LOG_NAME));
            if (c.bridge) outputs.push_back(BridgeLogPath(c, baseDir));
            if (c.bridge && c.offline_controls) outputs.push_back(OfflineControlsPath(c, baseDir));
            if (c.tpms_controller) outputs.push_back(PathJoin(DirNameOf(OfflineControlsPath(c, baseDir)), L"tpms-hci.jsonl"));
        } else if (c.bridge) {
            outputs.push_back(BridgeLogPath(c, baseDir));
        }
        // Protect even inactive selections, helper scripts and the GUI font.
        std::vector<std::pair<std::wstring, std::wstring>> inputs = {
            {c.qemu, L"QEMU 程序"}, {c.flash0, L"flash0 镜像"}, {c.flash1, L"flash1 镜像"},
            {c.dis_app, L"DIS 应用"}, {c.dis_header, L"DIS 包头"},
            {BridgeScript(), L"VCU 桥脚本"}, {RptunScript(), L"RPTUN 辅助脚本"},
            {NshScript(), L"NuttShell 辅助脚本"},
            {TpmsScript(), L"胎压蓝牙控制器脚本"},
            {DesktopCastScript(), L"本机投屏实验脚本"},
            {TelemetryScript(), L"遥测模块"},
            {TelemetryTopics(), L"遥测字段表"},
            {PathJoin(Lay().lfsDir, L"SegwayNumber.ttf"), L"原机数字字体"},
            {PathJoin(Lay().lfsDir, L"FZLTZHUNHJW.TTF"), L"原机中文字体"},
            {PathJoin(Lay().lfsDir, L"FZLTZHUNHJW_DEFAULT.ttf"), L"原机回退字体"},
            {L"C:\\Windows\\Fonts\\msyh.ttc", L"界面字体"}};
        for (const auto& out : outputs) {
            for (const auto& in : inputs) {
                if (SamePath(out, in.first)) {
                    err = L"日志或离线控制文件会覆盖输入文件（" + in.second + L"）：\n" + in.first +
                          L"\n\n请修改日志路径后再启动。";
                    break;
                }
            }
            if (!err.empty()) break;
        }
        /* Separate children each open their own output. Reusing a path causes
         * truncation races and interleaved binary/text logs. */
        for (size_t i = 0; err.empty() && i < outputs.size(); ++i) {
            for (size_t j = i + 1; j < outputs.size(); ++j) {
                if (SamePath(outputs[i], outputs[j])) {
                    err = L"日志或离线控制目标指向同一个文件：\n" + outputs[i] +
                          L"\n\n请为程序输出与串口/桥日志指定不同文件。";
                    break;
                }
            }
        }
    }
    return err.empty();
}

inline bool CollectWarnings(const Config& c, std::wstring& warn) {
    warn.clear();
    auto add = [&](const std::wstring& s) { warn += L"· " + s + L"\n"; };
    if (c.machine == MACHINE_BES2003) {
        unsigned long long sz = FileSizeOf(c.flash0);
        if (!c.flash0.empty() && sz != 16ULL * 1024 * 1024) {
            add(L"flash0 不是 16 MiB（实际 " + std::to_wstring(sz) + L" 字节），镜像可能不可用。");
        }
        if (!c.flash1.empty()) {
            sz = FileSizeOf(c.flash1);
            if (sz != 16ULL * 1024 * 1024)
                add(L"flash1 不是 16 MiB（实际 " + std::to_wstring(sz) + L" 字节）。");
        }
    } else {
        if (!c.dis_app.empty() && ReadMagic(c.dis_app) != MAGIC_RAW && c.dis_header.empty()) {
            add(L"DIS 应用不是 \"RAW \" 整包且没有包头，GD32 应用自身的镜像校验会失败。\n"
                L"  请提供应用 + RAW 包头，或选择包含完整包头的 RAW 整包。");
        }
        if (!c.dis_header.empty()) {
            const auto hsz = FileSizeOf(c.dis_header);
            if (ReadMagic(c.dis_header) != MAGIC_RAW)
                add(L"DIS 包头文件不是 \"RAW \" 包/包头，QEMU 会拒绝启动。");
            else if (hsz < 1024)
                add(L"DIS 包头不足 1 KiB，QEMU 会拒绝启动。");
        }
    }
    for (const std::wstring* p : { &c.flash0, &c.flash1, &c.dis_app, &c.dis_header, &c.logpath, &c.qemu }) {
        if (!p->empty() && (p->find(L',') != std::wstring::npos || p->find(L'=') != std::wstring::npos)) {
            add(L"路径中含逗号或等号，QEMU 机器参数可能无法解析：" + *p);
            break;
        }
    }
    return !warn.empty();
}

/* ------------------------------------------------------------------ */
/* misc                                                               */
/* ------------------------------------------------------------------ */
inline std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

} // namespace nb
