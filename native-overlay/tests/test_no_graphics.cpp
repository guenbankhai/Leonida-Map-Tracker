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
#include "../src/safe_file.h"
#include "../src/vicehook_dyn.h"

namespace {
std::atomic<bool> g_device{false};
std::atomic<int> g_attempts{0};
std::atomic<int> g_compositionAsked{0};
HWND g_game = nullptr;
std::atomic<HWND> g_foreground{nullptr};
std::mutex g_mtx;
std::string g_notified;

HWND WINAPI fakeForeground() { return g_foreground.load(); }
BOOL WINAPI fakeSetForeground(HWND window) {
    g_foreground.store(window);
    return TRUE;
}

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
    const fs::path base = fs::temp_directory_path() / "blipmap_no_graphics_test";
    fs::remove_all(base);
    fs::create_directories(base);
    fs::copy(assets / "data", base / "data", fs::copy_options::recursive);
    std::ofstream(base / "data" / "game_blip_types.txt", std::ios::app) << "ABCD 29114\n";
    // A legacy INI still publishes game pins with graphics unavailable.
    fs::copy(assets / "icons", base / "icons", fs::copy_options::recursive);
    std::ofstream(base / "BlipMap.ini") << "[overlay]\nui_language=en\n"
        "overlay_enabled=1\ngame_pins=0\nsource=gamersky\nminimap_blips=5\n";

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
    g_foreground.store(g_game);

    lmap::SharedBridge bridge;
    lmap::PlayerTelemetry tel;
    tel.valid = true;
    bridge.updateTelemetry(tel);
    lmap::OverlayWindow overlay;
    overlay.start(wc.hInstance, base, &bridge);

    HWND window = nullptr;
    const auto shown = [&] {
        for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, L"BlipMapOverlayWndClass", nullptr)) != nullptr;) {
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
    std::unordered_map<int, uint32_t> sprites;
    std::vector<lmap::SharedBridge::PinIcon> requested;
    uint64_t iconsVersion = 0;
    pumpFor(3.0, [&] { return bridge.takePinIconsAsked(iconsVersion, requested); });
    CHECK(iconsVersion != 0 && !requested.empty());
    CHECK(requested.size() == 16);
    bridge.setPinIconResult(iconsVersion, sprites, false);
    std::vector<lmap::SharedBridge::GamePinTarget> blips;
    lmap::PinBuildCounts counts;
    std::vector<lmap::SharedBridge::TargetChange> changes;
    bool incremental = false;
    const auto takeTargets = [&] { return bridge.takeGamePinTargets(seen, blips, counts, changes, incremental); };
    takeTargets();
    CHECK(blips.empty() && bridge.pinTargetsLoad.load() == 0);
    bridge.finishLoad(1, std::nullopt);  // stand in for the game script finishing the load
    pumpFor(2.5, [&] { return takeTargets() && !blips.empty(); });
    CHECK(blips.size() > 5);
    CHECK(counts.mode == 1 && counts.target == blips.size());
    CHECK(std::all_of(blips.begin(), blips.end(), [](const auto& pin) { return pin.mapGenieId > 0; }));

    std::unordered_set<uint32_t> customSprites;
    for (const auto& icon : requested) {
        const auto sprite = 0x91810000u + static_cast<uint32_t>(customSprites.size());
        for (int category : icon.catIds) sprites.emplace(category, sprite);
        customSprites.insert(sprite);
    }
    CHECK(sprites.size() == 37);
    bridge.setPinIconResult(iconsVersion, sprites, true);
    const auto allCustom = [&] {
        return !blips.empty() && std::all_of(blips.begin(), blips.end(),
            [&](const auto& pin) { return customSprites.contains(pin.sprite); });
    };
    pumpFor(2.5, [&] { return takeTargets() && allCustom(); });
    CHECK(counts.mode == 1 && allCustom());

    // Feed the real overlay a Loot mapping limited to this fixture.
    // An absent load scan must retain the previous duplicate until a complete retry.
    const lmap::ProbeBlip lootStock{1, 0, 0, 0xABCDu, -2244.16f, -5271.33f, 5.0f, true};
    bridge.pushStockBlips(1, {lootStock});
    pumpFor(2.5, [&] { return takeTargets() && counts.dupes == 1; });
    CHECK(counts.dupes == 1);
    CHECK(std::none_of(blips.begin(), blips.end(), [](const auto& pin) { return pin.mapGenieId == 1091917; }));
    bridge.finishLoad(2, std::nullopt);
    pumpFor(2.5, [&] { return takeTargets() && bridge.pinTargetsLoad.load() == 2; });
    CHECK(bridge.pinTargetsLoad.load() == 2 && counts.dupes == 1);
    bridge.pushStockBlips(2, {});
    pumpFor(2.5, [&] { return takeTargets() && counts.dupes == 0; });
    CHECK(counts.dupes == 0);
    CHECK(std::any_of(blips.begin(), blips.end(), [](const auto& pin) { return pin.mapGenieId == 1091917; }));

    pumpFor(9.0);
    CHECK(g_attempts <= 6);  // a graphics device made every two seconds for nothing would be felt

    g_device = true;  // a device, but still no DirectComposition: Proton
    pumpFor(17.0, [] { return g_compositionAsked > 0; });
    CHECK(g_compositionAsked > 0);
    bridge.toggleMenuRequested = true;
    pumpFor(3.0, [&] { return bridge.menuOpen.load() && shown(); });
    CHECK(bridge.menuOpen && shown());
    CHECK(window && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) == 0);  // copied to it
    bridge.toggleMenuRequested = true;
    pumpFor(2.0, [&] { return !bridge.menuOpen.load(); });
    CHECK(!bridge.menuOpen);
    std::string ini;
    const auto savedIni = [&] {
        return lmap::readWholeFile(base / "BlipMap.ini", ini) == lmap::FileRead::Read &&
               ini.find("game_pins") == std::string::npos;
    };
    pumpFor(2.5, savedIni);
    CHECK(savedIni());

    overlay.stop();
    DestroyWindow(g_game);
    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures == 0) std::printf("[PASS] No graphics: no window, no menu, blips kept; without DirectComposition the picture is copied\n");
    return failures ? 1 : 0;
}
