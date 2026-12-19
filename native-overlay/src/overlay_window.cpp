#include "overlay_window.h"
#include "background_writer.h"
#include "event_work.h"
#include "blip_pool_win.h"
#include "focus_probe_win.h"
#include "safe_file.h"
#include "game_pin_icons.h"
#include "game_build.h"
#include "collect_notice.h"
#include "overlay_style.h"
#include "key_conflicts.h"
#include "vicehook_dyn.h"
#include <windowsx.h>
#include <shellapi.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <unordered_map>

namespace lmap {

namespace {
constexpr wchar_t kOverlayClassName[] = L"BlipMapOverlayWndClass";

struct FindGameCtx {
    DWORD pid = 0;
    HWND exclude = nullptr;
    HWND sgaMatch = nullptr;
    HWND bestFallback = nullptr;
    LONG bestArea = 0;
};

BOOL CALLBACK enumWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindGameCtx*>(lParam);
    if (hwnd == ctx->exclude || !IsWindowVisible(hwnd)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) return TRUE;

    wchar_t cls[128] = {};
    GetClassNameW(hwnd, cls, 128);
    if (_wcsicmp(cls, L"sgaWindowClass") == 0) {
        ctx->sgaMatch = hwnd;
        return FALSE;
    }
    if (wcscmp(cls, kOverlayClassName) == 0 || wcsstr(cls, L"ViceHook") != nullptr ||
        wcsstr(cls, L"Leonida") != nullptr) return TRUE;

    RECT rc{};
    if (GetClientRect(hwnd, &rc)) {
        LONG area = (rc.right - rc.left) * (rc.bottom - rc.top);
        if (area > ctx->bestArea && (rc.right - rc.left) >= 640 && (rc.bottom - rc.top) >= 360) {
            ctx->bestArea = area;
            ctx->bestFallback = hwnd;
        }
    }
    return TRUE;
}
}  // namespace

std::vector<std::filesystem::path> possibleGameDirs() {
    std::vector<std::filesystem::path> dirs;
    std::error_code ec;
    wchar_t exe[MAX_PATH * 2] = {};
    const DWORD len = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    if (len > 0 && len < std::size(exe)) dirs.push_back(std::filesystem::path(exe).parent_path());
    dirs.push_back(std::filesystem::current_path(ec));
    int count = 0;
    if (LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &count)) {
        for (int i = 1; i < count; ++i) {
            const std::filesystem::path arg(args[i]);
            if (std::filesystem::is_directory(arg, ec)) dirs.push_back(arg);
            else if (std::filesystem::is_regular_file(arg, ec)) dirs.push_back(arg.parent_path());
        }
        LocalFree(args);
    }
    return dirs;
}

void OverlayWindow::start(HINSTANCE hInst, const std::filesystem::path& baseDir, SharedBridge* bridge) {
    if (m_running.exchange(true)) return;
    m_hInst = hInst;
    m_bridge = bridge;
    m_state.baseDir = baseDir;
    m_state.iniPath = baseDir / "BlipMap.ini";

    m_cleanupDone.store(false, std::memory_order_release);
    m_thread = std::thread([this]() { threadMain(); });
}

void OverlayWindow::stop(bool insideDllMain) {
    if (m_running.exchange(false) && m_hwnd) {
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
    }
    if (insideDllMain) {
        for (int i = 0; i < 100 && !m_cleanupDone.load(std::memory_order_acquire); ++i) {
            Sleep(5);
        }
        if (m_thread.joinable()) m_thread.detach();
    } else {
        if (m_thread.joinable()) m_thread.join();
    }
}

HWND OverlayWindow::findGameWindow() const {
    if (m_gameHwnd && IsWindow(m_gameHwnd) && IsWindowVisible(m_gameHwnd)) {
        return m_gameHwnd;
    }
    FindGameCtx ctx{};
    ctx.pid = GetCurrentProcessId();
    ctx.exclude = m_hwnd;
    EnumWindows(enumWindowsProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.sgaMatch ? ctx.sgaMatch : ctx.bestFallback;
}

bool OverlayWindow::createOverlayHwnd() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndProcStatic;
    wc.hInstance = m_hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kOverlayClassName;

    if (!m_wndClass) {  // a second window (copy mode) uses the same class
        m_wndClass = RegisterClassExW(&wc);
        if (!m_wndClass && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            vh::log("RegisterClassExW failed: %lu", GetLastError());
            return false;
        }
    }

    m_hwnd = CreateWindowExW(overlayExStyle(false, m_copyMode), kOverlayClassName, L"BlipMapOverlay",
                             WS_POPUP, 0, 0, m_width, m_height,
                             nullptr, nullptr, m_hInst, this);
    if (m_hwnd) applyOverlayStyle(m_hwnd, false, m_copyMode);
    return m_hwnd != nullptr;
}

bool OverlayWindow::initGraphics(int width, int height) {
    if (createGraphics(width, height)) return m_graphicsSeen = true;
    releaseGraphics();  // nothing half made is ever drawn with
    if (!m_copyMode && m_compositionMissing) {
        vh::log("Overlay: no DirectComposition here (Wine or Proton?), the picture is copied to the window instead");
        if (switchToCopyMode() && createGraphics(width, height)) return m_graphicsSeen = true;
        releaseGraphics();
    }
    return false;
}

bool OverlayWindow::switchToCopyMode() {
    releaseGraphics();
    m_copyMode = true;
    if (m_hwnd) {
        m_replacingWindow = true;
        DestroyWindow(m_hwnd);
        m_replacingWindow = false;
        m_hwnd = nullptr;
    }
    m_visible = false;
    return createOverlayHwnd();
}

bool OverlayWindow::createGraphics(int width, int height) {
    releaseGraphics();
    m_width = std::max(64, width);
    m_height = std::max(64, height);

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL outLevel{};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   levels, 2, D3D11_SDK_VERSION,
                                   &m_d3dDevice, &outLevel, &m_d3dCtx);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                               levels, 2, D3D11_SDK_VERSION,
                               &m_d3dDevice, &outLevel, &m_d3dCtx);
        if (FAILED(hr)) return false;
    }

    if (FAILED(m_d3dDevice.As(&m_dxgiDevice))) return false;
    m_compositionMissing = false;
    if (!m_copyMode) {
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
        if (FAILED(m_dxgiDevice->GetAdapter(&adapter))) return false;
        if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;

        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = static_cast<UINT>(m_width);
        scDesc.Height = static_cast<UINT>(m_height);
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.SampleDesc.Count = 1;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 2;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        scDesc.Scaling = DXGI_SCALING_STRETCH;
        scDesc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        m_swapChainFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        if (FAILED(factory->CreateSwapChainForComposition(m_dxgiDevice.Get(), &scDesc, nullptr, &m_swapChain))) {
            scDesc.Flags = 0;
            m_swapChainFlags = 0;
            if (FAILED(factory->CreateSwapChainForComposition(m_dxgiDevice.Get(), &scDesc, nullptr, &m_swapChain))) {
                m_compositionMissing = true;
                return false;
            }
        }

        if (m_swapChainFlags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
            Microsoft::WRL::ComPtr<IDXGISwapChain2> sc2;
            if (SUCCEEDED(m_swapChain.As(&sc2))) {
                sc2->SetMaximumFrameLatency(1);
                m_frameLatencyWaitable = sc2->GetFrameLatencyWaitableObject();
            }
        }

        m_compositionMissing = true;  // until the last step of it
        if (FAILED(DCompositionCreateDevice(m_dxgiDevice.Get(), IID_PPV_ARGS(&m_dcompDevice)))) return false;
        if (FAILED(m_dcompDevice->CreateTargetForHwnd(m_hwnd, TRUE, &m_dcompTarget))) return false;
        if (FAILED(m_dcompDevice->CreateVisual(&m_dcompVisual))) return false;
        m_dcompVisual->SetContent(m_swapChain.Get());
        m_dcompTarget->SetRoot(m_dcompVisual.Get());
        m_dcompDevice->Commit();
        m_compositionMissing = false;
    }

    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                 &opts, reinterpret_cast<void**>(m_d2dFactory.GetAddressOf())))) return false;
    if (FAILED(m_d2dFactory->CreateDevice(m_dxgiDevice.Get(), &m_d2dDevice))) return false;
    if (FAILED(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_d2dCtx))) return false;

    if (!(m_copyMode ? createCopyTargets(m_width, m_height) : resizeSwapChain(m_width, m_height))) return false;

    m_icons.init(m_state.baseDir, m_d2dCtx.Get());
    return m_ui.init(m_d2dFactory.Get(), m_d2dCtx.Get());
}

