#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <d3d11.h>
#include <dxgi.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cwctype>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <vector>
#include <utility>
#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx11.h"
#include "material3_expression_ui.h"
#include "ninebot_core.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
static HWND windowHandle;
static ID3D11Device* device;
static ID3D11DeviceContext* context;
static IDXGISwapChain* swapChain;
static ID3D11RenderTargetView* target;
static nb::Config cfg;
static std::wstring exeDir, iniPath, pythonPath;
static bool pyLauncher = false, recursiveScan = false, stopRequested = false, closeRequested = false;
static DWORD stopAt = 0;
static int activeMonitorPort = nb::MON_PORT;
static std::string terminalOutput;
static char terminalInput[2048]{};
static std::string lastTerminalCommand;
static DWORD terminalReadAt = 0;
static std::wstring activeConsoleLogPath;
static HANDLE job = nullptr, qemu = nullptr, bridge = nullptr, rptunHelper = nullptr, nshHelper = nullptr,
              tpmsHelper = nullptr, desktopCastHelper = nullptr,
              pipeRead = nullptr, logFile = INVALID_HANDLE_VALUE;
static std::wstring desktopCastLogPath;
/* cmd.exe redirects QEMU stderr/stdout to a file the GUI tails. The separate
 * pipe carries optional bridge output. The two streams share the UI log. */
static std::wstring childOutputPath;
static unsigned long long childOutputOffset = 0;
static std::string output;
static std::wstring state = L"就绪";
struct OfflineControls {
    float speed = 0.0f, power = 0.0f, current = 0.0f, voltage = 72.0f, temperature = 25.0f;
    float throttle_percent = 0.0f;
    int battery_total = 100, battery1_electric_quantity = 100;
    int battery2_electric_quantity = 0, battery3_electric_quantity = 0;
    uint64_t custom_seq = 0;
    std::string custom_frame;
    int weather_temperature_c = 25, weather_code = 0;
    uint64_t weather_seq = 0;
    float front_pressure_bar = 2.5f, rear_pressure_bar = 2.6f;
    int front_tire_temp_c = 25, rear_tire_temp_c = 30;
    uint64_t tpms_bind_seq = 0;
    bool low_beam = false, high_beam = false, auto_light = false;
    bool cruise_onoff = false, park_ready = false;
    bool turn_left = false, turn_right = false;
    int gear_state = 2; // Raw 4-bit field; physical gear mapping is not yet verified.
    unsigned long long key_seq = 0;
    uint64_t time_sync_seq = 0;
    unsigned key_word = 0;
};
static OfflineControls controls;
static std::wstring activeControlsPath;
static int selectedKey = 0;
static char hexFrame[2048]{}; // Empty until the user supplies a complete frame.
// Named media bindings: 0 means unassigned; no guessed left/right mapping.
static int mediaWords[6] = {1, 2, 0, 0, 3, 0x40};
struct Candidate { std::wstring path; std::wstring name; int kind; unsigned long long bytes; };
static std::vector<Candidate> candidates;
static const wchar_t* const fileFilter = L"固件与程序文件\0*.bin;*.img;*.pkg;*.raw;*.elf;*.exe;*.log\0所有文件\0*.*\0\0";

