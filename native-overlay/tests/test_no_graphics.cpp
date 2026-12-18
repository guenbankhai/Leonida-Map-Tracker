// The real overlay window when its picture cannot be made. It was shown all the same, with nothing in it:
// a white screen over the map (#8). No graphics device at all here first, then one without
// DirectComposition, as with Proton: the picture is then copied to the window. Everything stays off the screen.
//   leonida_no_graphics_verify.exe <assets folder>
#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include "../src/overlay_window.h"
#include "../src/vicehook_dyn.h"

namespace {
std::atomic<bool> g_device{false};
std::atomic<int> g_attempts{0};
std::atomic<int> g_compositionAsked{0};
HWND g_game = nullptr;
std::mutex g_mtx;
std::string g_notified;

HWND WINAPI fakeForeground() { return g_game; }  // nothing is taken from whoever uses the computer
BOOL WINAPI fakeSetForeground(HWND) { return TRUE; }

void pumpFor(double seconds, const std::function<bool()>& until = {}) {
    const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000.0);
    while (GetTickCount64() < end && !(until && until())) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(5);
    }
}
}  // namespace

// Found by the linker before the ones of Windows
extern "C" {
decltype(&GetForegroundWindow) __imp_GetForegroundWindow = fakeForeground;
decltype(&SetForegroundWindow) __imp_SetForegroundWindow = fakeSetForeground;
}
STDAPI DCompositionCreateDevice(IDXGIDevice*, REFIID, void** out) {  // never there, as under Wine
    ++g_compositionAsked;
    *out = nullptr;
    return E_NOTIMPL;
}
extern "C" HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE soft, UINT flags,
                                            const D3D_FEATURE_LEVEL* levels, UINT count, UINT sdk,
                                            ID3D11Device** device, D3D_FEATURE_LEVEL* level,
                                            ID3D11DeviceContext** ctx) {
    if (type == D3D_DRIVER_TYPE_HARDWARE) ++g_attempts;
    if (!g_device) return E_FAIL;
    const auto real = reinterpret_cast<decltype(&D3D11CreateDevice)>(
        GetProcAddress(LoadLibraryW(L"d3d11.dll"), "D3D11CreateDevice"));
    return real ? real(adapter, type, soft, flags, levels, count, sdk, device, level, ctx) : E_FAIL;
}

#define CHECK(expr) do { \
    if (!(expr)) { std::fprintf(stderr, "[FAIL] Line %d: %s\n", __LINE__, #expr); ++failures; } \
} while (0)

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    int failures = 0;
    const fs::path assets = argc > 1 ? argv[1] : "../assets";
    const fs::path base = fs::temp_directory_path() / "leonidanativemap_no_graphics_test";
    fs::remove_all(base);
    fs::create_directories(base);
    fs::copy(assets / "data", base / "data", fs::copy_options::recursive);
    // The list of what is near is on: the window is wanted without a map. The markers on the map are off.
    std::ofstream(base / "LeonidaNativeMap.ini") << "[overlay]\nui_language=en\nsetup_done=1\nshow_nearby_hud=1\n"
                                                    "overlay_enabled=0\ngame_pins=0\nminimap_blips=5\nminimap_blip_range=5000\n";

    vh::api().showNotification = [](const char* text) {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_notified = text;
    };
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"sgaWindowClass";
    RegisterClassW(&wc);
    g_game = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, -9000, -9000, 800, 450,
                             nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(g_game, SW_SHOWNOACTIVATE);

    lmap::SharedBridge bridge;
    lmap::PlayerTelemetry tel;
    tel.valid = true;
    bridge.updateTelemetry(tel);
    lmap::OverlayWindow overlay;
    overlay.start(wc.hInstance, base, &bridge);

    HWND window = nullptr;
    const auto shown = [&] {
        for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, L"LeonidaNativeMapOverlayWndClass", nullptr)) != nullptr;) {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == GetCurrentProcessId()) window = h;
        }
        return window && IsWindowVisible(window);
    };

    pumpFor(30.0, [] { return g_attempts.load() > 0; });
    CHECK(g_attempts > 0);
    pumpFor(1.5, shown);
    CHECK(window && !shown());  // nothing to show: the game stays in view

    bridge.toggleMenuRequested = true;
    pumpFor(0.5, shown);
    CHECK(!shown() && !bridge.menuOpen);  // an unseen menu would keep the keyboard
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        CHECK(g_notified.find("cannot be shown") != std::string::npos);  // said by the game's own message
    }

    uint64_t seen = 0;
    std::vector<lmap::SharedBridge::MinimapTarget> blips;
    pumpFor(2.5, [&] { return bridge.takeMinimapTargets(seen, blips) && !blips.empty(); });
    CHECK(blips.size() == 5);  // the game draws them: they need neither the window nor the map's markers

    pumpFor(9.0);
    CHECK(g_attempts <= 6);  // a graphics device made every two seconds for nothing would be felt

    g_device = true;  // a device, but still no DirectComposition: Proton
    pumpFor(17.0, shown);
    CHECK(shown());  // it comes back by itself
    CHECK(g_compositionAsked > 0);
    CHECK(window && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) == 0);  // copied to it
    bridge.toggleMenuRequested = true;
    pumpFor(1.0, [&] { return bridge.menuOpen.load(); });
    CHECK(bridge.menuOpen && shown());

    overlay.stop();
    DestroyWindow(g_game);
    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures == 0) std::printf("[PASS] No graphics: no window, no menu, blips kept; without DirectComposition the picture is copied\n");
    return failures ? 1 : 0;
}