bool OverlayWindow::resizeSwapChain(int width, int height) {
    if (m_copyMode) return createCopyTargets(width, height);
    m_redraw.reset();
    if (!m_swapChain || !m_d2dCtx) return false;
    m_width = std::max(64, width);
    m_height = std::max(64, height);

    m_d2dCtx->SetTarget(nullptr);
    m_d2dTarget.Reset();

    if (FAILED(m_swapChain->ResizeBuffers(2, static_cast<UINT>(m_width), static_cast<UINT>(m_height),
                                          DXGI_FORMAT_B8G8R8A8_UNORM, m_swapChainFlags))) return false;

    Microsoft::WRL::ComPtr<IDXGISurface> surface;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;

    UINT dpi = GetDpiForWindow(m_hwnd);
    if (dpi < 72 || dpi > 384) dpi = 96;
    m_dpi = static_cast<float>(dpi);

    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        m_dpi, m_dpi);
    if (FAILED(m_d2dCtx->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &m_d2dTarget))) return false;

    m_d2dCtx->SetTarget(m_d2dTarget.Get());
    m_d2dCtx->SetDpi(m_dpi, m_dpi);
    return true;
}

namespace {
void releaseCopyBitmap(HDC& dc, HBITMAP& bitmap, HGDIOBJ& old, void*& bits) {
    if (dc && old) SelectObject(dc, old);
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
    dc = nullptr;
    bitmap = nullptr;
    old = nullptr;
    bits = nullptr;
}
}  // namespace

bool OverlayWindow::createCopyTargets(int width, int height) {
    m_redraw.reset();
    if (!m_d3dDevice || !m_d2dCtx) return false;
    m_width = std::max(64, width);
    m_height = std::max(64, height);

    m_d2dCtx->SetTarget(nullptr);
    m_d2dTarget.Reset();
    m_copyTexture.Reset();
    m_copyStaging.Reset();
    releaseCopyBitmap(m_copyDc, m_copyBitmap, m_copyOldBitmap, m_copyBits);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(m_width);
    td.Height = static_cast<UINT>(m_height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_d3dDevice->CreateTexture2D(&td, nullptr, &m_copyTexture))) return false;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(m_d3dDevice->CreateTexture2D(&td, nullptr, &m_copyStaging))) return false;

    Microsoft::WRL::ComPtr<IDXGISurface> surface;
    if (FAILED(m_copyTexture.As(&surface))) return false;

    UINT dpi = GetDpiForWindow(m_hwnd);
    if (dpi < 72 || dpi > 384) dpi = 96;
    m_dpi = static_cast<float>(dpi);

    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        m_dpi, m_dpi);
    if (FAILED(m_d2dCtx->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &m_d2dTarget))) return false;
    m_d2dCtx->SetTarget(m_d2dTarget.Get());
    m_d2dCtx->SetDpi(m_dpi, m_dpi);

    // The window's copy: premultiplied BGRA, top row first, as UpdateLayeredWindow wants it
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = m_width;
    bi.bmiHeader.biHeight = -m_height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    m_copyDc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    if (!m_copyDc) return false;
    m_copyBitmap = CreateDIBSection(m_copyDc, &bi, DIB_RGB_COLORS, &m_copyBits, nullptr, 0);
    if (!m_copyBitmap || !m_copyBits) return false;
    m_copyOldBitmap = SelectObject(m_copyDc, m_copyBitmap);
    return true;
}