static void DropTarget() { if (target) { target->Release(); target = nullptr; } }
static void MakeTarget() {
    ID3D11Texture2D* back = nullptr;
    if (swapChain && SUCCEEDED(swapChain->GetBuffer(0, IID_PPV_ARGS(&back)))) {
        device->CreateRenderTargetView(back, nullptr, &target);
        back->Release();
    }
}
static bool MakeDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60; sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL level{};
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        levels, 2, D3D11_SDK_VERSION, &sd, &swapChain, &device, &level, &context);
    if (FAILED(hr)) return false;
    MakeTarget(); return target != nullptr;
}
static void DropDevice() {
    DropTarget(); if (swapChain) swapChain->Release(); if (context) context->Release(); if (device) device->Release();
}
static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    switch (msg) {
    case WM_GETMINMAXINFO: {
        auto* m = reinterpret_cast<MINMAXINFO*>(lp);
        m->ptMinTrackSize = { 720, 600 }; return 0;
    }
    case WM_SIZE:
        if (device && wp != SIZE_MINIMIZED && LOWORD(lp) && HIWORD(lp)) {
            DropTarget(); swapChain->ResizeBuffers(0, LOWORD(lp), HIWORD(lp), DXGI_FORMAT_UNKNOWN, 0); MakeTarget();
        }
        return 0;
    case WM_SYSCOMMAND: if ((wp & 0xfff0) == SC_KEYMENU) return 0; break;
    case WM_CLOSE:
        if (qemu) { closeRequested = true; return 0; }
        DestroyWindow(hwnd); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static void Append(const std::string& text) {
    output += text;
    if (output.size() > 200000) output.erase(0, output.size() - 150000);
    if (logFile != INVALID_HANDLE_VALUE && !text.empty()) {
        DWORD n = 0;
        if (!WriteFile(logFile, text.data(), (DWORD)text.size(), &n, nullptr) || n != text.size()) {
            const DWORD err = GetLastError();
            state = L"日志写入失败（Win32 错误 " + std::to_wstring(err) + L"）";
        }
    }
}
static void Note(const std::wstring& text) { state = text; Append(nb::WideToUtf8(text) + "\n"); }
static std::wstring ErrorText(DWORD err) {
    wchar_t* p = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, err, 0, reinterpret_cast<LPWSTR>(&p), 0, nullptr);
    std::wstring result = p ? p : L"未知错误";
    if (p) LocalFree(p);
    return result;
}
static std::wstring GetIniString(const wchar_t* section, const wchar_t* key, const std::wstring& def) {
    wchar_t value[nb::MAXP]{};
    GetPrivateProfileStringW(section, key, def.c_str(), value, nb::MAXP, iniPath.c_str());
    return value;
}
static void LoadConfig() {
    nb::DefaultConfig(cfg, exeDir);
    wchar_t local[nb::MAXP]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, nb::MAXP);
    std::wstring dir = n && n < nb::MAXP ? nb::PathJoin(local, L"ninebot-qemu") : exeDir;
    CreateDirectoryW(dir.c_str(), nullptr);
    iniPath = nb::PathJoin(dir, L"launcher.ini");
    auto get = [](const wchar_t* key, const std::wstring& def) { return GetIniString(L"paths", key, def); };
    /* Missing keys keep the values DefaultConfig() derived from the layout, so
     * a freshly unpacked folder starts with the bundled QEMU and firmware
     * folder preselected instead of blank fields. */
    cfg.qemu = get(L"Qemu", cfg.qemu); cfg.dir = get(L"Dir", cfg.dir);
    cfg.flash0 = get(L"Flash0", cfg.flash0); cfg.flash1 = get(L"Flash1", cfg.flash1);
    cfg.dis_app = get(L"DisApp", cfg.dis_app); cfg.dis_header = get(L"DisHeader", cfg.dis_header);
    cfg.workspace_dir = get(L"WorkspaceDir", cfg.workspace_dir);
    auto getInt = [](const wchar_t* key, int def) { return (int)GetPrivateProfileIntW(L"machine", key, def, iniPath.c_str()); };
    cfg.machine = std::clamp(getInt(L"Machine", cfg.machine), 0, 1);
    cfg.display = std::clamp(getInt(L"Display", cfg.display), 0, 2);
    cfg.monitor_port = std::clamp(getInt(L"MonitorPort", cfg.monitor_port), 1024, 65535);
    cfg.persistent_workspace = getInt(L"PersistentWorkspace", cfg.persistent_workspace) != 0;
    cfg.lcdc_rgb24_fastpath = getInt(L"LcdcRgb24Fastpath", cfg.lcdc_rgb24_fastpath) != 0;
    cfg.audio_selftest = getInt(L"AudioSelftest", cfg.audio_selftest) != 0;
    cfg.pacer = getInt(L"Pacer", cfg.pacer) != 0;
    cfg.idle_fold = getInt(L"IdleFold", cfg.idle_fold) != 0; cfg.pd2 = getInt(L"Pd2", cfg.pd2) != 0;
    cfg.status = getInt(L"Status", cfg.status) != 0; cfg.bridge = getInt(L"Bridge", cfg.bridge) != 0;
    cfg.experimental_bootstrap = getInt(L"ExperimentalBootstrap", cfg.experimental_bootstrap) != 0;
    cfg.auto_rptun = getInt(L"AutoRptun", cfg.auto_rptun) != 0;
    cfg.nsh_terminal = getInt(L"NshTerminal", cfg.nsh_terminal) != 0;
    if (cfg.nsh_terminal) cfg.auto_rptun = false; // Only one helper may own UART0.
    cfg.simulate_power_on = getInt(L"SimulatePowerOn", cfg.simulate_power_on) != 0;
    cfg.offline_controls = getInt(L"OfflineControls", cfg.offline_controls) != 0;
    cfg.wifi_station = getInt(L"WiFiStation", cfg.wifi_station) != 0;
    cfg.tpms_controller = getInt(L"TpmsController", cfg.tpms_controller) != 0;
    for (int i=0; i<6; ++i) {
        std::wstring key=L"MediaKey"+std::to_wstring(i);
        mediaWords[i]=std::clamp((int)GetPrivateProfileIntW(L"controls",key.c_str(),mediaWords[i],iniPath.c_str()),0,65535);
    }
}
static void SaveConfig() {
    auto put = [](const wchar_t* sec, const wchar_t* key, const std::wstring& v) {
        WritePrivateProfileStringW(sec, key, v.c_str(), iniPath.c_str());
    };
    put(L"paths", L"Qemu", cfg.qemu); put(L"paths", L"Dir", cfg.dir);
    put(L"paths", L"Flash0", cfg.flash0); put(L"paths", L"Flash1", cfg.flash1);
    put(L"paths", L"DisApp", cfg.dis_app); put(L"paths", L"DisHeader", cfg.dis_header);
    put(L"paths", L"Log", cfg.logpath);
    put(L"paths", L"WorkspaceDir", cfg.workspace_dir);
    auto putInt = [&](const wchar_t* key, int v) { put(L"machine", key, std::to_wstring(v)); };
    putInt(L"Machine", cfg.machine); putInt(L"Display", cfg.display);
    putInt(L"MonitorPort", cfg.monitor_port);
    putInt(L"Persist", cfg.persist); putInt(L"PersistentWorkspace", cfg.persistent_workspace);
    putInt(L"LcdcRgb24Fastpath", cfg.lcdc_rgb24_fastpath);
    putInt(L"AudioSelftest", cfg.audio_selftest);
    putInt(L"Pacer", cfg.pacer); putInt(L"IdleFold", cfg.idle_fold);
    putInt(L"Pd2", cfg.pd2); putInt(L"Status", cfg.status); putInt(L"Bridge", cfg.bridge);
    putInt(L"ExperimentalBootstrap", cfg.experimental_bootstrap);
    putInt(L"AutoRptun", cfg.auto_rptun);
    putInt(L"NshTerminal", cfg.nsh_terminal);
    putInt(L"SimulatePowerOn", cfg.simulate_power_on);
    putInt(L"OfflineControls", cfg.offline_controls);
    putInt(L"WiFiStation", cfg.wifi_station);
    putInt(L"TpmsController", cfg.tpms_controller);
    for (int i=0; i<6; ++i) {
        std::wstring key=L"MediaKey"+std::to_wstring(i);
        put(L"controls",key.c_str(),std::to_wstring(mediaWords[i]));
    }
}
static std::string JsonString(const std::string& value) {
    static const char hex[] = "0123456789abcdef";
    std::string quoted = "\"";
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') { quoted += '\\'; quoted += static_cast<char>(c); }
        else if (c < 0x20) {
            quoted += "\\u00"; quoted += hex[c >> 4]; quoted += hex[c & 0x0f];
        } else quoted += static_cast<char>(c);
    }
    quoted += '"';
    return quoted;
}
static bool IsHexFrameText(const char* text) {
    bool hasHex = false;
    for (; *text; ++text) {
        const char c = *text;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) hasHex = true;
        else if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\v' && c != '\f') return false;
    }
    return hasHex;
}
// CREATE_NEW prevents a temporary file from truncating any existing input.
static bool WriteOfflineControls() {
    if (activeControlsPath.empty()) return false;
    auto clampValue = [](float v, float lo, float hi) {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : lo;
    };
    controls.speed = clampValue(controls.speed, 0, 180);
    controls.power = clampValue(controls.power, -100, 100);
    controls.current = clampValue(controls.current, -200, 200);
    controls.voltage = clampValue(controls.voltage, 0, 120);
    controls.temperature = clampValue(controls.temperature, -40, 150);
    controls.throttle_percent = clampValue(controls.throttle_percent, 0, 100);
    controls.gear_state = std::clamp(controls.gear_state, 0, 15);
    controls.battery_total = std::clamp(controls.battery_total, 0, 100);
    controls.battery1_electric_quantity = std::clamp(controls.battery1_electric_quantity, 0, 100);
    controls.battery2_electric_quantity = std::clamp(controls.battery2_electric_quantity, 0, 100);
    controls.battery3_electric_quantity = std::clamp(controls.battery3_electric_quantity, 0, 100);
    controls.weather_temperature_c = std::clamp(controls.weather_temperature_c, -50, 100);
    controls.weather_code = std::clamp(controls.weather_code, 0, 255);
    controls.front_pressure_bar = clampValue(controls.front_pressure_bar, 0, 5);
    controls.rear_pressure_bar = clampValue(controls.rear_pressure_bar, 0, 5);
    controls.front_tire_temp_c = std::clamp(controls.front_tire_temp_c, -40, 100);
    controls.rear_tire_temp_c = std::clamp(controls.rear_tire_temp_c, -40, 100);
    std::ostringstream json;
    json.imbue(std::locale::classic());
    json << std::fixed << std::setprecision(3)
         << "{\"schema\":1,\"speed_kmh\":" << controls.speed
         << ",\"power_percent\":" << controls.power << ",\"current_a\":" << controls.current
         << ",\"voltage_v\":" << controls.voltage << ",\"motor_temp_c\":" << controls.temperature
         << ",\"key_seq\":" << controls.key_seq << ",\"key_word\":" << controls.key_word
         << ",\"time_sync_seq\":" << controls.time_sync_seq
         << ",\"battery_total\":" << controls.battery_total
         << ",\"battery1_electric_quantity\":" << controls.battery1_electric_quantity
         << ",\"battery2_electric_quantity\":" << controls.battery2_electric_quantity
         << ",\"battery3_electric_quantity\":" << controls.battery3_electric_quantity
         << ",\"custom_seq\":" << controls.custom_seq
         << ",\"custom_frame\":" << JsonString(controls.custom_frame)
         << ",\"weather_temperature_c\":" << controls.weather_temperature_c
         << ",\"weather_code\":" << controls.weather_code
         << ",\"weather_seq\":" << controls.weather_seq
         << ",\"front_pressure_bar\":" << controls.front_pressure_bar
         << ",\"rear_pressure_bar\":" << controls.rear_pressure_bar
         << ",\"front_tire_temp_c\":" << controls.front_tire_temp_c
         << ",\"rear_tire_temp_c\":" << controls.rear_tire_temp_c
         << ",\"tpms_bind_seq\":" << controls.tpms_bind_seq
         << ",\"throttle_percent\":" << controls.throttle_percent
         << ",\"low_beam\":" << (controls.low_beam ? "true" : "false")
         << ",\"high_beam\":" << (controls.high_beam ? "true" : "false")
         << ",\"auto_light\":" << (controls.auto_light ? "true" : "false")
         << ",\"cruise_onoff\":" << (controls.cruise_onoff ? "true" : "false")
         << ",\"park_ready\":" << (controls.park_ready ? "true" : "false")
         << ",\"gear_state\":" << controls.gear_state << "}\n";
    std::string bytes = json.str();
    bytes.insert(bytes.rfind('}'), std::string(",\"turn_left\":") +
        (controls.turn_left ? "true" : "false") + ",\"turn_right\":" +
        (controls.turn_right ? "true" : "false"));
    const std::wstring temp = activeControlsPath + L"." + std::to_wstring(GetCurrentProcessId()) +
                              L"." + std::to_wstring(GetTickCount64()) + L".tmp";
    HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        Note(L"离线控制临时文件创建失败（Win32 错误 " + std::to_wstring(GetLastError()) + L"）"); return false;
    }
    DWORD written = 0;
    bool ok = WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
              written == bytes.size() && FlushFileBuffers(h);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(h);
    if (ok && !MoveFileExW(temp.c_str(), activeControlsPath.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ok = false; error = GetLastError();
    }
    if (!ok) {
        DeleteFileW(temp.c_str());
        Note(L"离线控制文件写入失败（Win32 错误 " + std::to_wstring(error) + L"）");
    }
    return ok;
}
static void DetectPython() {
    for (const wchar_t* name : { L"python.exe", L"python3.exe", L"py.exe" }) {
        wchar_t path[nb::MAXP]{};
        DWORD n = SearchPathW(nullptr, name, nullptr, nb::MAXP, path, nullptr);
        if (n && n < nb::MAXP) { pythonPath = path; pyLauncher = _wcsicmp(name, L"py.exe") == 0; return; }
    }
    /* Last resort: a Python runtime shipped inside the package or one of the
     * common per-user installs.  Nothing is assumed about the drive layout. */
    std::vector<std::wstring> candidates{
        nb::PathJoin(nb::PathJoin(nb::Lay().root, L"python"), L"python.exe"),
        nb::PathJoin(nb::PathJoin(nb::PathJoin(nb::Lay().root, L"runtime"), L"python"), L"python.exe"),
    };
    wchar_t local[nb::MAXP]{};
    if (DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, nb::MAXP); n && n < nb::MAXP) {
        candidates.push_back(nb::PathJoin(local, L"Programs\\Python\\Python312\\python.exe"));
        candidates.push_back(nb::PathJoin(local, L"Programs\\Python\\Python311\\python.exe"));
        candidates.push_back(nb::PathJoin(local, L"Microsoft\\WindowsApps\\python.exe"));
    }
    for (const auto& c : candidates) {
        if (nb::FileExistsW(c)) { pythonPath = c; return; }
    }
}
static bool PickFile(std::wstring& path, bool save = false) {
    wchar_t name[nb::MAXP]{};
    if (save && path.size() < nb::MAXP) wcscpy_s(name, path.c_str());
    OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = windowHandle;
    ofn.lpstrFilter = fileFilter; ofn.lpstrFile = name; ofn.nMaxFile = nb::MAXP;
    ofn.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (!(save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn))) return false;
    path = name; SaveConfig(); return true;
}
static int CALLBACK FolderCallback(HWND hwnd, UINT msg, LPARAM, LPARAM data) {
    if (msg == BFFM_INITIALIZED && data) SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, data);
    return 0;
}
static bool PickFolder(std::wstring& path) {
    BROWSEINFOW bi{}; bi.hwndOwner = windowHandle; bi.lpszTitle = L"选择固件目录";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
    bi.lpfn = FolderCallback; bi.lParam = (LPARAM)path.c_str();
    PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&bi);
    if (!id) return false;
    wchar_t chosen[nb::MAXP]{};
    bool ok = SHGetPathFromIDListW(id, chosen) != FALSE;
    CoTaskMemFree(id);
    if (ok) { path = chosen; SaveConfig(); }
    return ok;
}
static void ScanDir(const std::wstring& dir, int depth) {
    if (depth > 5 || candidates.size() >= 400) return;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(nb::PathJoin(dir, L"*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' && (!fd.cFileName[1] || (fd.cFileName[1] == L'.' && !fd.cFileName[2]))) continue;
        std::wstring path = nb::PathJoin(dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (recursiveScan && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) ScanDir(path, depth + 1);
            continue;
        }
        std::wstring name = fd.cFileName, lower = name;
        std::transform(lower.begin(), lower.end(), lower.begin(), towlower);
        std::wstring ext = nb::ExtensionOf(lower);
        bool firmware = ext == L"bin" || ext == L"raw" || ext == L"img" || ext == L"pkg" || ext == L"elf";
        if (!firmware && lower.rfind(L"flash", 0) != 0) continue;
        unsigned long long size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        int kind = 0;
        if (lower.rfind(L"flash0", 0) == 0 && size == 16ULL * 1024 * 1024) kind = 1;
        else if (lower.rfind(L"flash1", 0) == 0 && size == 16ULL * 1024 * 1024) kind = 2;
        else if (lower.find(L"header") != lower.npos || lower.find(L"hdr") != lower.npos) kind = 4;
        else if (firmware && (nb::ReadMagic(path) == nb::MAGIC_RAW || lower.find(L"app") != lower.npos || lower.find(L"pkg") != lower.npos || lower.find(L"package") != lower.npos)) kind = 3;
        candidates.push_back({ path, name, kind, size });
    } while (candidates.size() < 400 && FindNextFileW(find, &fd));
    FindClose(find);
}
static void Scan() {
    candidates.clear();
    if (!nb::IsDirW(cfg.dir)) {
        cfg.flash0.clear(); cfg.flash1.clear(); cfg.dis_app.clear(); cfg.dis_header.clear();
        SaveConfig(); Note(L"固件目录不存在，已清空固件选择"); return;
    }
    ScanDir(cfg.dir, 0);
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return _wcsicmp(a.path.c_str(), b.path.c_str()) < 0; });
    std::array<int, 5> counts{}; std::array<std::wstring, 5> paths{};
    for (const auto& c : candidates) if (c.kind) { ++counts[c.kind]; paths[c.kind] = c.path; }
    cfg.flash0 = counts[1] == 1 ? paths[1] : L"";
    cfg.flash1 = counts[2] == 1 ? paths[2] : L"";
    cfg.dis_app = counts[3] == 1 ? paths[3] : L"";
    cfg.dis_header = counts[4] == 1 ? paths[4] : L"";
    SaveConfig(); Note(L"已扫描 " + std::to_wstring(candidates.size()) + L" 个候选文件；已填入唯一匹配项");
}
static void Pump() {
    if (!childOutputPath.empty()) {
        /* QFile stderr is redirected by cmd.exe into this file. The GUI's
         * separate log stream is updated from the same byte range. */
        HANDLE h = CreateFileW(childOutputPath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER end{};
            if (GetFileSizeEx(h, &end) && end.QuadPart >= 0) {
                const auto fileSize = static_cast<unsigned long long>(end.QuadPart);
                char buf[4096];
                while (childOutputOffset < fileSize) {
                    LARGE_INTEGER pos{}; pos.QuadPart = static_cast<LONGLONG>(childOutputOffset);
                    if (!SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) break;
                    DWORD want = static_cast<DWORD>(std::min<unsigned long long>(sizeof(buf), fileSize - childOutputOffset));
                    DWORD got = 0;
                    if (!ReadFile(h, buf, want, &got, nullptr) || got == 0) break;
                    childOutputOffset += got;
                    Append(std::string(buf, got));
                }
            }
            CloseHandle(h);
        }
    }
    /* The bridge owns this pipe. Read it on a worker thread or through a
     * file-backed sink in a future revision; synchronous PeekNamedPipe can
     * block the GUI when a child stops producing data. */
}
static bool CreateChildCapture(HANDLE& writer) {
    /* Prefer the log directory: some Windows sandboxes grant the GUI access to
     * project folders but not to %TEMP%, where creating the capture file then
     * fails with ERROR_ACCESS_DENIED. */
    std::wstring dir = nb::DirNameOf(cfg.logpath);
    if (dir.empty() || !nb::IsDirW(dir)) dir = exeDir;
    if (dir.empty() || !nb::IsDirW(dir)) {
        wchar_t tempDir[MAX_PATH]{};
        DWORD n = GetTempPathW(MAX_PATH, tempDir);
        if (!n || n >= MAX_PATH) {
            Note(L"无法获取可写的临时目录（Win32 错误 " + std::to_wstring(GetLastError()) + L"）");
            return false;
        }
        dir = tempDir;
    }
    /* Do not use GetTempFileNameW here: it creates the file first, and the
     * subsequent CREATE_ALWAYS open can fail when a filter driver or the
     * shell still holds it. A unique name plus CREATE_NEW avoids overwriting existing inputs; the
     * child shell creates the file when it applies the redirection. */
    childOutputPath = nb::PathJoin(dir, L"nbq-" +
                      std::to_wstring(GetCurrentProcessId()) + L"-" +
                      std::to_wstring(GetTickCount64()) + L".tmp");
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    writer = CreateFileW(childOutputPath.c_str(), GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         &sa, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (writer == INVALID_HANDLE_VALUE) {
        Note(L"无法创建输出捕获文件（Win32 错误 " + std::to_wstring(GetLastError()) + L"）");
        // CREATE_NEW failed: this path may belong to an existing input; never delete it.
        childOutputPath.clear();
        return false;
    }
    CloseHandle(writer);
    writer = INVALID_HANDLE_VALUE;
    childOutputOffset = 0;
    return true;
}
static bool BuildShellCommand(const std::wstring& qemuCmd, std::wstring& exe, std::wstring& line) {
    wchar_t sys[MAX_PATH]{};
    UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    exe = std::wstring(sys, n) + L"\\cmd.exe";
    /* /S /C requires an outer quote pair; the inner quoted qemu executable
     * remains a distinct command. The shell redirects its combined output to
     * our tailable temporary file because this QEMU build rewires stdio during
     * Windows startup and its stderr disappears from anonymous pipes. */
    line = nb::QuoteArg(exe) + L" /D /S /C \"" + qemuCmd +
           L" >> \"" + childOutputPath + L"\" 2>&1\"";
    return nb::FileExistsW(exe);
}
static void StopDesktopCastHelper(const wchar_t* reason) {
    if (!desktopCastHelper) return;
    DWORD code = 0;
    if (WaitForSingleObject(desktopCastHelper, 0) == WAIT_TIMEOUT) {
        TerminateProcess(desktopCastHelper, 0xCA57);
        WaitForSingleObject(desktopCastHelper, 1000);
        Note(std::wstring(L"桌面投屏辅助进程已") + reason + L"（仅结束 helper）");
    } else if (GetExitCodeProcess(desktopCastHelper, &code)) {
        Note(L"桌面投屏辅助进程已退出（退出码 " + std::to_wstring(code) + L"）");
    }
    CloseHandle(desktopCastHelper); desktopCastHelper = nullptr;
}
static void CloseRun() {
    StopDesktopCastHelper(L"停止");
    Pump(); if (pipeRead) { CloseHandle(pipeRead); pipeRead = nullptr; }
    if (qemu) { CloseHandle(qemu); qemu = nullptr; }
    if (bridge) { CloseHandle(bridge); bridge = nullptr; }
    if (rptunHelper) { CloseHandle(rptunHelper); rptunHelper = nullptr; }
    if (nshHelper) { CloseHandle(nshHelper); nshHelper = nullptr; }
    if (tpmsHelper) { CloseHandle(tpmsHelper); tpmsHelper = nullptr; }
    if (job) { CloseHandle(job); job = nullptr; }
    if (logFile != INVALID_HANDLE_VALUE) { CloseHandle(logFile); logFile = INVALID_HANDLE_VALUE; }
    if (!childOutputPath.empty()) {
        // Preserve child startup errors even when QEMU exits before the first UI pump.
        Pump(); childOutputPath.clear();
    }
    stopRequested = false;
    activeControlsPath.clear();
}
static bool Spawn(const std::wstring& exe, const std::wstring& line, const std::wstring& dir, HANDLE out, HANDLE& result) {
    std::vector<wchar_t> cmd(line.begin(), line.end()); cmd.push_back(0);
    SECURITY_ATTRIBUTES nulSa{ sizeof(nulSa), nullptr, TRUE };
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &nulSa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOEXW six{}; six.StartupInfo.cb = sizeof(six);
    six.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    six.StartupInfo.wShowWindow = SW_HIDE;
    six.StartupInfo.hStdInput = nul != INVALID_HANDLE_VALUE ? nul : GetStdHandle(STD_INPUT_HANDLE);
    six.StartupInfo.hStdOutput = out; six.StartupInfo.hStdError = out;
    SIZE_T attrBytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrBytes);
    six.lpAttributeList = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, attrBytes));
    if (!six.lpAttributeList || !InitializeProcThreadAttributeList(six.lpAttributeList, 1, 0, &attrBytes)) {
        if (six.lpAttributeList) HeapFree(GetProcessHeap(), 0, six.lpAttributeList);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY); return false;
    }
    HANDLE inherited[2] = { six.StartupInfo.hStdInput, out };
    if (!UpdateProcThreadAttribute(six.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   inherited, sizeof(inherited), nullptr, nullptr)) {
        DWORD e = GetLastError(); DeleteProcThreadAttributeList(six.lpAttributeList);
        HeapFree(GetProcessHeap(), 0, six.lpAttributeList); if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        SetLastError(e); return false;
    }
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                             EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW,
                             nullptr, dir.empty() ? nullptr : dir.c_str(), &six.StartupInfo, &pi);
    DWORD spawnErr = ok ? ERROR_SUCCESS : GetLastError();
    DeleteProcThreadAttributeList(six.lpAttributeList); HeapFree(GetProcessHeap(), 0, six.lpAttributeList);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { SetLastError(spawnErr); return false; }
    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        DWORD e = GetLastError(); TerminateProcess(pi.hProcess, 1); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        SetLastError(e); return false;
    }
    if (ResumeThread(pi.hThread) == (DWORD)-1) {
        DWORD e = GetLastError(); TerminateProcess(pi.hProcess, 1); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        SetLastError(e); return false;
    }
    CloseHandle(pi.hThread); result = pi.hProcess; return true;
}
static bool MonitorPortAvailable(int port) {
    WSADATA data{}; if (WSAStartup(MAKEWORD(2, 2), &data)) return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    bool available = false;
    if (s != INVALID_SOCKET) {
        sockaddr_in addr{}; addr.sin_family = AF_INET;
        addr.sin_port = htons((u_short)port); addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        available = bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
        closesocket(s);
    }
    WSACleanup(); return available;
}
static bool DesktopCastResourcesAvailable() {
    if (pythonPath.empty() || !nb::FileExistsW(nb::DesktopCastScript())) return false;
    /* ffmpeg may be bundled next to the helpers, or in the research folder of
     * a development checkout.  Both are optional: the cast experiment is off
     * by default and simply reports that resources are missing. */
    const std::wstring tools = nb::Lay().tools;
    std::vector<std::wstring> candidates{
        nb::PathJoin(nb::PathJoin(tools, L"ffmpeg"), L"ffmpeg.exe"),
        nb::PathJoin(tools, L"ffmpeg.exe"),
        nb::PathJoin(nb::PathJoin(nb::Lay().root, L"ffmpeg"), L"bin\\ffmpeg.exe"),
        nb::PathJoin(nb::PathJoin(nb::DirNameOf(tools), L"probe\\desktop_cast_test\\tools"
                                  L"\\ffmpeg-9.1-essentials_build\\bin"), L"ffmpeg.exe"),
    };
    for (const auto& c : candidates) {
        if (nb::FileExistsW(c)) return true;
    }
    return false;
}
static bool WifiPortAvailable() { return MonitorPortAvailable(nb::WIFI_STATION_PORT); }
static bool WifiStationListening() {
    WSADATA data{}; if (WSAStartup(MAKEWORD(2, 2), &data)) return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    bool listening = false;
    if (s != INVALID_SOCKET) {
        u_long nonblocking = 1; ioctlsocket(s, FIONBIO, &nonblocking);
        sockaddr_in addr{}; addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(nb::WIFI_STATION_PORT)); addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const int result = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        listening = result == 0;
        if (!listening && WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writable; FD_ZERO(&writable); FD_SET(s, &writable);
            timeval timeout{0, 100000};
            if (select(0, nullptr, &writable, nullptr, &timeout) > 0) {
                int error = 0, length = sizeof(error);
                listening = !getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) && !error;
            }
        }
        closesocket(s);
    }
    WSACleanup(); return listening;
}
static void Start() {
    std::wstring err;
    if (!nb::ValidateConfig(cfg, err, exeDir)) { Note(err); MessageBoxW(windowHandle, err.c_str(), L"九号仪表盘模拟器", MB_OK | MB_ICONWARNING); return; }
    if (!MonitorPortAvailable(cfg.monitor_port)) {
        Note(L"监视器端口 " + std::to_wstring(cfg.monitor_port) + L" 已被占用，请更换端口"); return;
    }
    if (cfg.wifi_station && cfg.monitor_port == nb::WIFI_STATION_PORT) {
        Note(L"本机 WiFi 实验端口 4607 与监视器端口冲突；请更换监视器端口"); return;
    }
    if (cfg.wifi_station && !WifiPortAvailable()) {
        Note(L"本机 WiFi 实验端口 4607 已被占用；请关闭占用程序后重试"); return;
    }
    if (cfg.wifi_station && !DesktopCastResourcesAvailable()) {
        Note(L"本机 WiFi 实验需要 Python、desktop_cast.py 和随附 ffmpeg.exe"); return;
    }
    if (cfg.bridge && (pythonPath.empty() || !nb::FileExistsW(nb::BridgeScript()))) {
        Note(L"启动 VCU 桥需要 Python 和 vcu_bridge.py"); return;
    }
    if (cfg.nsh_terminal && cfg.machine == nb::MACHINE_BES2003 &&
        (pythonPath.empty() || !nb::FileExistsW(nb::NshScript()))) {
        Note(L"NuttShell 终端需要 Python 和 nsh_console.py"); return;
    }
    if (!cfg.nsh_terminal && cfg.auto_rptun && cfg.machine == nb::MACHINE_BES2003 &&
        (pythonPath.empty() || !nb::FileExistsW(nb::RptunScript()))) {
        Note(L"离线 RPTUN 自动启动需要 Python 和 rptun_autostart.py"); return;
    }
    if (cfg.tpms_controller) {
        if (pythonPath.empty() || !nb::FileExistsW(nb::TpmsScript())) {
            Note(L"模拟胎压蓝牙控制器需要 Python 和 tpms_controller.py"); return;
        }
        if (cfg.monitor_port == nb::TPMS_PORT || !MonitorPortAvailable(nb::TPMS_PORT)) {
            Note(L"模拟胎压蓝牙端口 " + std::to_wstring(nb::TPMS_PORT) + L" 已被占用或与监视器端口冲突"); return;
        }
    }
    std::wstring warn; if (nb::CollectWarnings(cfg, warn) && MessageBoxW(windowHandle, warn.c_str(), L"固件检查提醒", MB_OKCANCEL | MB_ICONWARNING) != IDOK) return;
    if (cfg.logpath.empty()) cfg.logpath = nb::PathJoin(exeDir, nb::DEFAULT_LOG_NAME);
    std::wstring logDir = nb::DirNameOf(cfg.logpath);
    if (!logDir.empty()) SHCreateDirectoryExW(nullptr, logDir.c_str(), nullptr);
    if (cfg.machine == nb::MACHINE_BES2003 && cfg.bridge && cfg.offline_controls) {
        activeControlsPath = nb::OfflineControlsPath(cfg, exeDir);
        controls.key_seq = 0; controls.key_word = 0;
        controls.time_sync_seq = 0; // Never replay old one-shot requests after restart.
        controls.custom_seq = 0;
        controls.weather_seq = 0;
        controls.tpms_bind_seq = 0;
        if (!WriteOfflineControls()) { activeControlsPath.clear(); return; }
    }
    logFile = CreateFileW(cfg.logpath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (logFile == INVALID_HANDLE_VALUE) { Note(L"无法创建日志文件：" + ErrorText(GetLastError())); return; }
    const unsigned char bom[] = { 0xef, 0xbb, 0xbf }; DWORD n;
    WriteFile(logFile, bom, 3, &n, nullptr);
    HANDLE write = INVALID_HANDLE_VALUE;
    if (!CreateChildCapture(write)) { Note(L"无法创建进程输出捕获文件"); CloseRun(); return; }
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    if (!CreatePipe(&pipeRead, &write, &sa, 0)) { Note(L"无法创建 VCU 桥输出管道"); CloseRun(); return; }
    SetHandleInformation(pipeRead, HANDLE_FLAG_INHERIT, 0);
    job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit))) {
        Note(L"无法创建进程作业对象"); if (write != INVALID_HANDLE_VALUE) CloseHandle(write); CloseRun(); return;
    }
    std::wstring cmd = nb::BuildCmdLine(cfg, exeDir);
    std::wstring shellExe, shellLine;
    if (!BuildShellCommand(cmd, shellExe, shellLine)) {
        if (write != INVALID_HANDLE_VALUE) CloseHandle(write);
        Note(L"找不到用于捕获 QEMU 输出的 cmd.exe"); CloseRun(); return;
    }
    activeMonitorPort = cfg.monitor_port;
    if (!Spawn(shellExe, shellLine, nb::DirNameOf(cfg.qemu), write, qemu)) {
        DWORD e = GetLastError(); if (write != INVALID_HANDLE_VALUE) CloseHandle(write); Note(L"QEMU 启动失败：" + ErrorText(e)); CloseRun(); return;
    }
    if (cfg.bridge) {
        std::wstring line = nb::BuildBridgeCmd(cfg, exeDir, pythonPath, pyLauncher);
        // The bridge writes its own --log file. Do not let two cmd.exe
        // redirections compete for the QEMU capture, or fill an unread pipe.
        SECURITY_ATTRIBUTES sinkSa{ sizeof(sinkSa), nullptr, TRUE };
        HANDLE sink = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  &sinkSa, OPEN_EXISTING, 0, nullptr);
        if (sink == INVALID_HANDLE_VALUE ||
            !Spawn(pythonPath, line, nb::DirNameOf(nb::BridgeScript()), sink, bridge))
            Note(L"VCU 桥启动失败：" + ErrorText(GetLastError()));
        if (sink != INVALID_HANDLE_VALUE) CloseHandle(sink);
    }
    if (cfg.tpms_controller) {
        const std::wstring line = nb::BuildTpmsCmd(cfg, exeDir, pythonPath, pyLauncher);
        SECURITY_ATTRIBUTES sinkSa{ sizeof(sinkSa), nullptr, TRUE };
        HANDLE sink = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  &sinkSa, OPEN_EXISTING, 0, nullptr);
        if (sink == INVALID_HANDLE_VALUE ||
            !Spawn(pythonPath, line, nb::DirNameOf(nb::TpmsScript()), sink, tpmsHelper))
            Note(L"模拟胎压蓝牙辅助进程启动失败：" + ErrorText(GetLastError()));
        if (sink != INVALID_HANDLE_VALUE) CloseHandle(sink);
    }
    if (cfg.machine == nb::MACHINE_BES2003 && (cfg.nsh_terminal || cfg.auto_rptun)) {
        const bool useNsh = cfg.nsh_terminal;
        std::wstring line = useNsh ? nb::BuildNshCmd(cfg, exeDir, pythonPath, pyLauncher)
                                  : nb::BuildRptunCmd(cfg, exeDir, pythonPath, pyLauncher);
        activeConsoleLogPath = nb::ConsoleLogPath(cfg, exeDir);
        terminalOutput.clear(); terminalReadAt = 0;
        SECURITY_ATTRIBUTES sinkSa{ sizeof(sinkSa), nullptr, TRUE };
        HANDLE sink = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  &sinkSa, OPEN_EXISTING, 0, nullptr);
        if (sink == INVALID_HANDLE_VALUE ||
            !Spawn(pythonPath, line, nb::DirNameOf(useNsh ? nb::NshScript() : nb::RptunScript()),
                   sink, useNsh ? nshHelper : rptunHelper))
            Note(std::wstring(useNsh ? L"NuttShell 辅助进程启动失败：" : L"离线 RPTUN 辅助进程启动失败：") + ErrorText(GetLastError()));
        if (sink != INVALID_HANDLE_VALUE) CloseHandle(sink);
    }
    if (write != INVALID_HANDLE_VALUE) CloseHandle(write);
    SaveConfig(); Note(L"QEMU 已启动（启动进程 PID " + std::to_wstring(GetProcessId(qemu)) + L"）");
}
static bool AskMonitorQuit() {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    bool delivered = false;
    if (s != INVALID_SOCKET) {
        sockaddr_in addr{}; addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(activeMonitorPort));
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        u_long nonblocking = 1;
        ioctlsocket(s, FIONBIO, &nonblocking);
        const int connectResult = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        if (connectResult == 0 || WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writable; FD_ZERO(&writable); FD_SET(s, &writable);
            timeval timeout{ 0, 400000 };
            if (select(0, nullptr, &writable, nullptr, &timeout) > 0) {
                int error = 0, length = sizeof(error);
                if (!getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) && !error) {
                    nonblocking = 0;
                    ioctlsocket(s, FIONBIO, &nonblocking);
                    DWORD waitMs = 350;
                    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&waitMs), sizeof(waitMs));
                    static const char quit[] = "quit\r\n";
                    int sent = 0;
                    while (sent < static_cast<int>(sizeof(quit) - 1)) {
                        int n = send(s, quit + sent, static_cast<int>(sizeof(quit) - 1) - sent, 0);
                        if (n <= 0) break;
                        sent += n;
                    }
                    delivered = sent == static_cast<int>(sizeof(quit) - 1);
                    if (delivered) { shutdown(s, SD_SEND); Sleep(120); }
                }
            }
        }
        closesocket(s);
    }
    WSACleanup();
    return delivered;
}
static void Stop() {
    if (!qemu || stopRequested) return;
    const bool sent = AskMonitorQuit();
    stopAt = GetTickCount(); stopRequested = true;
    Note(sent ? L"已发送监视器退出命令，最多等待 3 秒" :
                L"无法连接监视器，正在结束会话");
}
static void Tick() {
    Pump();
    if (desktopCastHelper && WaitForSingleObject(desktopCastHelper, 0) == WAIT_OBJECT_0)
        StopDesktopCastHelper(L"结束");
    if (!qemu) return;
    if (WaitForSingleObject(qemu, 0) == WAIT_OBJECT_0) {
        DWORD exitCode = 0; GetExitCodeProcess(qemu, &exitCode);
        Note(L"QEMU 已退出（退出码 " + std::to_wstring(exitCode) + L"）"); CloseRun();
    } else if (stopRequested && (DWORD)(GetTickCount() - stopAt) >= 3000) {
        TerminateJobObject(job, 0xDEAD); Note(L"QEMU 未在 3 秒内退出，已强制结束进程组"); CloseRun();
    }
}
static void PathField(const char* label, const char* id, std::wstring& value, bool folder = false, bool save = false) {
    ImGui::PushID(id);
    m3e::Eyebrow(label);
    float browseWidth = 88;
    float textWidth = std::max(80.0f, ImGui::GetContentRegionAvail().x - browseWidth - ImGui::GetStyle().ItemSpacing.x);
    char buffer[4096]{}; std::string utf8 = nb::WideToUtf8(value);
    strncpy_s(buffer, utf8.c_str(), _TRUNCATE);
    if (m3e::TextField("##path", "选择文件或输入路径", buffer, sizeof(buffer), ImVec2(textWidth, 0))) { value = nb::Utf8ToWide(buffer); SaveConfig(); }
    ImGui::SameLine();
    if (m3e::Button("浏览", ImVec2(browseWidth, ImGui::GetFrameHeight()))) {
        bool changed = folder ? PickFolder(value) : PickFile(value, save);
        if (changed && folder) Scan();
    }
    ImGui::PopID();
}
static void Option(const char* name, bool& value) { if (m3e::Toggle(name, &value)) SaveConfig(); }
static void DrawFiles() {
    if (m3e::BeginCard("file_settings")) {
        m3e::Eyebrow("固件与文件"); ImGui::Spacing();
        PathField("QEMU 程序", "qemu", cfg.qemu);
        PathField("固件目录", "dir", cfg.dir, true);
        if (ImGui::Checkbox("扫描子目录", &recursiveScan)) { if (!cfg.dir.empty()) Scan(); }
        ImGui::SameLine(); if (m3e::Button("扫描", ImVec2(74, 30))) Scan();
        if (!candidates.empty()) {
            ImGui::BeginChild("candidate_list", ImVec2(0, std::min(106.0f, 27.0f * candidates.size() + 8.0f)), ImGuiChildFlags_Borders);
            for (const auto& c : candidates) {
                const char* kind = c.kind == 1 ? "主闪存" : c.kind == 2 ? "副闪存" : c.kind == 3 ? "DIS 应用" : c.kind == 4 ? "DIS 包头" : "其他";
                std::string label = std::string(kind) + "  " + nb::WideToUtf8(c.name) + "  (" + std::to_string(c.bytes / 1024) + " KiB)";
                if (ImGui::Selectable((label + "##" + nb::WideToUtf8(c.path)).c_str())) {
                    if (c.kind == 1) cfg.flash0 = c.path; if (c.kind == 2) cfg.flash1 = c.path;
                    if (c.kind == 3) cfg.dis_app = c.path; if (c.kind == 4) cfg.dis_header = c.path;
                    SaveConfig();
                }
            }
            ImGui::EndChild();
        }
        PathField("主闪存 flash0（16 MiB）", "flash0", cfg.flash0);
        PathField("副闪存 flash1（可留空）", "flash1", cfg.flash1);
        PathField("DIS 应用镜像", "disapp", cfg.dis_app);
        PathField("DIS 固件包头", "disheader", cfg.dis_header);
        PathField("运行日志文件", "log", cfg.logpath, false, true);
    }
    m3e::EndCard();
}
static void DrawSettings() {
    if (m3e::BeginCard("machine_settings")) {
        m3e::Eyebrow("机器与设置"); ImGui::Spacing();
        if (m3e::Chip("BES2003 仪表", cfg.machine == nb::MACHINE_BES2003, ImVec2(156, 36))) { cfg.machine = nb::MACHINE_BES2003; SaveConfig(); }
        ImGui::SameLine();
        if (m3e::Chip("GD32 控制板", cfg.machine == nb::MACHINE_GD32, ImVec2(130, 36))) { cfg.machine = nb::MACHINE_GD32; SaveConfig(); }
        ImGui::Spacing(); m3e::Eyebrow("监视器端口");
        ImGui::SetNextItemWidth(130);
        int monitor = cfg.monitor_port;
        if (ImGui::InputInt("##monitor_port", &monitor, 0, 0)) {
            cfg.monitor_port = std::clamp(monitor, 1024, 65535); SaveConfig();
        }
        ImGui::Spacing(); m3e::Eyebrow("显示方式");
        const char* modes[] = { "SDL 窗口", "VNC :5900", "无窗口" };
        for (int i = 0; i < 3; ++i) {
            if (i) ImGui::SameLine();
            if (m3e::Chip(modes[i], cfg.display == i, ImVec2(i == 1 ? 122 : 104, 34))) { cfg.display = i; SaveConfig(); }
        }
        ImGui::Separator();
        if (cfg.machine == nb::MACHINE_BES2003) {
            if (ImGui::Checkbox("使用持久工作盘（live副本）", &cfg.persistent_workspace)) SaveConfig();
            ImGui::TextDisabled("开启后用工作盘live/flash0.bin和live/flash1.bin，不使用上方单独选择的镜像；persist自动开启。目录固定，除迁移配置外不要手工移动。");
            ImGui::BeginDisabled(cfg.persistent_workspace);
            Option("回写闪存镜像", cfg.persist);
            ImGui::EndDisabled();
        }
        if (cfg.machine == nb::MACHINE_BES2003) {
            ImGui::BeginDisabled(pythonPath.empty() || !nb::FileExistsW(nb::NshScript()));
            if (m3e::Toggle("启用 NuttShell 终端", &cfg.nsh_terminal)) {
                if (cfg.nsh_terminal) cfg.auto_rptun = false;
                SaveConfig();
            }
            ImGui::EndDisabled();
            ImGui::BeginDisabled(pythonPath.empty() || !nb::FileExistsW(nb::RptunScript()));
            if (m3e::Toggle("离线自动启动 A7 / RPTUN", &cfg.auto_rptun)) {
                if (cfg.auto_rptun) cfg.nsh_terminal = false;
                SaveConfig();
            }
            ImGui::EndDisabled();
            ImGui::TextDisabled("终端与自动 RPTUN 共用串口，二选一；终端可手动执行 rptun start。");
            if (cfg.auto_rptun) {
                ImGui::PushTextWrapPos(0);
                ImGui::TextDisabled("只连本机 QEMU 控制台；等固件 shell 就绪后发送一次 rptun start。");
                ImGui::PopTextWrapPos();
            }
        }
        Option("定时器节拍修正", cfg.pacer);
        if (cfg.machine == nb::MACHINE_BES2003) {
            Option("RGB24主页扫描加速（默认关闭）", cfg.lcdc_rgb24_fastpath);
            ImGui::TextDisabled("仅主页全屏不透明RGB24层完全匹配时启用等价转换；已验证显示CPU约降40%、画面逐字节一致。不跳过启动或动画；有异常请关QEMU、取消选项并重启。");
            Option("宿主合成音自检（默认关闭，仅测试音）", cfg.audio_selftest);
            ImGui::TextDisabled("启用时使用Windows DirectSound播放QEMU生成的440Hz短测试音；不是仪表/guest系统音频，不启动RPTUN，不改固件。关闭即无输出。");
        }
        if (cfg.machine == nb::MACHINE_GD32) {
            Option("空闲时挂起 CPU", cfg.idle_fold); Option("PD2 按键电平", cfg.pd2);
        }
        Option("状态与控制通道", cfg.status);
        ImGui::BeginDisabled(pythonPath.empty() || !nb::FileExistsW(nb::BridgeScript()));
        Option("同时启动 VCU 桥", cfg.bridge);
        ImGui::EndDisabled();
        if (cfg.machine == nb::MACHINE_BES2003 && cfg.bridge) {
            ImGui::Indent();
            Option("实验：模拟 VCU 启动握手（仅 QEMU）", cfg.experimental_bootstrap);
            Option("模拟整车开机（0x25=1，仅 QEMU）", cfg.simulate_power_on);
            Option("实验：启用离线控制面板（默认关闭）", cfg.offline_controls);
            ImGui::BeginDisabled(!cfg.bridge || !cfg.offline_controls || !cfg.nsh_terminal);
            Option("本机WiFi/桌面投屏实验通道（默认关闭）", cfg.wifi_station);
            ImGui::EndDisabled();
            ImGui::Unindent();
            if (cfg.wifi_station) {
                ImGui::PushTextWrapPos(0);
                ImGui::TextDisabled("仅 localhost QEMU 实验通道（TCP 4607），不连接公网或物理 WiFi；画面质量仍不稳定，可能严重马赛克或超时。启动前要求端口空闲。不会自动启动 station helper。");
                ImGui::PopTextWrapPos();
            }
            if (cfg.experimental_bootstrap) {
                ImGui::PushTextWrapPos(0);
                ImGui::TextDisabled("未经过真实 VCU 双向抓包验证；只能用于离线模拟，不能连接真车。");
                ImGui::PopTextWrapPos();
            }
        }
        if (cfg.machine == nb::MACHINE_BES2003) {
            Option("启用模拟胎压蓝牙控制器", cfg.tpms_controller);
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("仅模拟前后胎压蓝牙设备，非手机音乐 / OTA；需先启用 VCU 桥和离线控制面板。");
            ImGui::PopTextWrapPos();
        }
    }
    m3e::EndCard();
}
static void DrawOfflineControls() {
    if (m3e::BeginCard("offline_controls")) {
        m3e::Eyebrow("实验 / 未校准 · 离线控制面板");
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("只对离线 QEMU 发送；车型状态非真车，按钮不直连硬件。");
        ImGui::TextDisabled("无整车动力学模型：油门是实验模拟输入，不自动改变速度或功率。");
        const bool enabled = qemu && bridge && !stopRequested &&
            WaitForSingleObject(bridge, 0) == WAIT_TIMEOUT &&
            cfg.machine == nb::MACHINE_BES2003 && cfg.bridge && cfg.offline_controls &&
            !activeControlsPath.empty();
        if (!enabled) ImGui::TextDisabled("需启用 BES + VCU 桥 + 离线控制，并启动模拟器。");
        ImGui::PopTextWrapPos();
        ImGui::PushTextWrapPos(0);
        ImGui::BeginDisabled(!enabled || controls.time_sync_seq == std::numeric_limits<uint64_t>::max());
        if (m3e::Button("同步本机时间", ImVec2(160, 36))) {
            ++controls.time_sync_seq;
            WriteOfflineControls(); // The Python bridge owns local-time encoding and delivery.
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("向 Python 桥请求同步本机时间；本面板不编码时间报文。");
        ImGui::Spacing();
        // Headers remain usable for inspection; every input is gated by the live offline session.
        if (ImGui::CollapsingHeader("媒体", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::TextDisabled("上/下=上一项/下一项，确定=展开，返回=收起，已在原机UI验证。");
            ImGui::TextDisabled("左右物理键尚未确认，默认未绑定；可在下面指定0x61原始值。0x20不是向下键。");
            ImGui::BeginDisabled(!enabled);
            const char* media[] = { "上", "下", "左", "右", "确定", "返回" };
            float buttonWidth = std::max(1.0f, (ImGui::GetContentRegionAvail().x - 2 * ImGui::GetStyle().ItemSpacing.x) / 3);
            for (int i = 0; i < 6; ++i) {
                if (i % 3) ImGui::SameLine();
                ImGui::PushID(i);
                ImGui::BeginDisabled(mediaWords[i] == 0);
                if (ImGui::Button(media[i], ImVec2(buttonWidth, 32))) {
                    if (controls.key_seq < std::numeric_limits<unsigned long long>::max()) {
                        ++controls.key_seq; controls.key_word = static_cast<unsigned>(mediaWords[i]);
                        WriteOfflineControls();
                    }
                }
                ImGui::EndDisabled(); ImGui::PopID();
            }
            if (ImGui::TreeNode("媒体原始键值绑定（0=未绑定）")) {
                for (int i=0; i<6; ++i) {
                    ImGui::PushID(i); ImGui::SetNextItemWidth(120);
                    if (ImGui::InputInt(media[i], &mediaWords[i], 0, 0)) {
                        mediaWords[i]=std::clamp(mediaWords[i],0,65535);
                        SaveConfig();
                    }
                    ImGui::PopID();
                }
                ImGui::TreePop();
            }
            ImGui::EndDisabled();
        }
        if (ImGui::CollapsingHeader("车辆", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::BeginDisabled(!enabled);
            ImGui::TextUnformatted("油门 (%) · 实验模拟输入");
            ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderFloat("##throttle_percent", &controls.throttle_percent, 0, 100, "%.1f", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            if (ImGui::Checkbox("近光灯", &controls.low_beam)) WriteOfflineControls();
            if (ImGui::Checkbox("远光灯", &controls.high_beam)) WriteOfflineControls();
            if (ImGui::Checkbox("自动大灯", &controls.auto_light)) WriteOfflineControls();
            if (ImGui::Checkbox("定速巡航", &controls.cruise_onoff)) WriteOfflineControls();
            if (ImGui::Checkbox("车辆 READY 状态", &controls.park_ready)) WriteOfflineControls();
            ImGui::TextUnformatted("原始档位 gear_state (4 bit / 0..15)");
            ImGui::TextDisabled("当前皮肤实测：1=C、2=E、3=A；加减调整模拟档位状态，不是车辆控制命令。");
            ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderInt("##gear_state", &controls.gear_state, 0, 15, "%d", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::BeginDisabled(controls.gear_state <= 0);
            if (ImGui::Button("原始档位 -", ImVec2(130, 32))) { --controls.gear_state; WriteOfflineControls(); }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(controls.gear_state >= 15);
            if (ImGui::Button("原始档位 +", ImVec2(130, 32))) { ++controls.gear_state; WriteOfflineControls(); }
            ImGui::EndDisabled();
            if (ImGui::Checkbox("左转向灯", &controls.turn_left)) WriteOfflineControls();
            ImGui::SameLine();
            if (ImGui::Checkbox("右转向灯", &controls.turn_right)) WriteOfflineControls();
            ImGui::TextDisabled("0x60 bit0/bit1：已验证左右箭头；可同时开启。");
            ImGui::EndDisabled();
        }
        if (ImGui::CollapsingHeader("电量", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::BeginDisabled(!enabled);
            ImGui::TextUnformatted("总电量 (%)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderInt("##battery_total", &controls.battery_total, 0, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::TextUnformatted("电池 1 电量 (%)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderInt("##battery1_electric_quantity", &controls.battery1_electric_quantity, 0, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::TextUnformatted("电池 2 电量 (%)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderInt("##battery2_electric_quantity", &controls.battery2_electric_quantity, 0, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::TextUnformatted("电池 3 电量 (%)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderInt("##battery3_electric_quantity", &controls.battery3_electric_quantity, 0, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::EndDisabled();
        }
        if (ImGui::CollapsingHeader("模拟胎压蓝牙设备", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::TextDisabled("仅模拟前后胎压设备，与声音蓝牙 peer 分开；不提供手机音乐 / OTA。");
            const bool tpmsEnabled = enabled && cfg.tpms_controller && tpmsHelper &&
                WaitForSingleObject(tpmsHelper, 0) == WAIT_TIMEOUT;
            if (!tpmsEnabled) ImGui::TextDisabled("需启用模拟胎压蓝牙控制器并启动模拟器及辅助进程。");
            ImGui::BeginDisabled(!tpmsEnabled);
            ImGui::TextUnformatted("前胎压力 (bar)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderFloat("##front_pressure_bar", &controls.front_pressure_bar, 0, 5, "%.2f", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::TextUnformatted("后胎压力 (bar)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderFloat("##rear_pressure_bar", &controls.rear_pressure_bar, 0, 5, "%.2f", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::TextUnformatted("前胎温度 (°C)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderInt("##front_tire_temp_c", &controls.front_tire_temp_c, -40, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::TextUnformatted("后胎温度 (°C)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderInt("##rear_tire_temp_c", &controls.rear_tire_temp_c, -40, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::BeginDisabled(controls.tpms_bind_seq == std::numeric_limits<uint64_t>::max());
            if (m3e::Button("绑定模拟前后胎压设备", ImVec2(240, 36))) {
                ++controls.tpms_bind_seq;
                WriteOfflineControls(); // The bridge binds fixed MACs; the helper advertises them.
            }
            ImGui::EndDisabled();
            ImGui::EndDisabled();
            ImGui::TextDisabled("绑定请求由 VCU 桥发送；模拟控制器发送胎压设备广告，结果请查看桥日志。");
        }
        if (ImGui::CollapsingHeader("天气")) {
            ImGui::TextDisabled("天气代码为 raw 值，天气图标含义尚未确认；仅点击发送时请求更新。");
            ImGui::BeginDisabled(!enabled);
            ImGui::TextUnformatted("天气温度 (°C)"); ImGui::SetNextItemWidth(-1);
            ImGui::SliderInt("##weather_temperature_c", &controls.weather_temperature_c, -50, 100, "%d", ImGuiSliderFlags_AlwaysClamp);
            ImGui::TextUnformatted("天气代码 (raw / 0..255)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::InputInt("##weather_code", &controls.weather_code, 1, 10))
                controls.weather_code = std::clamp(controls.weather_code, 0, 255);
            ImGui::BeginDisabled(controls.weather_seq == std::numeric_limits<uint64_t>::max());
            if (m3e::Button("发送天气到仪表", ImVec2(180, 36))) {
                ++controls.weather_seq;
                WriteOfflineControls();
            }
            ImGui::EndDisabled();
            ImGui::EndDisabled();
        }
        if (ImGui::CollapsingHeader("自定义总线消息")) {
            ImGui::TextDisabled("仅发送到本机QEMU；校验通过并不代表固件识别；不允许大于255字节payload；不会重复发送旧序号");
            ImGui::TextDisabled("输入完整十六进制帧，仅允许十六进制和空白。桥校验 header、len、src=1、dst=0x23、checksum，且仅允许 cmd=2/3 控制写。");
            ImGui::TextDisabled("不会自动补全或修复帧；无默认示例，发送结果请查看桥日志。");
            ImGui::TextUnformatted("完整十六进制帧");
            ImGui::InputTextMultiline("##custom_hex_frame", hexFrame, sizeof(hexFrame), ImVec2(-1, 100));
            const bool validText = IsHexFrameText(hexFrame);
            if (hexFrame[0] && !validText) ImGui::TextDisabled("输入无效：只接受十六进制数字和空白。");
            ImGui::BeginDisabled(!enabled || !validText || controls.custom_seq == std::numeric_limits<uint64_t>::max());
            if (m3e::Button("发送自定义帧", ImVec2(180, 36))) {
                controls.custom_frame = hexFrame;
                ++controls.custom_seq;
                WriteOfflineControls();
            }
            ImGui::EndDisabled();
        }
        if (ImGui::CollapsingHeader("直接遥测", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::TextDisabled("速度 km/h 已确认；功率百分比为实验输入 / 未校准，非真实 CAN 单位。");
            ImGui::BeginDisabled(!enabled);
            ImGui::TextUnformatted("速度 (km/h)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderFloat("##speed", &controls.speed, 0, 180, "%.1f", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::TextUnformatted("功率 (%)"); ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderFloat("##power", &controls.power, -100, 100, "%.1f", ImGuiSliderFlags_AlwaysClamp)) WriteOfflineControls();
            ImGui::BeginDisabled();
            ImGui::TextDisabled("电流、电压、电机温度未找到订阅字段，暂禁用，待验证。");
            ImGui::TextUnformatted("电流 (A) · 待验证"); ImGui::SetNextItemWidth(-1);
            ImGui::SliderFloat("##current", &controls.current, -200, 200, "%.1f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::TextUnformatted("电压 (V) · 待验证"); ImGui::SetNextItemWidth(-1);
            ImGui::SliderFloat("##voltage", &controls.voltage, 0, 120, "%.1f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::TextUnformatted("电机温度 (°C) · 待验证"); ImGui::SetNextItemWidth(-1);
            ImGui::SliderFloat("##temperature", &controls.temperature, -40, 150, "%.1f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::EndDisabled();
            ImGui::EndDisabled();
        }
        if (ImGui::CollapsingHeader("原始调试")) {
            ImGui::TextDisabled("0x61 原始接口；以下数值不代表已核验的媒体键。");
            ImGui::BeginDisabled(!enabled);
            const char* keys[] = { "0x1", "0x2", "0x20", "0x40", "0" };
            static const unsigned words[] = { 0x1, 0x2, 0x20, 0x40, 0 };
            ImGui::TextUnformatted("0x61 按键数值"); ImGui::SetNextItemWidth(-1);
            ImGui::Combo("##raw_key_word", &selectedKey, keys, 5);
            auto sendKey = [](unsigned word) {
                if (controls.key_seq == std::numeric_limits<unsigned long long>::max()) {
                    Note(L"按键序号已达上限，请重启模拟器"); return;
                }
                ++controls.key_seq; controls.key_word = word; WriteOfflineControls();
            };
            if (m3e::Button("按下 / 发送所选值", ImVec2(172, 34))) sendKey(words[selectedKey]);
            if (m3e::OutlinedButton("松开（0）", ImVec2(108, 34))) sendKey(0);
            ImGui::Text("key_seq: %llu / key_word: 0x%X", controls.key_seq, controls.key_word);
            ImGui::EndDisabled();
        }
        ImGui::PopTextWrapPos();
    }
    m3e::EndCard();
}
static void ToggleDesktopCast() {
    if (desktopCastHelper) { StopDesktopCastHelper(L"停止"); return; }
    static const std::string navigationFrame = "5A A5 01 01 23 03 13 01 C3 FF";
    const std::wstring logDirCheck = nb::DirNameOf(cfg.logpath).empty() ? exeDir : nb::DirNameOf(cfg.logpath);
    if (!nb::FileExistsW(nb::PathJoin(logDirCheck, L"desktop-cast-credentials.json"))) {
        Note(L"未找到WiFi实验凭据文件；没有发送导航控制帧，也没有启动桌面投屏。");
        return;
    }
    controls.custom_frame = navigationFrame;
    if (controls.custom_seq == std::numeric_limits<uint64_t>::max()) {
        Note(L"自定义帧序号已达上限，请重启模拟器"); return;
    }
    ++controls.custom_seq;
    if (!WriteOfflineControls()) { Note(L"导航触发帧写入失败，未启动桌面投屏 helper"); return; }
    Note(L"已向离线控制文件写入一次导航触发帧：5A A5 01 01 23 03 13 01 C3 FF");
    std::wstring logDir = nb::DirNameOf(cfg.logpath);
    if (logDir.empty()) logDir = exeDir;
    if (!nb::IsDirW(logDir)) SHCreateDirectoryExW(nullptr, logDir.c_str(), nullptr);
    const std::wstring credentials = nb::PathJoin(logDir, L"desktop-cast-credentials.json");
    if (!nb::FileExistsW(credentials)) {
        Note(L"未找到本机WiFi实验凭据文件 desktop-cast-credentials.json；未启动投屏，也不会写入默认口令。");
        return;
    }
    desktopCastLogPath = nb::PathJoin(logDir, L"desktop-cast.jsonl");
    const std::wstring line = nb::QuoteArg(pythonPath) + L" " + nb::QuoteArg(nb::DesktopCastScript()) +
        L" --wifi-port " + std::to_wstring(nb::WIFI_STATION_PORT) + L" --credentials-file " +
        nb::QuoteArg(credentials) + L" --desktop --seconds 30 --log " + nb::QuoteArg(desktopCastLogPath);
    SECURITY_ATTRIBUTES sinkSa{ sizeof(sinkSa), nullptr, TRUE };
    HANDLE sink = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &sinkSa, OPEN_EXISTING, 0, nullptr);
    if (sink == INVALID_HANDLE_VALUE || !Spawn(pythonPath, line, nb::DirNameOf(nb::DesktopCastScript()), sink, desktopCastHelper)) {
        DWORD error = GetLastError();
        if (sink != INVALID_HANDLE_VALUE) CloseHandle(sink);
        Note(L"桌面投屏 helper 启动失败：" + ErrorText(error));
        return;
    }
    CloseHandle(sink);
    Note(L"已启动本机桌面投屏试验 helper；仅连接 QEMU localhost:4607，日志：" + desktopCastLogPath);
}
static void DrawRun() {
    if (m3e::BeginCard("run_settings")) {
        m3e::Eyebrow("运行控制");
        ImGui::TextColored(qemu ? m3e::CurrentPalette().success : m3e::CurrentPalette().text_muted,
                           "%s", qemu ? "运行中" : "未运行");
        const bool disableStart = qemu != nullptr;
        ImGui::BeginDisabled(disableStart);
        if (m3e::Button("启动模拟器", ImVec2(152, 40), true)) Start();
        ImGui::EndDisabled();
        ImGui::SameLine();
        const bool disableStop = qemu == nullptr || stopRequested;
        ImGui::BeginDisabled(disableStop);
        if (m3e::OutlinedButton("停止", ImVec2(100, 40))) Stop();
        ImGui::EndDisabled();
        std::string status = nb::WideToUtf8(state);
        ImGui::PushTextWrapPos(0); ImGui::TextUnformatted(status.c_str()); ImGui::PopTextWrapPos();
    }
    m3e::EndCard();
}
static void DrawConsole(float height) {
    if (m3e::BeginCard("console", ImVec2(0, height))) {
        m3e::Eyebrow("启动命令预览");
        std::string command = nb::WideToUtf8(nb::BuildCmdLine(cfg, exeDir));
        if (m3e::TextButton("复制命令", ImVec2(146, 30))) ImGui::SetClipboardText(command.c_str());
        ImGui::BeginChild("command_scroll", ImVec2(0, 87), ImGuiChildFlags_Borders);
        ImGui::PushTextWrapPos(0); ImGui::TextUnformatted(command.c_str()); ImGui::PopTextWrapPos();
        ImGui::EndChild();
        m3e::Eyebrow("实时运行日志");
        if (ImGui::BeginChild("log_scroll", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
            bool bottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 8;
            ImGui::TextUnformatted(output.c_str());
            if (bottom) ImGui::SetScrollHereY(1.0f);
        }
        ImGui::EndChild();
    }
    m3e::EndCard();
}
static void ReadTerminalLog() {
    const DWORD now = GetTickCount();
    if (terminalReadAt && static_cast<DWORD>(now - terminalReadAt) < 200) return;
    terminalReadAt = now;
    if (activeConsoleLogPath.empty()) return;
    HANDLE h = CreateFileW(activeConsoleLogPath.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(h, &size) && size.QuadPart >= 0) {
        LARGE_INTEGER start{}; start.QuadPart = std::max<LONGLONG>(0, size.QuadPart - 200000);
        if (SetFilePointerEx(h, start, nullptr, FILE_BEGIN)) {
            std::string text(static_cast<size_t>(size.QuadPart - start.QuadPart), '\0');
            DWORD got = 0;
            if (ReadFile(h, text.data(), static_cast<DWORD>(text.size()), &got, nullptr)) {
                text.resize(got);
                // A byte-limited tail may begin in the middle of a UTF-8 code point.
                while (!text.empty() && (static_cast<unsigned char>(text.front()) & 0xC0) == 0x80) text.erase(0, 1);
                terminalOutput = std::move(text);
            }
        }
    }
    CloseHandle(h);
}
static bool SendTerminalCommand(const std::string& command) {
    if (command.empty() || command.find_first_of("\r\n") != std::string::npos) return false;
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    bool ok = false;
    if (s != INVALID_SOCKET) {
        u_long nonblocking = 1;
        ioctlsocket(s, FIONBIO, &nonblocking);
        sockaddr_in addr{}; addr.sin_family = AF_INET;
        addr.sin_port = htons(nb::NSH_CONTROL_PORT); addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const int result = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        bool connected = result == 0;
        if (!connected && WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writable; FD_ZERO(&writable); FD_SET(s, &writable);
            timeval timeout{0, 150000};
            if (select(0, nullptr, &writable, nullptr, &timeout) > 0) {
                int error = 0, length = sizeof(error);
                connected = !getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) && !error;
            }
        }
        if (connected) {
            nonblocking = 0; ioctlsocket(s, FIONBIO, &nonblocking);
            DWORD timeout = 150;
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            const std::string line = command + "\n";
            size_t sent = 0;
            while (sent < line.size()) {
                const int n = send(s, line.data() + sent, static_cast<int>(line.size() - sent), 0);
                if (n <= 0) break;
                sent += n;
            }
            ok = sent == line.size();
            shutdown(s, SD_SEND);
        }
        closesocket(s);
    }
    WSACleanup();
    return ok;
}
static int TerminalHistory(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory && data->EventKey == ImGuiKey_UpArrow &&
        !lastTerminalCommand.empty()) {
        data->DeleteChars(0, data->BufTextLen);
        data->InsertChars(0, lastTerminalCommand.c_str());
    }
    return 0;
}
static void DrawTerminal() {
    ReadTerminalLog();
    m3e::Eyebrow("NuttShell 终端");
    ImGui::TextDisabled("仅向本机 QEMU 客体发送命令，不执行 Windows 主机命令。");
    const bool enabled = qemu && nshHelper && !stopRequested &&
        WaitForSingleObject(nshHelper, 0) == WAIT_TIMEOUT;
    if (!enabled) ImGui::TextDisabled("请在固件配置启用 NuttShell 终端后启动 BES2003。");
    const float logHeight = std::max(100.0f, ImGui::GetContentRegionAvail().y - 80.0f);
    if (ImGui::BeginChild("nsh_log", ImVec2(0, logHeight), ImGuiChildFlags_Borders)) {
        const bool bottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 8;
        ImGui::TextUnformatted(terminalOutput.empty() ? "等待客体串口输出..." : terminalOutput.c_str());
        if (bottom) ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
    ImGui::BeginDisabled(!enabled);
    ImGui::SetNextItemWidth(std::max(100.0f, ImGui::GetContentRegionAvail().x - 100.0f));
    const bool enter = ImGui::InputText("##nsh_command", terminalInput, sizeof(terminalInput),
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory, TerminalHistory);
    ImGui::SameLine();
    const bool click = m3e::Button("发送", ImVec2(80, ImGui::GetFrameHeight()));
    if ((enter || click) && terminalInput[0]) {
        if (SendTerminalCommand(terminalInput)) {
            lastTerminalCommand = terminalInput;
            terminalInput[0] = '\0';
        }
        else Note(L"终端命令未发送：请检查本机 NuttShell 服务（4605）及单行命令格式");
    }
    ImGui::EndDisabled();
}
static void DrawApp() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos); ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::Begin("Ninebot launcher", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
    ImGui::TextColored(m3e::CurrentPalette().primary, "九号仪表盘模拟器");
    m3e::Eyebrow("BES2003 仪表 / GD32 控制板");
    ImGui::Separator();
    if (ImGui::BeginTabBar("launcher_tabs")) {
        // The first tab is the default; each page owns one full-width scrolling region.
        if (ImGui::BeginTabItem("仪表控制")) {
            DrawRun();
            ImGui::BeginChild("dashboard_page", ImVec2(0, 0), ImGuiChildFlags_None);
            DrawOfflineControls();
            if (ImGui::CollapsingHeader("运行日志与启动命令")) DrawConsole(320);
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("固件配置")) {
            ImGui::BeginChild("firmware_page", ImVec2(0, 0), ImGuiChildFlags_None);
            ImGui::BeginDisabled(qemu != nullptr);
            DrawFiles(); DrawSettings();
            ImGui::EndDisabled();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("终端")) {
            ImGui::BeginChild("terminal_page", ImVec2(0, 0), ImGuiChildFlags_None);
            DrawTerminal();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("连接服务")) {
            ImGui::BeginChild("services_page", ImVec2(0, 0), ImGuiChildFlags_None);
            if (m3e::BeginCard("connection_services")) {
                m3e::Eyebrow("连接服务");
                ImGui::PushTextWrapPos(0);
                ImGui::TextDisabled("连接层级以实测为准；部分功能仍需独立工具，不能将数据收发等同完整应用服务。");
                ImGui::PopTextWrapPos();
                ImGui::Separator();
                ImGui::Text("WiFi 站点 / IP"); ImGui::SameLine();
                ImGui::TextDisabled("独立实验已验证认证、ARP/ICMP、RTCP；GUI 尚未接入");
                ImGui::Separator();
                ImGui::Text("胎压蓝牙"); ImGui::SameLine();
                ImGui::TextDisabled(cfg.tpms_controller ? "由模拟胎压控制器提供；仅两只传感器" : "可在固件配置页启用");
                ImGui::Separator();
                ImGui::Text("云盒天气"); ImGui::SameLine();
                ImGui::TextDisabled("温度/图标消息已验证；完整云服务未接入");
                ImGui::Separator();
                ImGui::Text("本机桌面投屏"); ImGui::SameLine();
                ImGui::TextDisabled("独立实验画面严重马赛克/可能超时；当前按钮尚未端到端验收。抓取桌面可能包含隐私，先关闭敏感窗口。仅QEMU本机通道。");
                const bool castResources = DesktopCastResourcesAvailable();
                const bool castRunning = desktopCastHelper && WaitForSingleObject(desktopCastHelper, 0) == WAIT_TIMEOUT;
                const bool castConfigured = qemu && !stopRequested && cfg.machine == nb::MACHINE_BES2003 &&
                    cfg.wifi_station && cfg.bridge && cfg.offline_controls && cfg.nsh_terminal &&
                    bridge && WaitForSingleObject(bridge, 0) == WAIT_TIMEOUT && !activeControlsPath.empty() && castResources;
                const bool stationListening = castConfigured && WifiStationListening();
                const std::wstring credentialDir = nb::DirNameOf(cfg.logpath).empty() ? exeDir : nb::DirNameOf(cfg.logpath);
                const bool castCredentials = nb::FileExistsW(nb::PathJoin(credentialDir, L"desktop-cast-credentials.json"));
                const bool castReady = castRunning || (stationListening && castCredentials);
                if (stationListening && !castCredentials)
                    ImGui::TextDisabled("需自备本机实验凭据JSON（ssid/psk），放在日志目录desktop-cast-credentials.json；不提供默认口令。");
                if (!castResources) ImGui::TextDisabled("缺少 Python、desktop_cast.py 或随附 ffmpeg.exe，试验不可用。");
                ImGui::BeginDisabled(!castReady);
                if (m3e::Button(castRunning ? "停止桌面投屏试验" : "开始桌面投屏试验", ImVec2(250, 36))) ToggleDesktopCast();
                ImGui::EndDisabled();
                if (castConfigured && !stationListening) ImGui::TextDisabled("QEMU station 尚未在 localhost:4607 监听；请检查启动状态与端口冲突。");
                if (!castRunning && !castReady) ImGui::TextDisabled("需运行 BES QEMU，并启用 WiFi 实验通道、VCU 桥、离线控制和 NuttShell。运行时不会自动启动 station helper。");
                ImGui::Separator();
                ImGui::Text("手机蓝牙 / 音频 / OTA"); ImGui::SameLine();
                ImGui::TextDisabled("未接入，不能模拟升级成功");
            }
            m3e::EndCard();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End(); ImGui::PopStyleVar();
}
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    wchar_t self[nb::MAXP]{}; GetModuleFileNameW(nullptr, self, nb::MAXP);
    exeDir = nb::DirNameOf(self); nb::InitLayout(exeDir); LoadConfig(); DetectPython();
    /* Packaged build: nothing has been configured yet, so look for images in
     * the bundled firmware\ folder and fill the only unambiguous matches.  A
     * wrong flash0 shows up as an immediate AP fault, so only files that are
     * actually named flash0 / flash1 are taken automatically. */
    if (cfg.machine == nb::MACHINE_BES2003 && !cfg.persistent_workspace &&
        cfg.flash0.empty() && nb::IsDirW(cfg.dir)) {
        Scan();
        if (cfg.flash0.empty())
            Note(L"未在 " + cfg.dir + L" 找到 flash0*.bin（16 MiB）。请把两片 NOR 命名为 "
                 L"flash0.bin / flash1.bin 放进该目录，或用“浏览”手动选择。");
    }

    SetProcessDPIAware();
    POINT point{}; GetCursorPos(&point);
    HMONITOR mon = MonitorFromPoint(point, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof(mi) }; GetMonitorInfoW(mon, &mi);
    RECT work = mi.rcWork;
    int w = std::max(720, (int)((work.right - work.left) * .88f));
    int h = std::max(600, (int)((work.bottom - work.top) * .88f));
    w = std::min(w, (int)(work.right - work.left)); h = std::min(h, (int)(work.bottom - work.top));
    WNDCLASSEXW wc{ sizeof(wc), CS_CLASSDC, WndProc, 0, 0, instance, nullptr, nullptr, nullptr, nullptr, L"NinebotM3Launcher", nullptr };
    RegisterClassExW(&wc);
    windowHandle = CreateWindowW(wc.lpszClassName, L"九号仪表盘模拟器 · 启动器", WS_OVERLAPPEDWINDOW,
        work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2,
        w, h, nullptr, nullptr, instance, nullptr);
    if (!windowHandle || !MakeDevice(windowHandle)) {
        MessageBoxW(nullptr, L"无法创建 Direct3D 11 图形设备", L"九号仪表盘模拟器", MB_ICONERROR);
        DropDevice(); if (windowHandle) DestroyWindow(windowHandle); UnregisterClassW(wc.lpszClassName, instance); return 1;
    }
    ShowWindow(windowHandle, show); UpdateWindow(windowHandle);
    IMGUI_CHECKVERSION(); ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); io.IniFilename = nullptr; io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImFont* chineseFont = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 18.0f, nullptr, io.Fonts->GetGlyphRangesChineseFull());
    if (chineseFont) io.FontDefault = chineseFont;
    ExpressionUI::ApplyTheme();
    ImGui_ImplWin32_Init(windowHandle); ImGui_ImplDX11_Init(device, context);
    MSG msg{}; bool done = false;
    while (!done) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg); DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;
        if (closeRequested && qemu && !stopRequested) Stop();
        Tick();
        if (closeRequested && !qemu) { DestroyWindow(windowHandle); continue; }
        ImGui_ImplDX11_NewFrame(); ImGui_ImplWin32_NewFrame(); ImGui::NewFrame();
        DrawApp(); ImGui::Render();
        if (target) {
            const float color[] = { .055f, .063f, .082f, 1.0f };
            context->OMSetRenderTargets(1, &target, nullptr); context->ClearRenderTargetView(target, color);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData()); swapChain->Present(1, 0);
        }
    }
    SaveConfig(); CloseRun();
    ImGui_ImplDX11_Shutdown(); ImGui_ImplWin32_Shutdown(); ImGui::DestroyContext();
    DropDevice(); DestroyWindow(windowHandle); UnregisterClassW(wc.lpszClassName, instance);
    return 0;
}