bool OverlayWindow::presentCopy() {
    if (!m_copyTexture || !m_copyStaging || !m_copyBits || !m_hwnd) return false;
    m_d3dCtx->CopyResource(m_copyStaging.Get(), m_copyTexture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_d3dCtx->Map(m_copyStaging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const size_t rowBytes = static_cast<size_t>(m_width) * 4;
    auto* dst = static_cast<uint8_t*>(m_copyBits);
    const auto* src = static_cast<const uint8_t*>(mapped.pData);
    for (int y = 0; y < m_height; ++y) {
        std::memcpy(dst + static_cast<size_t>(y) * rowBytes, src + static_cast<size_t>(y) * mapped.RowPitch, rowBytes);
    }
    m_d3dCtx->Unmap(m_copyStaging.Get(), 0);

    POINT from{0, 0};
    SIZE size{m_width, m_height};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    static int failures = 0;
    if (!UpdateLayeredWindow(m_hwnd, nullptr, nullptr, &size, m_copyDc, &from, 0, &blend, ULW_ALPHA) && failures++ < 3) {
        vh::log("Overlay: the picture could not be given to the window (%lu)", GetLastError());
    }
    return true;
}

void OverlayWindow::releaseGraphics() {
    m_ui.shutdown();
    m_icons.shutdown();
    if (m_frameLatencyWaitable) {
        CloseHandle(m_frameLatencyWaitable);
        m_frameLatencyWaitable = nullptr;
    }
    m_swapChainFlags = 0;
    m_latencyTokenConsumed = false;
    m_d2dTarget.Reset();
    m_copyTexture.Reset();
    m_copyStaging.Reset();
    releaseCopyBitmap(m_copyDc, m_copyBitmap, m_copyOldBitmap, m_copyBits);
    m_d2dCtx.Reset();
    m_d2dDevice.Reset();
    m_d2dFactory.Reset();
    m_dcompVisual.Reset();
    m_dcompTarget.Reset();
    m_dcompDevice.Reset();
    m_swapChain.Reset();
    m_dxgiDevice.Reset();
    m_d3dCtx.Reset();
    m_d3dDevice.Reset();
}

void OverlayWindow::setMenuMode(bool open) {
    if (m_state.menuOpen == open) return;
    if (open && !graphicsReady()) {  // an unseen menu would keep the keyboard
        if (!m_graphicsSeen) vh::notify(MapDataStore::wideToUtf8(m_state.texts.text("game.no_graphics")));
        return;
    }
    const bool restoreGameFocus = !open && GetForegroundWindow() == m_hwnd;
    if (!open) {
        const bool wasDragging = m_input.draggingPanel();
        m_input.onLButtonUp(m_state);
        if (GetCapture() == m_hwnd) ReleaseCapture();
        if (!wasDragging) m_state.saveConfig();
        m_state.popupPreviewRect = {};
    }
    m_state.menuOpen = open;
    m_redraw.reset();
    m_state.keyCapture = -1;
    if (m_bridge) {
        m_bridge->menuOpen.store(open, std::memory_order_release);
    }

    if (!m_hwnd) return;
    applyOverlayStyle(m_hwnd, open, m_copyMode);
    if (open) {
        ShowWindow(m_hwnd, SW_SHOW);
        SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
        SetForegroundWindow(m_hwnd);
        SetFocus(m_hwnd);
        m_visible = true;
    } else {
        SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        if (restoreGameFocus && m_gameHwnd && IsWindow(m_gameHwnd)) {
            SetForegroundWindow(m_gameHwnd);
        }
    }
}

void OverlayWindow::syncToGameWindow() {
    m_gameHwnd = findGameWindow();
    if (!m_gameHwnd || !m_hwnd) return;

    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    bool ourProcActive = (fgPid == GetCurrentProcessId()) && !IsIconic(m_gameHwnd);

    if (m_state.menuOpen && (!ourProcActive || fg != m_hwnd)) {
        setMenuMode(false);
    }

    const bool needDraw = overlayHasPicture(m_state, m_screenFaded);
    // Without its graphics the window is not see-through but white, over the whole game (Proton, #8)
    bool shouldShow = ourProcActive && needDraw && graphicsReady();
    if (shouldShow != m_visible) {
        ShowWindow(m_hwnd, shouldShow ? (m_state.menuOpen ? SW_SHOW : SW_SHOWNOACTIVATE) : SW_HIDE);
        m_visible = shouldShow;
    }
    if (!ourProcActive || (!shouldShow && !m_state.nativeMap.active)) return;

    RECT cr{};
    if (!GetClientRect(m_gameHwnd, &cr)) return;
    POINT tl{cr.left, cr.top};
    POINT br{cr.right, cr.bottom};
    ClientToScreen(m_gameHwnd, &tl);
    ClientToScreen(m_gameHwnd, &br);

    int w = std::max(64, static_cast<int>(br.x - tl.x));
    int h = std::max(64, static_cast<int>(br.y - tl.y));

    RECT cur{};
    GetWindowRect(m_hwnd, &cur);
    if (cur.left != tl.x || cur.top != tl.y || (cur.right - cur.left) != w || (cur.bottom - cur.top) != h) {
        SetWindowPos(m_hwnd, HWND_TOPMOST, tl.x, tl.y, w, h,
                     SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    const UINT dpi = GetDpiForWindow(m_hwnd);
    if (w != m_width || h != m_height) {
        if (!resizeSwapChain(w, h)) releaseGraphics();
    } else if (dpi >= 72 && dpi <= 384 && dpi != m_dpi) {
        m_dpi = static_cast<float>(dpi);
        m_redraw.reset();
    }
}

void OverlayWindow::threadMain() {
    struct DoneGuard {
        std::atomic<bool>& flag;
        SingleInstance& instance;
        ~DoneGuard() {
            instance.release();
            flag.store(true, std::memory_order_release);
        }
    } doneGuard{m_cleanupDone, m_instance};

    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    BackgroundWriter writer;
    m_state.data.writer = &writer;
    struct WriterScope {
        MapDataStore& data;
        ~WriterScope() { data.writer = nullptr; }
    } writerScope{m_state.data};
    m_state.cfg.load(m_state.iniPath, &writer);
    m_state.cfg.resolveLanguage(m_state.langDir());
    m_state.texts.load(m_state.langDir(), m_state.cfg.uiLanguage);
    if (m_bridge) {
        m_bridge->publishHotkeys(m_state.cfg);
        m_bridge->perf.enabled = m_state.cfg.perfLog;
    }
    m_state.data.loadAll(m_state.baseDir);
    std::unordered_map<uint32_t, int> categoriesBySprite;
    {
        std::ifstream types(m_state.baseDir / "data" / "game_blip_types.txt");
        uint32_t sprite = 0;
        int category = 0;
        while (types >> std::hex >> sprite >> std::dec >> category) {
            const auto cat = m_state.data.mapgenie.catIdToIndex.find(category);
            if (sprite != 0 && cat != m_state.data.mapgenie.catIdToIndex.end() &&
                m_state.data.mapgenie.categories[cat->second].pinMode == Config::kServicesPinMode) {
                categoriesBySprite.emplace(sprite, category);
            }
        }
    }
    std::unordered_set<uint32_t> probeKnownSprites;
    bool probeFileWritten = false;
    if (m_state.cfg.blipProbe) {
        std::ifstream spriteFile(m_state.baseDir.parent_path().parent_path() / "scripts" / "lib" / "game_ui_sprites.luau");
        std::string sprites((std::istreambuf_iterator<char>(spriteFile)), std::istreambuf_iterator<char>());
        for (size_t at = sprites.find("0x"); at != std::string::npos; at = sprites.find("0x", at + 2)) {
            probeKnownSprites.insert(static_cast<uint32_t>(std::strtoul(sprites.c_str() + at + 2, nullptr, 16)));
        }
    }
    // The live pool supplies this set on startup, load and manual resync.
    std::unordered_set<int64_t> gameDupes;
    std::vector<ProbeBlip> gameServiceBlips;
    double dupeOffsetX = m_state.cfg.offsetWx, dupeOffsetY = m_state.cfg.offsetWy;
    double pauseProbeDueSec = 0.0;

    m_state.data.applyMarkerLanguage(m_state.baseDir / "data", m_state.cfg.uiLanguage);
    auto items = std::make_shared<GameItemMap>();
    const bool hasGameItems = items->load(m_state.baseDir / "data" / "game_items.txt");
    const GameItemMap& gameItems = *items;
    if (m_bridge) m_bridge->gameSyncEnabled.store(m_state.cfg.gameSync, std::memory_order_relaxed);
    LearnedItems learnedItems;
    constexpr double kLearnMaxDist = 25.0;  // a farther match ticks the marker but is not remembered
    learnedItems.load(m_state.baseDir / "learned_items.txt", &writer);
    vh::log("Game sync: %zu known items, %zu learnt by position, %s", gameItems.items().size(),
            learnedItems.size(), m_state.cfg.gameSync ? "enabled" : "disabled in settings");
    std::vector<uint32_t> foundHashes;
    std::vector<std::string> foundKeys;
    GameSyncResolver gameSyncResolver;
    std::vector<SharedBridge::FoundAt> foundAt;
    int positionMarked = 0;
    bool pinsDirty = true;
    uint64_t seenGameLoads = 0, gameLoads = 0, seenCollected = 0, seenFilters = 0, seenConfig = 0;
    int seenCap = -1;
    std::vector<MapDataStore::NearbyMarker> pinCandidates;
    // Research (cursor_probe=1): while the map is open, five times a second, the floats of the map
    // camera and map manager objects that changed, with the mouse position, to cursor_probe.txt
    constexpr size_t kProbeBytes = 0x1000;
    std::vector<float> probeCam(kProbeBytes / 4), probeMgr(kProbeBytes / 4), probePrevCam, probePrevMgr;
    std::ofstream probeOut;
    double probeNextSec = 0.0;
    int probeLines = 0;
    if (m_state.cfg.cursorProbe >= 2) {
        probeOut.open(m_state.baseDir / "cursor_probe.txt", std::ios::trunc);
        vh::log("Cursor probe: writing cursor_probe.txt while the map is open");
    }
    // Game pins: the game's own text for each MapGenie category (data/game_pins.txt), and the
    // MapGenie icons of the shown pin mode, made map sprites by the script thread
    std::unordered_map<int, uint32_t> pinLabels;
    {
        std::ifstream f(m_state.baseDir / "data" / "game_pins.txt");
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream fields(line);
            int id = 0;
            std::string hex;
            if (fields >> id >> hex) pinLabels[id] = static_cast<uint32_t>(std::strtoul(hex.c_str(), nullptr, 16));
        }
    }
    std::unordered_map<int, uint32_t> pinSprites;
    std::array<std::vector<SharedBridge::PinIcon>, 3> modeIcons;
    {
        RgbaImage pinAtlas;
        if (decodePngRgba(m_state.baseDir / "icons" / "mapgenie_atlas.png", pinAtlas)) {
            for (int mode = 0; mode < static_cast<int>(modeIcons.size()); ++mode)
                modeIcons[mode] = cutPinIcons(m_state.data.mapgenie, mode, pinAtlas);
        } else {
            vh::log("Game pins: icons/mapgenie_atlas.png could not be read, the pins keep the game's icon");
        }
    }
    int pinIconMode = -1;
    uint64_t pinIconAsked = 0;
    vh::log("Game pins: %zu category names", pinLabels.size());
    PinFallbackRules iconRules;
    if (!iconRules.load(m_state.baseDir / "data" / "minimap_icons.txt")) iconRules.loadDefaults();
    vh::log("Game pins: %zu fallback icon rule(s)", iconRules.rules().size());
    if (m_bridge) {
        m_mapCam.init(m_bridge->gameBase, m_bridge->gameVersion);
        m_bridge->gameItems = items;
        for (const auto& [sprite, category] : categoriesBySprite) m_bridge->serviceSprites.insert(sprite);
        m_bridge->targetMarkerEnabled.store(m_state.cfg.targetMarker && m_state.cfg.overlayEnabled);
        m_bridge->popupDistanceNeeded.store(m_state.cfg.pinInfo == PinInfo::Full && m_state.cfg.overlayEnabled);
        m_bridge->startupReady.store(true, std::memory_order_release);
    }
    if (trueKeysIn(possibleGameDirs())) {
        const std::string shared = keysSharedWithTrueKeys(m_state.cfg);
        vh::log("TrueKeys is installed, keys used by both mods: %s", shared.empty() ? "none" : shared.c_str());
    }
    m_input.setCallbacks([this](bool open) { setMenuMode(open); });

    const auto stopping = [this] {
        if (m_bridge && m_instance.stopAsked()) m_bridge->shutdownRequested.store(true, std::memory_order_release);
        return !m_running.load() || (m_bridge && m_bridge->shutdownRequested.load());
    };
    for (int i = 0; i < 150 && !stopping(); ++i) {
        m_gameHwnd = findGameWindow();
        if (m_gameHwnd) break;
        Sleep(100);
    }
    if (stopping()) {
        CoUninitialize();
        return;
    }

    m_copyMode = m_state.cfg.overlayCopy;  // forced by the .ini, to try that mode on Windows
    if (!createOverlayHwnd()) {
        CoUninitialize();
        return;
    }

    RECT cr{};
    int initW = 1920, initH = 1080;
    if (m_gameHwnd && GetClientRect(m_gameHwnd, &cr)) {
        initW = std::max(640, static_cast<int>(cr.right - cr.left));
        initH = std::max(360, static_cast<int>(cr.bottom - cr.top));
    }

    if (!initGraphics(initW, initH)) vh::log("Overlay: the graphics could not be prepared, no map or menu from this mod until they are");

    vh::log("BlipMap overlay ready (%dx%d, DPI=%.0f, waitable=%d, copy=%d, syncDelay=%dms). Menu=%s",
            m_width, m_height, m_dpi, m_frameLatencyWaitable ? 1 : 0, m_copyMode ? 1 : 0, m_state.cfg.syncDelayMs,
            m_state.cfg.menuKeyName.c_str());

    auto lastTime = std::chrono::steady_clock::now();
    MapProjectionExtent projectionExtent;
    bool mapCursorLogged = false;  // for this opening of the map
    int mapCursorLines = 0;
    float loggedProjectionW = 0.0f, loggedProjectionH = 0.0f;
    MSG msg{};
    // Between two looks at a still map. A plain Sleep can last 16 ms: the first frame of a move would be late
    HANDLE shortWait = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    long drawn = 0, leftAsIs = 0;
    int drawLogs = 0;
    uint64_t livePinVersion = 0, publishedConfig = 0;
    std::unordered_map<int64_t, uint32_t> livePinHandles;
    std::unordered_map<uint32_t, MarkerRef> markersByHandle;
    bool hoverModeLogged = false;
    NativeMapSnapshot projectedMap;
    int projectedWidth = 0, projectedHeight = 0;
    float projectedDpi = 0;
    double projectedOffsetX = 0, projectedOffsetY = 0;
    double mapOpenSec = 0.0;
    std::unique_ptr<FocusProbe> focusProbe;
    if (m_state.cfg.focusProbe) {
        if (m_bridge && m_bridge->gameBase && m_bridge->gameVersion == kKnownGameBuild) {
            focusProbe = std::make_unique<FocusProbe>();
        } else {
            vh::log("Focus probe: unsupported game build");
        }
    }
    const auto overlayOpen = [this] {  // the window is over the game anyway
        return m_state.nativeMap.active || m_state.menuOpen;
    };
    bool targetPickDirty = true;
    double perfReportSec = 0.0;
    TargetWaypoint lastTargetWaypoint;
    std::optional<TargetMarkerWorld> publishedTarget;
    uint64_t targetRevision = 0;
    int targetPinMode = -1;
    AutoSyncDelay autoSync;
    bool frameGen = false;
    double frameGenCheckSec = 0.0;

    // Less and less often, up to a minute: a system that cannot show the overlay would make a device each time for nothing
    constexpr double kGraphicsWaitSec = 2.0, kGraphicsMaxWaitSec = 60.0;
    double graphicsWaitSec = kGraphicsWaitSec, graphicsRetrySec = 0.0, progressRetrySec = 0.0;
    bool oldCopyTold = false;
    double oldCopyNextSec = 0.0;
    if (m_bridge) m_state.unsupportedGame = unsupportedGameBuild(m_bridge->gameVersion);

    while (!stopping()) {
        // Wait for previous flip scanout BEFORE sampling camera so our matrix timestamp has minimal jitter
        if (m_visible && m_frameLatencyWaitable && !m_latencyTokenConsumed) {
            if (WaitForSingleObjectEx(m_frameLatencyWaitable, 50, TRUE) == WAIT_OBJECT_0) {
                m_latencyTokenConsumed = true;
            }
        }

        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                m_running.store(false);
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!m_running.load()) break;

        auto now = std::chrono::steady_clock::now();
        double nowSec = std::chrono::duration<double>(now.time_since_epoch()).count();
        double dt = std::chrono::duration<double>(now - lastTime).count();
        dt = std::clamp(dt, 0.001, 0.05);
        lastTime = now;
        if (m_bridge && m_bridge->perf.enabled) {
            if (perfReportSec == 0.0) perfReportSec = nowSec + 10.0;
            if (nowSec >= perfReportSec) {
                m_bridge->perf.report();
                perfReportSec = nowSec + 10.0;
            }
        }

        // Read the live native world map camera with tear-free check + latency compensation
        if (m_state.cfg.autoSync) {
            if (nowSec >= frameGenCheckSec) {
                frameGen = frameGenLoaded();
                frameGenCheckSec = nowSec + 2.0;
            }
            if (autoSync.update(nowSec, m_mapCam.gameFrameSec(), m_mapCam.gameFrameSamples(), frameGen)) {
                m_state.autoSyncDelayMs = autoSync.valueMs();
                vh::log("Auto sync delay: %d ms (game frame %.1f ms, frame generation library %s)",
                        autoSync.valueMs(), m_mapCam.gameFrameSec() * 1000.0, frameGen ? "loaded" : "not loaded");
            }
        }
        const bool wasMapOpen = m_state.nativeMap.active;
        m_mapCam.pollSynced(nowSec, m_state.syncDelayMs(), m_state.nativeMap);
        const bool mapOpen = m_state.nativeMap.active;
        const bool mapClosed = wasMapOpen && !mapOpen;
        if (mapClosed) setMenuMode(false);
        if (m_bridge) {
            m_bridge->scanServiceBlips.store(m_state.cfg.pinMode == Config::kServicesPinMode, std::memory_order_relaxed);
            if (mapClosed) {
                m_bridge->toggleMenuRequested.store(false, std::memory_order_relaxed);
                m_bridge->nativeMapCloses.fetch_add(1, std::memory_order_release);
            }
            m_bridge->nativeMapOpen.store(mapOpen, std::memory_order_release);
            const auto resyncStatus = m_bridge->resync.status(GetTickCount64());
            if (resyncStatus == ResyncStatus::Done && m_state.resyncStatus != ResyncStatus::Done) {
                vh::notify(MapDataStore::wideToUtf8(m_state.texts.text("ui.resync_done")));
            }
            m_state.resyncStatus = resyncStatus;

            if (m_state.cfg.blipProbe && m_bridge->gameBase && m_bridge->gameVersion == kKnownGameBuild && mapOpen) {
                if (!wasMapOpen) pauseProbeDueSec = nowSec + 0.5;  // Give the pause map time to populate.
                if (pauseProbeDueSec != 0.0 && nowSec >= pauseProbeDueSec) {
                    pauseProbeDueSec = 0.0;
                    BlipPoolHeader header;
                    size_t alive = 0;
                    uint32_t unreadable = 0;
                    const auto result = readBlipPool(reinterpret_cast<uintptr_t>(m_bridge->gameBase) + kBlipPoolRva,
                                                     &header, nullptr, kBlipPoolMaxCount, &alive, &unreadable);
                    if (result == PoolRead::Ok) {
                        vh::log("Blip probe: pause map open, %zu alive blips (%u slots unreadable)", alive, unreadable);
                    } else {
                        vh::log("Blip probe: pause map open, %s", blipPoolError(result));
                    }
                }
            }
        }

        // Game progress sync: hashes found by the script thread's scan. 'p' items come without a
        // position when they were already found at load: only their learnt marker, or a whole pool
        // the game reports complete, can be ticked then.
        if (m_bridge) {
            if (auto state = m_bridge->takeSyncState()) {
                writer.submit(m_state.baseDir / "sync_state.txt", std::move(*state));
            }
            foundHashes.clear();
            foundAt.clear();
            std::optional<GameAnswers> snapshot;
            std::optional<std::vector<ProbeBlip>> loadBlips;
            const auto load = m_bridge->takeSyncUpdates(foundHashes, foundAt, snapshot, loadBlips);
            if (load != gameLoads) gameSyncResolver = {};
            gameLoads = load;
            auto serviceScan = m_bridge->takeServiceBlips();
            if (serviceScan && serviceScan->load == gameLoads) loadBlips = std::move(serviceScan->blips);
            if (loadBlips || dupeOffsetX != m_state.cfg.offsetWx || dupeOffsetY != m_state.cfg.offsetWy) {
                if (loadBlips) gameServiceBlips = std::move(*loadBlips);
                dupeOffsetX = m_state.cfg.offsetWx;
                dupeOffsetY = m_state.cfg.offsetWy;
                if (replaceGameDupes(gameDupes, gameServiceBlips, [&](const ProbeBlip& blip) -> std::optional<int64_t> {
                    const Marker* marker = gameBlipDuplicate(m_state.data.mapgenie, blip, categoriesBySprite,
                                                             dupeOffsetX, dupeOffsetY);
                    return marker ? std::optional{marker->id} : std::nullopt;
                })) {
                    pinsDirty |= workFor(GameEvent::Duplicates).pins;
                    targetPickDirty = true;
                }
                vh::log("Game pins: %zu duplicates of the game hidden", gameDupes.size());
            }
            if (snapshot && hasGameItems && m_state.cfg.gameSync) {
                m_state.data.applyGameSnapshot(gameSyncResolver.snapshot(gameItems, *snapshot, learnedItems));
            }
            if ((!foundHashes.empty() || !foundAt.empty()) && hasGameItems && m_state.cfg.gameSync) {
                foundKeys.clear();
                gameSyncResolver.resolve(gameItems, foundHashes, foundKeys, &learnedItems);
                // Items with no name on the map: their learnt marker, else the nearest uncollected
                // marker of their pool, learnt when it is close enough to be trusted
                for (const auto& at : foundAt) {
                    const GameItem* item = gameItems.find(at.hash);
                    const auto* pool = item ? gameItems.pool(item->progressKey) : nullptr;
                    if (!pool) continue;
                    if (isCounterKind(item->kind)) {
                        const CounterReach reach = counterReach(item->kind);
                        double away = 0.0;
                        const std::string towed = m_state.data.nearestKeyAlong(*pool, at.trail, at.wx, at.wy, reach.fromPlayer, reach.fromPath, &away);
                        vh::log("Game sync: %s counted by the game at (%.0f, %.0f): %s, %.0f m from the path",
                                item->progressKey.c_str(), at.wx, at.wy, towed.empty() ? "no marker near" : towed.c_str(), away);
                        if (!towed.empty()) positionMarked += m_state.data.markCollectedKeys({towed}, false);
                        continue;
                    }
                    if (isPoolKind(item->kind)) {
                        std::vector<std::string> known;
                        gameSyncResolver.resolve(gameItems, {at.hash}, known, &learnedItems);
                        if (!known.empty()) {
                            vh::log("Game sync: %08X (%s) found, %zu marker(s) from its learnt id or a complete pool (%s)",
                                    at.hash, item->progressKey.c_str(), known.size(), known.front().c_str());
                            positionMarked += m_state.data.markCollectedKeys(known, false);
                            continue;
                        }
                    }
                    double dist = 0.0;
                    std::string key = m_state.data.nearestUncollectedKey(*pool, at.wx, at.wy, 60.0, &dist);
                    if (key.empty() && !at.trail.empty()) {
                        key = m_state.data.nearestUncollectedKeyAlong(*pool, at.trail, 60.0, &dist);
                        if (!key.empty()) vh::log("Game sync: %08X (%s) matched along the last positions", at.hash, item->progressKey.c_str());
                    }
                    if (key.empty()) {
                        vh::log("Game sync: %08X (%s) found at (%.0f, %.0f) but no uncollected marker within 60 m",
                                at.hash, item->progressKey.c_str(), at.wx, at.wy);
                        continue;
                    }
                    vh::log("Game sync: %08X (%s) matched by position to %s, %.0f m away",
                            at.hash, item->progressKey.c_str(), key.c_str(), dist);
                    if (isPoolKind(item->kind) && dist <= kLearnMaxDist && learnedItems.add(at.hash, key)) {
                        vh::log("Game sync: %08X -> %s learnt (learned_items.txt)", at.hash, key.c_str());
                    }
                    // Marked one at a time so that two pickups in a row cannot take the same marker.
                    foundKeys.push_back(key);
                    positionMarked += m_state.data.markCollectedKeys({key}, false);
                }
                const int added = m_state.data.markCollectedKeys(foundKeys, false) + positionMarked;
                positionMarked = 0;
                if (added > 0) {
                    m_state.data.saveProgress();
                    vh::log("Game sync: %d marker(s) marked as collected from the game", added);
                    if (!overlayOpen() && m_state.cfg.collectSound) playCollectChime();
                }
            }
        }

        // A copy from before 1.20 does not know how to give way.
        if (!oldCopyTold && nowSec >= oldCopyNextSec) {
            oldCopyNextSec = nowSec + 10.0;
            for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, kOverlayClassName, nullptr)) != nullptr;) {
                DWORD pid = 0;
                GetWindowThreadProcessId(h, &pid);
                if (h == m_hwnd || pid != GetCurrentProcessId()) continue;
                oldCopyTold = true;
                vh::log("An older copy of this mod is running too: remove the other BlipMap.asi from the plugin folder");
                break;
            }
        }
        if (nowSec >= progressRetrySec) {
            progressRetrySec = nowSec + 5.0;
            m_state.data.retryProgressSave();
        }
        if (m_state.data.progressNotice != MapDataStore::ProgressNotice::None && overlayOpen()) {
            using Notice = MapDataStore::ProgressNotice;
            const auto notice = std::exchange(m_state.data.progressNotice, Notice::None);
            wchar_t recovered[200];
            std::swprintf(recovered, std::size(recovered), m_state.texts.text("progress_file.recovered"),
                          m_state.data.progressRecovered);
            const wchar_t* message = notice == Notice::Recovered ? recovered :
                m_state.texts.text(notice == Notice::Lost ? "progress_file.lost" : "progress_file.not_saved");
            vh::notify(MapDataStore::wideToUtf8(message));
        }

        PlayerTelemetry tel = m_bridge ? m_bridge->readTelemetry() : PlayerTelemetry{};
        if (m_bridge) {
            const bool enabled = m_state.cfg.targetMarker && m_state.cfg.overlayEnabled;
            m_bridge->targetMarkerEnabled.store(enabled, std::memory_order_relaxed);
            std::optional<TargetMarkerWorld> world;
            auto& selected = m_state.waypointTarget;
            if (!enabled || m_state.nativeMap.active || !tel.waypoint.active) {
                selected = {};
                targetPickDirty = true;
            } else {
                if (targetPickDirty || lastTargetWaypoint != tel.waypoint || targetPinMode != m_state.cfg.pinMode ||
                    seenFilters != m_state.data.filtersRevision || seenConfig != m_state.configRevision ||
                    seenCollected != m_state.data.collectedRevision) {
                    lastTargetWaypoint = tel.waypoint;
                    targetPinMode = m_state.cfg.pinMode;
                    targetPickDirty = false;
                    selected = m_state.data.pickWaypointTarget(tel.waypoint.x, tel.waypoint.y,
                                                               targetPinMode, &gameDupes,
                                                               m_state.cfg.offsetWx, m_state.cfg.offsetWy);
                }
                const Marker* marker = m_state.data.getMarker(selected);
                const Category* category = m_state.data.getCategory(selected);
                if (marker && !marker->collectedCached && category && category->enabled) {
                    double wx, wy;
                    m_state.markerWorldPos(*marker, wx, wy);
                    world = TargetMarkerWorld{wx, wy, marker->wz, tel.waypoint};
                }
            }
            if (world != publishedTarget) {
                publishedTarget = world;
                targetRevision = m_bridge->setTargetMarker(world);
            }
            m_state.targetMarkerScreen = world && tel.targetMarker.revision == targetRevision ? tel.targetMarker : TargetMarkerScreen{};
        }
        m_screenFaded = tel.screenFadedOut;
        const bool pictureBeforeInput = overlayHasPicture(m_state, m_screenFaded);
        syncToGameWindow();

        const float cameraViewportW = m_state.nativeMap.vpW;
        const float cameraViewportH = m_state.nativeMap.vpH;
        projectionExtent.apply(m_state.nativeMap, m_width, m_height);
        if ((m_state.nativeMap.vpW != cameraViewportW || m_state.nativeMap.vpH != cameraViewportH) &&
            (loggedProjectionW != m_state.nativeMap.vpW || loggedProjectionH != m_state.nativeMap.vpH)) {
            loggedProjectionW = m_state.nativeMap.vpW;
            loggedProjectionH = m_state.nativeMap.vpH;
            vh::log("NativeMapCam: projection %.0fx%.0f, camera viewport %.0fx%.0f, output client %dx%d, DPI %.0f",
                    loggedProjectionW, loggedProjectionH, cameraViewportW, cameraViewportH, m_width, m_height, m_dpi);
        }

        mapOpenSec = m_state.nativeMap.active ? mapOpenSec + dt : 0.0;
        // For reports about the mouse on the map: where the game has its own cursor, a moment after the map opens
        if (!m_state.nativeMap.active) {
            mapCursorLogged = false;
        } else if (!mapCursorLogged && mapOpenSec > 1.5 && mapCursorLines < 10) {
            mapCursorLogged = true;
            ++mapCursorLines;
            vh::log("Map cursor: the game has it at %.0f, %.0f of %.0fx%.0f, Windows' cursor %s",
                    m_state.nativeMap.cursorX, m_state.nativeMap.cursorY, m_state.nativeMap.vpW, m_state.nativeMap.vpH,
                    windowsCursorUsableNow() ? "can be followed" : "is hidden or held");
        }

        if (probeOut.is_open() && probeLines < 3000 && nowSec >= probeNextSec) {
            probeNextSec = nowSec + 0.2;
            if (m_state.nativeMap.active && m_mapCam.readObjects(probeCam.data(), probeMgr.data(), kProbeBytes)) {
                POINT mouse{};
                GetCursorPos(&mouse);
                if (m_gameHwnd) ScreenToClient(m_gameHwnd, &mouse);
                char head[200];
                std::snprintf(head, sizeof(head), "%.2f mouse=%ld,%ld center=%.2f,%.2f zoom=%.4f",
                              nowSec, mouse.x, mouse.y, m_state.nativeMap.camCenterX, m_state.nativeMap.camCenterY,
                              m_state.nativeMap.camZoom);
                probeOut << head;
                auto diff = [&](const char* tag, const std::vector<float>& cur, const std::vector<float>& prev) {
                    for (size_t i = 0; i < cur.size(); ++i) {
                        const float v = cur[i];
                        if (!std::isfinite(v) || std::fabs(v) > 1.0e6f) continue;
                        if (!prev.empty() && (prev[i] == v || (!std::isfinite(prev[i])))) continue;
                        if (prev.empty() && (v == 0.0f || std::fabs(v) < 1.0e-6f)) continue;
                        char item[48];
                        std::snprintf(item, sizeof(item), " %s%03zX=%.4f", tag, i * 4, v);
                        probeOut << item;
                    }
                };
                diff("c", probeCam, probePrevCam);
                diff("m", probeMgr, probePrevMgr);
                probeOut << '\n';
                probeOut.flush();
                ++probeLines;
                probePrevCam = probeCam;
                probePrevMgr = probeMgr;
            } else {
                probePrevCam.clear();
                probePrevMgr.clear();
            }
        }
        // Game pins: every shown marker, made while playing (the game's scripts stand still while the pause
        // map is open), each kept off the minimap by a modifier
        if (m_bridge) {
            for (const auto& scan : m_bridge->takeResearchBlips()) {
                std::ofstream out(m_state.baseDir / "blip_probe.txt", probeFileWritten ? std::ios::app : std::ios::trunc);
                probeFileWritten = true;
                char line[256];
                std::snprintf(line, sizeof(line),
                              "# run %d: player (%.1f, %.1f, %.1f), pool count %u, %zu game blips, %zu of the mod left out, %u slots unreadable\n",
                              scan.run, scan.player.wx, scan.player.wy, scan.player.wz, scan.poolCount, scan.blips.size(), scan.own, scan.unreadable);
                out << line << scan.fow << "# handle style category sprite x y z sprite_known nearest_mapgenie_category distance_m\n";
                std::map<uint32_t, int> byStyle, bySprite, byCategory;
                int atOrigin = 0;
                for (const auto& b : scan.blips) {
                    ++byStyle[b.style];
                    ++bySprite[b.sprite];
                    ++byCategory[b.category];
                    if (b.x == 0.0f && b.y == 0.0f) {
                        ++atOrigin;
                        continue;
                    }
                    const lmap::ProbeMatch match = lmap::nearestMarker(m_state.data.mapgenie, b.x, b.y, 60.0);
                    const lmap::Marker* m = match.marker >= 0 ? &m_state.data.mapgenie.markers[static_cast<size_t>(match.marker)] : nullptr;
                    const std::string nearText = m && m->catIndex >= 0
                        ? m_state.data.mapgenie.categories[static_cast<size_t>(m->catIndex)].name + " " + std::to_string(static_cast<int>(std::lround(match.dist)))
                        : "- -";
                    std::snprintf(line, sizeof(line), "%08X %08X %08X %08X %.1f %.1f %.1f %d ", b.handle, b.style, b.category,
                                  b.sprite, b.x, b.y, b.z,
                                  probeKnownSprites.empty() ? -1 : b.sprite == 0 ? 0 : static_cast<int>(probeKnownSprites.count(b.sprite)));
                    out << line << nearText << '\n';
                }
                auto summary = [&out](const char* name, const std::map<uint32_t, int>& counts) {
                    out << "# by " << name << ':';
                    char item[32];
                    for (const auto& [key, n] : counts) {
                        std::snprintf(item, sizeof(item), " %08X=%d", key, n);
                        out << item;
                    }
                    out << '\n';
                };
                summary("style", byStyle);
                summary("sprite", bySprite);
                summary("category", byCategory);
                out << "# at (0, 0), left out: " << atOrigin << "\n\n";
                vh::log("Blip probe: run %d written to blip_probe.txt", scan.run);
            }
        }

        if (m_bridge && !mapOpen && m_state.cfg.overlayEnabled && pinIconMode != m_state.cfg.pinMode) {
            pinIconMode = m_state.cfg.pinMode;
            pinIconAsked = m_bridge->askPinIcons(std::vector<SharedBridge::PinIcon>(modeIcons[pinIconMode]));
            pinsDirty = true;
        }
        const bool dimCollected = m_state.cfg.collectedDisplay == CollectedDisplay::Dim;
        if (m_bridge) {
            const int cap = m_bridge->blipCap.load(std::memory_order_relaxed);
            const bool settingsChanged = seenFilters != m_state.data.filtersRevision || seenConfig != m_state.configRevision;
            if (seenGameLoads != gameLoads) {
                seenGameLoads = gameLoads;
                pinsDirty |= workFor(GameEvent::Load).pins;
            }
            if (mapClosed) pinsDirty |= workFor(GameEvent::MapClose).pins;
            if (seenCollected != m_state.data.collectedRevision) {
                seenCollected = m_state.data.collectedRevision;
                pinsDirty |= workFor(GameEvent::Collected).pins;
            }
            if (settingsChanged && workFor(GameEvent::Settings, false, mapOpen).pins) {
                seenFilters = m_state.data.filtersRevision;
                seenConfig = m_state.configRevision;
                pinsDirty = true;
            }
            if (seenCap != cap) {
                seenCap = cap;
                pinsDirty = true;
            }
            const int mode = m_state.cfg.pinMode;
            const bool enabled = m_state.cfg.overlayEnabled;
            const bool iconsReady = pinIconMode == mode &&
                m_bridge->publishedIconsMade.load(std::memory_order_acquire) == pinIconAsked;
            const bool readyToPublish = gameLoads != 0 && pinsDirty && tel.valid && !mapOpen && (!enabled || iconsReady);
            const bool newLoad = m_bridge->pinTargetsLoad.load(std::memory_order_relaxed) != gameLoads;
            if (readyToPublish) {
                if (enabled) m_bridge->pinIconsMade(pinSprites);
                // With dim on, the script thread applies the cap after checking which styles are available.
                size_t pinCap = 0;
                if (enabled) {
                    pinCap = dimCollected ? m_state.data.mapgenie.markers.size()
                                          : static_cast<size_t>(std::max(0, cap));
                }
                MapDataStore::PinExclusions exclusions;
                m_state.data.nearestUncollected(tel.wx, tel.wy, 1.0e7, pinCap,
                                                pinCandidates, dimCollected, mode, &gameDupes,
                                                m_state.cfg.offsetWx, m_state.cfg.offsetWy, &exclusions);
                std::vector<SharedBridge::GamePinTarget> targets;
                targets.reserve(pinCandidates.size());
                for (const auto& candidate : pinCandidates) {
                    const auto& category = *candidate.category;
                    SharedBridge::GamePinTarget target;
                    target.id = static_cast<uint64_t>(candidate.markerId);
                    target.wx = candidate.wx;
                    target.wy = candidate.wy;
                    target.mapGenieId = candidate.markerId;
                    target.dimmed = candidate.collected;
                    if (const auto label = pinLabels.find(category.id); label != pinLabels.end()) {
                        target.label = label->second;
                    }
                    if (const auto sprite = pinSprites.find(category.id); sprite != pinSprites.end()) {
                        target.sprite = sprite->second;
                    } else if (const auto* rule = iconRules.match(category.name, candidate.group ? candidate.group->name : "")) {
                        target.style = rule->styleHash;
                        target.sprite = rule->spriteHash;
                    }
                    targets.push_back(target);
                }
                const PinBuildCounts counts{mode, targets.size(), exclusions.dupes, exclusions.filtered};
                m_bridge->setGamePinTargets(std::move(targets), counts, enabled && dimCollected, newLoad);
                pinsDirty = false;
                m_bridge->pinTargetsIconRequest.store(pinIconAsked, std::memory_order_release);
                m_bridge->pinTargetsLoad.store(gameLoads, std::memory_order_release);
                m_bridge->pinTargetsCap.store(cap, std::memory_order_release);
                m_bridge->pinTargetsMapClose.store(m_bridge->nativeMapCloses.load(std::memory_order_relaxed),
                                                   std::memory_order_release);
            }
        }
        if (m_bridge) {
            if (publishedConfig != m_state.configRevision) {
                publishedConfig = m_state.configRevision;
                m_bridge->publishHotkeys(m_state.cfg);
                m_bridge->popupDistanceNeeded.store(m_state.cfg.pinInfo == PinInfo::Full && m_state.cfg.overlayEnabled,
                                                    std::memory_order_relaxed);
            }
            m_bridge->bindingKey.store(m_state.hotkeysSuppressed(), std::memory_order_release);
            const bool pinsChanged = mapOpen && m_bridge->takeLivePinHandles(livePinVersion, livePinHandles);
            if (pinsChanged) {
                auto& liveIds = m_state.liveGamePinIds;
                liveIds.clear();
                markersByHandle.clear();
                liveIds.reserve(livePinHandles.size());
                markersByHandle.reserve(livePinHandles.size());
                const auto& markers = m_state.data.mapgenie.markers;
                for (int i = 0; i < static_cast<int>(markers.size()); ++i) {
                    const auto pin = livePinHandles.find(markers[i].id);
                    if (pin == livePinHandles.end()) continue;
                    liveIds.insert(pin->first);
                    markersByHandle.emplace(pin->second, MarkerRef{i});
                }
            }
            std::optional<MarkerRef> gameFocus;
            const auto& map = m_state.nativeMap;
            if (mapOpen && m_state.cfg.overlayEnabled) {
                const char* reason = nullptr;
                const auto handle = m_mapCam.focusedBlip(m_bridge->gameVersion, reason);
                if (handle) gameFocus = resolveFocusedPin(*handle, markersByHandle);
                if (!hoverModeLogged) {
                    hoverModeLogged = true;
                    if (handle) vh::log("Pins: hover from game focus");
                    else vh::log("Pins: hover fallback (%s)", reason);
                }
            }
            if (mapOpen && m_state.cfg.overlayEnabled && !gameFocus) {
                if (pinsChanged || !projectedMap.active || !projectedMap.fullComposite.equals(map.fullComposite) ||
                    projectedMap.vpW != map.vpW || projectedMap.vpH != map.vpH || projectedMap.zPlane != map.zPlane ||
                    projectedWidth != m_width || projectedHeight != m_height || projectedDpi != m_dpi ||
                    projectedOffsetX != m_state.cfg.offsetWx || projectedOffsetY != m_state.cfg.offsetWy) {
                    m_state.viewW = static_cast<float>(m_width) * (96.0f / m_dpi);
                    m_state.viewH = static_cast<float>(m_height) * (96.0f / m_dpi);
                    m_ui.projectGamePins(m_state);
                    projectedMap = map;
                    projectedWidth = m_width;
                    projectedHeight = m_height;
                    projectedDpi = m_dpi;
                    projectedOffsetX = m_state.cfg.offsetWx;
                    projectedOffsetY = m_state.cfg.offsetWy;
                }
            } else {
                projectedMap.active = false;
                m_state.visiblePins.clear();
            }
            m_input.updateFrame(m_state, *m_bridge, tel, m_gameHwnd, m_dpi, dt, gameFocus);
            if (focusProbe) focusProbe->tick(nowSec, m_state, *m_bridge, livePinHandles);
        }

        if (pictureBeforeInput != overlayHasPicture(m_state, m_screenFaded)) syncToGameWindow();
        if (!m_visible) m_redraw.reset();
        if (!m_state.nativeMap.active && drawn + leftAsIs > 0) {
            if (drawLogs++ < 5) vh::log("Map overlay: %ld frames drawn, %ld left as they were (nothing moved)", drawn, leftAsIs);
            drawn = leftAsIs = 0;
        }
        if (!m_d2dCtx && nowSec >= graphicsRetrySec) {
            graphicsRetrySec = nowSec + graphicsWaitSec;
            if (initGraphics(m_width, m_height)) {
                graphicsWaitSec = kGraphicsWaitSec;
                vh::log("Overlay: graphics ready again");
            } else {
                graphicsWaitSec = std::min(graphicsWaitSec * 2.0, kGraphicsMaxWaitSec);
                if (m_state.menuOpen) setMenuMode(false);  // an invisible menu would keep the keyboard
            }
        }
        const bool ready = m_visible && graphicsReady();
        if (ready && !m_redraw.needed(m_state, tel, m_width, m_height)) {
            ++leftAsIs;
            LARGE_INTEGER due{};
            due.QuadPart = -40000;  // 4 ms
            if (shortWait && SetWaitableTimer(shortWait, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(shortWait, 20);
            else Sleep(4);
        } else if (ready) {
            if (m_state.nativeMap.active) ++drawn;
            const float dpi = m_dpi;
            m_d2dCtx->SetDpi(dpi, dpi);
            float viewW = static_cast<float>(m_width) * (96.0f / dpi);
            float viewH = static_cast<float>(m_height) * (96.0f / dpi);
            // Make the full overlay hit-testable while the menu owns input, including the empty map.
            m_ui.setBackdrop(m_state.menuOpen ? 1.0f / 255.0f : 0.0f);
            const bool measure = m_bridge && m_bridge->perf.enabled;
            const auto drawStart = measure ? qpcNow() : 0;
            m_ui.render(m_d2dCtx.Get(), m_state, m_icons, tel, viewW, viewH, false);
            if (measure) m_bridge->perf.elapsed(PerfLog::Draw, drawStart);
            const auto presentStart = measure ? qpcNow() : 0;
            HRESULT hr = m_copyMode ? (presentCopy() ? S_OK : E_FAIL) : m_swapChain->Present(1, 0);
            if (measure) m_bridge->perf.elapsed(PerfLog::Present, presentStart);
            if (SUCCEEDED(hr)) {
                m_latencyTokenConsumed = false;
            } else {
                vh::log("Overlay: the graphics device was lost (0x%08X)", static_cast<unsigned>(hr));
                if (m_state.menuOpen) setMenuMode(false);
                releaseGraphics();  // made again by the loop, at most every two seconds
            }
        } else {
            const HANDLE wake = m_bridge ? m_bridge->overlayWake.event : nullptr;
            MsgWaitForMultipleObjectsEx(wake ? 1 : 0, wake ? &wake : nullptr, mapOpen ? 4 : 16,
                                        QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
    }

    m_state.data.retryProgressSave();
    if (shortWait) CloseHandle(shortWait);
    PlaySoundW(nullptr, nullptr, 0);
    if (m_state.menuOpen) setMenuMode(false);
    releaseGraphics();
    if (m_hwnd) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    if (m_wndClass) {
        UnregisterClassW(kOverlayClassName, m_hInst);
        m_wndClass = 0;
    }
    CoUninitialize();
}

LRESULT CALLBACK OverlayWindow::wndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    OverlayWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<OverlayWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<OverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->wndProc(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT OverlayWindow::wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto pxToDip = [this](int px) -> float { return static_cast<float>(px) * (96.0f / m_dpi); };

    switch (msg) {
        case WM_CLOSE:
            if (m_running.load() && (!m_bridge || !m_bridge->shutdownRequested.load())) {
                setMenuMode(false);  // Alt+F4 on the menu: the menu goes, not the mod. The next one is for the game
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (!m_replacingWindow) PostQuitMessage(0);
            return 0;
        case WM_SETCURSOR:
            if (m_state.menuOpen) {
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_MOUSEMOVE:
            if (m_state.menuOpen) {
                m_input.onMouseMove(m_state, pxToDip(GET_X_LPARAM(lParam)), pxToDip(GET_Y_LPARAM(lParam)));
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            if (m_state.menuOpen && m_bridge) {
                const float x = pxToDip(GET_X_LPARAM(lParam)), y = pxToDip(GET_Y_LPARAM(lParam));
                m_redraw.reset();
                m_input.onLButtonDown(m_state, *m_bridge, x, y);
                if (m_input.draggingPanel()) SetCapture(hwnd);
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (m_input.draggingPanel()) {
                m_input.onMouseMove(m_state, pxToDip(GET_X_LPARAM(lParam)), pxToDip(GET_Y_LPARAM(lParam)));
                m_redraw.reset();
                m_input.onLButtonUp(m_state);
                ReleaseCapture();
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            if (m_input.draggingPanel()) m_input.onLButtonUp(m_state);
            break;
        case WM_MOUSEWHEEL:
            if (m_state.menuOpen) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &pt);
                m_redraw.reset();
                m_input.onMouseWheel(m_state, pxToDip(pt.x), pxToDip(pt.y), GET_WHEEL_DELTA_WPARAM(wParam));
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (m_state.menuOpen && m_bridge) {
                const bool repeat = (lParam & (1 << 30)) != 0;
                if (repeat && !repeatsWhileHeld(wParam)) return 0;
                m_redraw.reset();
                m_input.onKeyDown(m_state, wParam);
                return 0;
            }
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace lmap
