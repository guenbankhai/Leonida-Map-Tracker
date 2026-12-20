#include <windows.h>
#include <d3d11.h>
#include <d2d1_1.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <functional>
#include <limits>
#include <set>
#include <tuple>
#include <vector>
#include <algorithm>
#include <atomic>
#include <thread>
#include "../src/background_writer.h"
#include "../src/event_work.h"
#include "../src/game_sync.h"
#include "../src/game_pin_icons.h"
#include "../src/game_pin_look.h"
#include "../src/ui_strings.h"
#include "../src/json_mini.h"
#include <sstream>
#include "../src/app_state.h"
#include "../src/focus_diff.h"
#include "../src/blip_pool_win.h"
#include "../src/input_controller.h"
#include "../src/key_conflicts.h"
#include "../src/game_build.h"
#include "../src/native_map_cam.h"
#include "../src/collect_notice.h"
#include "../src/overlay_style.h"
#include "../src/redraw_gate.h"
#include "../src/safe_file.h"
#include "../src/single_instance.h"
#include "../src/tile_manager.h"
#include "../src/teleport_plan.h"
#include "../src/ui_renderer.h"
#include "../src/popup_text.h"
#include "../src/vicehook_dyn.h"

#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "[FAIL] Line %d: %s\n", __LINE__, #expr); \
        return 1; \
    } \
} while (0)

// With LEONIDA_SHOTS=<folder>, what was drawn is saved there as PNG, to be looked at.
static void saveShot(ID2D1DeviceContext* dc, ID2D1Bitmap1* from, const std::string& name) {
    const char* dir = std::getenv("LEONIDA_SHOTS");
    if (!dir) return;
    const D2D1_SIZE_U size = from->GetPixelSize();
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> copy;
    const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, from->GetPixelFormat());
    D2D1_MAPPED_RECT map{};
    if (FAILED(dc->CreateBitmap(size, nullptr, 0, props, &copy)) || FAILED(copy->CopyFromBitmap(nullptr, from, nullptr)) ||
        FAILED(copy->Map(D2D1_MAP_OPTIONS_READ, &map))) return;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    Microsoft::WRL::ComPtr<IWICStream> stream;
    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    const auto path = std::filesystem::u8path(dir) / (name + ".png");
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
        SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(size.width, size.height)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
        SUCCEEDED(frame->WritePixels(size.height, map.pitch, map.pitch * size.height, map.bits))) {
        frame->Commit();
        encoder->Commit();
    }
    copy->Unmap();
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

#ifdef LEONIDA_ASSETS_DIR
    std::filesystem::path assetsDir = std::filesystem::u8path(LEONIDA_ASSETS_DIR);
#else
    std::filesystem::path assetsDir = std::filesystem::current_path() / "assets";
#endif
    if (argc > 1 && argv[1] && argv[1][0]) {
        assetsDir = std::filesystem::u8path(argv[1]);
    }
    std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / "blipmap_test.ini";

    // 1. Config INI, ui_language & sync_delay_ms round-trip tests (pure KB/M, no gamepad)
    lmap::Config cfg;
    cfg.parseKeys();
    CHECK(cfg.targetMarker);
    CHECK(cfg.menuKey == 'N');
    CHECK(cfg.quickCollectKey == 'C');
    CHECK(cfg.quickTeleportKey == 'G');
    CHECK(cfg.syncDelayMs == 40);
    cfg.syncDelayMs = 55;
    CHECK(!cfg.autoSync && cfg.collectSound);
    cfg.collectSound = false;
    cfg.autoSync = true;
    {
        lmap::Config target = cfg;
        target.targetMarker = false;
        CHECK(target.save(tmpIni));
        std::string ini;
        CHECK(lmap::readWholeFile(tmpIni, ini) == lmap::FileRead::Read);
        CHECK(ini.starts_with("# BlipMap configuration"));
        lmap::Config saved;
        CHECK(saved.load(tmpIni) && !saved.targetMarker);
    }
    for (const char* lang : {"en", "zh", "fr", "es", "pt-BR"}) {
        cfg.uiLanguage = lang;
        CHECK(cfg.save(tmpIni));
        lmap::Config saved;
        saved.uiLanguage = std::string(lang) == "en" ? "zh" : "en";
        CHECK(saved.load(tmpIni));
        CHECK(saved.menuKey == 'N');
        CHECK(saved.syncDelayMs == 55 && saved.autoSync && !saved.collectSound);
        CHECK(saved.uiLanguage == lang);
    }
    {
        // Older values of the setting are still understood
        const std::pair<const char*, const char*> legacy[] = {
            {"english", "en"}, {"french", "fr"}, {"chinese", "zh"}, {"cn", "zh"}, {"FR", "fr"}};
        for (const auto& [written, code] : legacy) {
            { std::ofstream f(tmpIni); f << "ui_language=" << written << "\n"; }
            lmap::Config old;
            CHECK(old.load(tmpIni));
            CHECK(old.uiLanguage == code);
        }
    }
    {
        // stat_probe=1 (research) is read, and written back only while set
        { std::ofstream f(tmpIni); f << "stat_probe=1\n"; }
        lmap::Config probe;
        CHECK(probe.load(tmpIni) && probe.statProbe);
        CHECK(probe.save(tmpIni));
        lmap::Config again;
        CHECK(again.load(tmpIni) && again.statProbe);
        again.statProbe = false;
        CHECK(again.save(tmpIni));
        lmap::Config off;
        CHECK(off.load(tmpIni) && !off.statProbe);
    }
    std::filesystem::remove(tmpIni);
    std::printf("[PASS] Config INI, ui_language & sync_delay_ms persistence (KB/M only)\n");

    // 1b. Language files: parsing, fallback on the built-in English, format checks
    {
        const auto langDir = std::filesystem::temp_directory_path() / "leonida_lang_test";
        std::filesystem::remove_all(langDir);
        std::filesystem::create_directories(langDir);
        auto writeFile = [&](const char* name, const std::string& bytes) {
            std::ofstream f(langDir / name, std::ios::binary);
            f << bytes;
        };
        // CRLF, BOM, a duplicate key, a line without '=', an escaped line break
        writeFile("xx.txt", "\xEF\xBB\xBF# test\r\n@name = Test\r\na.b = Bonjour\\nmonde\r\na.b = Salut\r\n"
                            "sans egal\r\nfmt = %s sur %d\r\n");
        lmap::LanguageFile file;
        CHECK(lmap::parseLanguageFile(langDir / "xx.txt", file));
        CHECK(file.code == "xx" && file.name == L"Test" && file.locale == L"xx");
        CHECK(file.entries.at("a.b") == L"Salut");
        CHECK(file.problems.size() == 2);
        CHECK(!lmap::parseLanguageFile(langDir / "absent.txt", file));
        writeFile("yy.txt", "@name = Autre\n@locale = fr-FR\nline = Bonjour\\nmonde \\\\ fin\n"
                            "spaced = \" Collecté : \"\nquote = \"\n");
        CHECK(lmap::parseLanguageFile(langDir / "yy.txt", file));
        CHECK(file.locale == L"fr-FR" && file.entries.at("line") == L"Bonjour\nmonde \\ fin" && file.problems.empty());
        CHECK(file.entries.at("spaced") == L" Collecté : ");  // quotes keep the outer spaces
        CHECK(file.entries.at("quote") == L"\"");             // a lone quote stays a quote

        CHECK((lmap::formatSpecs(L"%d / %.0f %% %ls") == std::vector<std::string>{"%d", "%.0f", "%ls"}));
        CHECK(lmap::formatSpecs(L"aucun").empty());

        static const lmap::UiStringDef table[] = {{"a.b", L"Hello"}, {"fmt", L"%d of %s"}, {"only.en", L"English only"}};
        lmap::Translations tr;
        tr.load(langDir, "xx", table, 3);
        CHECK(tr.fileFound() && tr.code() == "xx" && tr.displayName() == L"Test");
        CHECK(std::wstring(tr.text("a.b")) == L"Salut");
        CHECK(std::wstring(tr.text("fmt")) == L"%d of %s");          // specs swapped: English kept
        CHECK(std::wstring(tr.text("only.en")) == L"English only");  // missing key: English
        CHECK(std::wstring(tr.text("no.such.key")) == L"no.such.key");
        writeFile("xx.txt", "@name = Test\nfmt = %d sur %s\n");
        tr.load(langDir, "xx", table, 3);
        CHECK(std::wstring(tr.text("fmt")) == L"%d sur %s");
        tr.load(langDir, "es", table, 3);  // no es.txt: setting kept, English shown
        CHECK(!tr.fileFound() && tr.code() == "es" && tr.displayName() == L"[es]");
        CHECK(std::wstring(tr.text("a.b")) == L"Hello");
        CHECK((lmap::Translations::availableCodes(langDir) == std::vector<std::string>{"xx", "yy"}));
        CHECK(lmap::Translations::availableCodes(langDir / "missing").empty());
        tr.load(langDir / "missing", "fr", table, 3);
        CHECK(std::wstring(tr.text("a.b")) == L"Hello");
        // A file whose name is not a plain code is ignored, never a crash
        { std::ofstream f(langDir / L"русский.txt"); f << "@name = R\n"; }
        { std::ofstream f(langDir / L"日本語.txt"); f << "@name = J\n"; }
        CHECK((lmap::Translations::availableCodes(langDir) == std::vector<std::string>{"xx", "yy"}));
        // An empty translation shows the English; "" asks for an empty text on purpose
        writeFile("zz.txt", "@name = Z\na.b =\nonly.en = \"\"\n");
        tr.load(langDir, "zz", table, 3);
        CHECK(std::wstring(tr.text("a.b")) == L"Hello");
        CHECK(std::wstring(tr.text("only.en")).empty());
        lmap::LanguageFile empty;
        CHECK(lmap::parseLanguageFile(langDir / "zz.txt", empty));
        const auto emptyErrors = lmap::checkLanguageFile(empty, table, 3);
        CHECK(emptyErrors.size() == 1 && emptyErrors[0].find("a.b") != std::string::npos);
        // First run: the Windows display language, full code first, then its primary code
        CHECK(lmap::chooseLanguageFor(langDir, L"yy-ZZ") == "yy");
        CHECK(lmap::chooseLanguageFor(langDir, L"xx") == "xx");
        writeFile("pt-BR.txt", "@name = P\n");
        CHECK(lmap::chooseLanguageFor(langDir, L"pt-BR") == "pt-BR");
        CHECK(lmap::chooseLanguageFor(langDir, L"de-DE") == "en");
        CHECK(lmap::chooseLanguageFor(langDir, L"") == "en");
        // Bytes that are not UTF-8 are reported, as scripts/check_translations.py does
        writeFile("ww.txt", "@name = W\na.b = caf\xE9\n");
        lmap::LanguageFile latin;
        CHECK(lmap::parseLanguageFile(langDir / "ww.txt", latin));
        CHECK(latin.problems.size() == 1 && latin.problems[0].find("UTF-8") != std::string::npos);
        // The language button shows the code itself when the file is missing
        static const lmap::UiStringDef shortTable[] = {{"language.short", L"EN"}};
        tr.load(langDir, "es", shortTable, 1);
        CHECK(lmap::languageShortLabel(tr) == L"ES");
        tr.load(langDir, "xx", shortTable, 1);
        CHECK(lmap::languageShortLabel(tr) == L"EN");  // xx.txt has no language.short: English
        // Language cycling ignores case: "pt-BR" in the .ini, "pt-br.txt" on disk
        {
            const auto root = std::filesystem::temp_directory_path() / "leonida_cycle_test";
            std::filesystem::remove_all(root);
            std::filesystem::create_directories(root / "data" / "lang");
            { std::ofstream(root / "data" / "lang" / "en.txt") << "@name = English\n"; }
            { std::ofstream(root / "data" / "lang" / "pt-br.txt") << "@name = Português\n"; }
            lmap::OverlayAppState cycle;
            cycle.baseDir = root;
            cycle.cfg.uiLanguage = "pt-BR";
            CHECK(cycle.nextLanguage() == "en");
            cycle.cfg.uiLanguage = "en";
            CHECK(cycle.nextLanguage() == "pt-br");
            cycle.cfg.uiLanguage = "es";  // not on disk: the first one after it
            CHECK(cycle.nextLanguage() == "pt-br");
            std::filesystem::remove_all(root);
        }
        std::filesystem::remove_all(langDir);
    }
    std::printf("[PASS] Language files: parsing, fallback, format checks\n");

    // 1c. The shipped interface languages: en.txt is the built-in table, fr.txt complete, and the
    // texts shown are those of version 1.4 (native-overlay/tests/data/ui_texts_1.4.tsv)
    {
        const auto langDir = assetsDir / "data" / "lang";
        lmap::LanguageFile en, fr, zh;
        CHECK(lmap::parseLanguageFile(langDir / "en.txt", en));
        CHECK(lmap::parseLanguageFile(langDir / "fr.txt", fr));
        CHECK(lmap::parseLanguageFile(langDir / "zh.txt", zh));
        CHECK(en.problems.empty() && fr.problems.empty() && zh.problems.empty());
        CHECK(en.name == L"English" && fr.name == L"Français" && zh.name == L"简体中文");
        CHECK(fr.locale == L"fr-FR" && zh.locale == L"zh-CN");
        CHECK(en.entries.size() == lmap::kUiStringCount && lmap::kUiStringCount >= 30);
        for (const auto& [key, text] : en.entries) CHECK(text.find(L"GTA") == std::wstring::npos);
        for (size_t i = 0; i < lmap::kUiStringCount; ++i) {
            const auto& def = lmap::kUiStrings[i];
            CHECK(en.entries.count(def.key) == 1 && en.entries.at(def.key) == def.en);
            CHECK(fr.entries.count(def.key) == 1);
            CHECK(lmap::formatSpecs(fr.entries.at(def.key)) == lmap::formatSpecs(def.en));
            if (zh.entries.count(def.key)) CHECK(lmap::formatSpecs(zh.entries.at(def.key)) == lmap::formatSpecs(def.en));
        }
        const auto snapshot = assetsDir.parent_path() / "native-overlay" / "tests" / "data" / "ui_texts_1.4.tsv";
        std::ifstream tsv(snapshot, std::ios::binary);
        if (!tsv.is_open()) {
            std::printf("[SKIP] Interface texts of 1.4: %s not found beside the assets folder\n",
                        snapshot.string().c_str());
        } else {
            auto unescapeTsv = [](const std::string& s) {
                std::string out;
                for (size_t i = 0; i < s.size(); ++i) {
                    if (s[i] == '\\' && i + 1 < s.size()) {
                        const char c = s[++i];
                        out.push_back(c == 'n' ? '\n' : c == 't' ? '\t' : c);
                    } else {
                        out.push_back(s[i]);
                    }
                }
                return lmap::MapDataStore::utf8ToWide(out);
            };
            std::string line;
            size_t checked = 0;
            while (std::getline(tsv, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                const size_t t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
                CHECK(t1 != std::string::npos && t2 != std::string::npos);
                const std::wstring wen = unescapeTsv(line.substr(0, t1));
                const std::wstring wzh = unescapeTsv(line.substr(t1 + 1, t2 - t1 - 1));
                const std::wstring wfr = unescapeTsv(line.substr(t2 + 1));
                bool found = en.name == wen && zh.name == wzh && fr.name == wfr;
                for (const auto& [key, text] : en.entries) {
                    if (found) break;
                    found = text == wen && zh.entries.count(key) && zh.entries.at(key) == wzh && fr.entries.at(key) == wfr;
                }
                if (!found) std::fprintf(stderr, "[FAIL] 1.4 text not reproduced: %s\n", line.c_str());
                CHECK(found);
                ++checked;
            }
            CHECK(checked > 0);
        }
    }
    std::printf("[PASS] Interface languages: en.txt = built-in table, fr.txt complete, 1.4 texts unchanged\n");

    // 1d. Every language file shipped or contributed passes the same checks as scripts/check_translations.py
    {
        const auto langDir = assetsDir / "data" / "lang";
        for (const auto& code : lmap::Translations::availableCodes(langDir)) {
            lmap::LanguageFile file;
            CHECK(lmap::parseLanguageFile(langDir / (code + ".txt"), file));
            const auto errors = lmap::checkLanguageFile(file, lmap::kUiStrings, lmap::kUiStringCount);
            for (const auto& e : errors) std::fprintf(stderr, "[FAIL] %s.txt: %s\n", code.c_str(), e.c_str());
            CHECK(errors.empty());
            size_t missing = 0;
            for (size_t i = 0; i < lmap::kUiStringCount; ++i) missing += file.entries.count(lmap::kUiStrings[i].key) ? 0 : 1;
            if (missing) std::printf("[INFO] %s: %zu keys missing, English shown\n", code.c_str(), missing);
        }
        // A broken contribution is caught
        static const lmap::UiStringDef table[] = {{"sync.toast", L"Synced: +%d"}, {"menu.title", L"Menu"}};
        lmap::LanguageFile broken;
        broken.code = "es";
        broken.entries = {{"sync.toast", L"Sincronizado: +%s"}, {"menu.titel", L"Menú"}};
        broken.problems = {"line 4: no '='"};
        const auto errors = lmap::checkLanguageFile(broken, table, 2);
        CHECK(errors.size() == 4);  // the bad line, no @name, an unknown key, the %-codes
    }
    std::printf("[PASS] Language files pass the contribution checks\n");

    // 2. Native MapCam 4-matrix FullComposite projection math test (matches 0x144F1D350 + 0x142A7D600)
    lmap::Mat4Col id{};
    for (int i = 0; i < 4; ++i) id.c[i][i] = 1.0f;

    auto makePanSnap = [&](float cx, float cy) {
        lmap::Mat4Col mView = id;
        mView.c[3][0] = -cx;
        mView.c[3][1] = -cy;
        lmap::Mat4Col mProj = id;
        mProj.c[0][0] = 0.25f;
        mProj.c[1][1] = -0.25f;
        lmap::Mat4Col mScr = id;
        mScr.c[3][0] = 960.0f;
        mScr.c[3][1] = 540.0f;

        lmap::NativeMapSnapshot s{};
        s.active = true;
        s.vpW = 1920.0f;
        s.vpH = 1080.0f;
        s.zPlane = 10.0f;
        s.camCenterX = cx;
        s.camCenterY = cy;
        s.fullComposite = lmap::NativeMapCamReader::computeFullComposite(id, mView, mProj, mScr);
        return s;
    };

    lmap::NativeMapSnapshot snap = makePanSnap(1000.0f, 500.0f);
    float nx = 0.0f, ny = 0.0f;
    CHECK(snap.projectWorldToNorm(1000.0, 500.0, 10.0, nx, ny));
    CHECK(std::fabs(nx - 0.5f) < 1e-5f && std::fabs(ny - 0.5f) < 1e-5f);
    CHECK(snap.projectWorldToNorm(1400.0, 900.0, 10.0, nx, ny));
    CHECK(std::fabs(nx - (1060.0f / 1920.0f)) < 1e-5f);
    CHECK(std::fabs(ny - (440.0f / 1080.0f)) < 1e-5f);
    std::printf("[PASS] Native grcViewport 4-matrix projection math verified (exact match)\n");

    // The ground native gets 16-byte aligned buffers, whatever the caller's are: on others it faults in
    // game and ViceHook stops calling it (players were put under the land, 1.15-test2)
    {
        static std::vector<uint64_t> cells;
        static uint64_t ret[2];
        const vh::Api saved = vh::api();
        vh::api().nativeInit = [](uint64_t) { cells.clear(); };
        vh::api().nativePush64 = [](uint64_t v) { cells.push_back(v); };
        vh::api().nativeCall = []() -> uint64_t* {
            ret[0] = 0;
            if (cells.size() == 4 && cells[2] % 16 == 0 && cells[3] % 16 == 0) {
                *reinterpret_cast<float*>(cells[2]) = 12.5f;
                reinterpret_cast<float*>(cells[3])[2] = 1.0f;
                ret[0] = 1;
            }
            return ret;
        };
        alignas(16) float room[12] = {};
        for (int shift = 0; shift < 4; ++shift) {
            float z = 0.0f;
            auto* normal = reinterpret_cast<vh::Vector3*>(room + shift);
            CHECK(vh::natives::getGroundZAndNormal(vh::Vector3{1.0f, 2.0f, 3.0f, 0.0f}, &z, normal) != FALSE);
            CHECK(z == 12.5f && normal->z == 1.0f);
        }
        vh::api() = saved;
        std::printf("[PASS] Ground native: aligned buffers for any caller\n");
    }

    // Teleport: when to look for the ground, when to give up
    {
        using W = lmap::TeleportWait;
        using A = W::Action;
        W w;
        w.start(1000);
        CHECK(w.tick(1016, true) == A::Wait);   // the flag may still be the old place's
        CHECK(w.tick(1032, true) == A::Wait);
        CHECK(w.tick(1048, true) == A::Wait);
        CHECK(w.tick(1064, false) == A::Wait);  // unloaded again: the count starts over
        CHECK(w.tick(1080, true) == A::Wait);
        CHECK(w.tick(1096, true) == A::Probe);
        CHECK(w.tick(1595, true) == A::Wait);
        CHECK(w.tick(1596, true) == A::Probe);
        CHECK(w.tick(2096, true) == A::Probe);
        CHECK(w.tick(2596, true) == A::FinalProbe);
        w.start(0);
        CHECK(w.tick(2499, false) == A::Wait);
        CHECK(w.tick(2500, false) == A::FinalProbe);  // never loaded: one last look

        auto z = [](bool ground, float groundZ, bool water, float waterZ, bool alone) {
            float out = -999.0f;
            return lmap::teleportArrivalZ({ground, groundZ, water, waterZ}, alone, out) ? out : -999.0f;
        };
        CHECK(std::fabs(z(true, 10.0f, false, 0.0f, false) - 11.2f) < 1e-4f);
        CHECK(std::fabs(z(true, 10.0f, true, 0.2f, true) - 11.2f) < 1e-4f);     // ground above the water
        CHECK(std::fabs(z(true, -60.0f, true, 0.2f, false) - 0.7f) < 1e-4f);    // sea floor: at the surface
        CHECK(z(false, 0.0f, true, 0.2f, false) == -999.0f);                    // the ground may still come
        CHECK(std::fabs(z(false, 0.0f, true, 0.2f, true) - 0.7f) < 1e-4f);      // open sea, no ground at all
        CHECK(z(true, -60.0f, false, 0.0f, true) == -999.0f && z(false, 0.0f, false, 0.0f, true) == -999.0f);
        CHECK(lmap::teleportSankUnderGround({true, 8.0f, false, 0.0f}, 0.8f));
        CHECK(!lmap::teleportSankUnderGround({true, 0.2f, false, 0.0f}, 0.8f));   // standing on it
        CHECK(!lmap::teleportSankUnderGround({true, -40.0f, false, 0.0f}, 0.8f));  // sea floor
        CHECK(!lmap::teleportSankUnderGround({false, 0.0f, false, 0.0f}, 0.8f));
        std::printf("[PASS] Teleport: ground wait, probe budget, timeout, water surface\n");
    }

    // The hotkey uses the same icon hit as hover and consumes presses even during cooldown.
    {
        const lmap::MarkerRef ref{0};
        const lmap::ProjectedPin pins[] = {{ref, 100.0f, 200.0f, 12.0f}};
        CHECK(lmap::pickProjectedPin(pins, 111.0f, 200.0f) == ref);
        CHECK(lmap::pickProjectedPin(pins, 112.0f, 200.0f) == ref);
        CHECK(!lmap::pickProjectedPin(pins, 113.0f, 200.0f).valid());
    }

    {
        const lmap::MarkerRef a{10}, b{11};
        const std::unordered_map<uint32_t, lmap::MarkerRef> handles{{0x10701u, a}, {0x10601u, b}};
        CHECK(lmap::resolveFocusedPin(0x10701u, handles) == a);
        CHECK(!lmap::resolveFocusedPin(0, handles).valid());
        CHECK(!lmap::resolveFocusedPin(0x10702u, handles).valid());  // same slot, different handle
        CHECK(!lmap::resolveFocusedPin(0x7801u, handles).valid());

        const lmap::ProjectedPin pins[]{{a, 100.0f, 100.0f, 20.0f}, {b, 180.0f, 100.0f, 20.0f}};
        const auto hover = [&](float x, lmap::MarkerRef previous = {}) {
            return lmap::pickMapHover(std::nullopt, pins, true, x, 100.0f, previous);
        };
        CHECK(hover(135.0f) == a);  // widened entry
        CHECK(!hover(140.0f).valid() && hover(140.0f, a) == a);  // sticky only after entry
        CHECK(hover(146.0f, a) == b);  // another pin enters while A is still in release range
        CHECK(!hover(51.0f, a).valid());  // past release range
        CHECK(!lmap::pickMapHover(std::nullopt, pins, false, 100.0f, 100.0f, a).valid());

        CHECK(lmap::pickMapHover(lmap::resolveFocusedPin(0x10601u, handles), pins, true, 100.0f, 100.0f, a) == b);
        CHECK(lmap::pickMapHover(b, {}, false, 0.0f, 0.0f, a) == b);  // no projection needed
        for (const uint32_t handle : {0u, 0x7801u}) {
            CHECK(!lmap::pickMapHover(lmap::resolveFocusedPin(handle, handles), pins, true, 100.0f, 100.0f, a).valid());
        }
        std::printf("[PASS] Map hover: game focus takes precedence and projection fallback is sticky\n");
    }

    {
        CHECK(lmap::repeatsWhileHeld(VK_OEM_4) && lmap::repeatsWhileHeld(VK_OEM_6));
        lmap::KeyPress key;
        lmap::TeleportGate gate;
        const auto press = [&](bool down, uint64_t nowMs) { return key.pressed(down) && gate.accept(nowMs); };
        CHECK(press(true, 1000));
        CHECK(!press(true, 1001) && !press(false, 1002));
        CHECK(!press(true, 3000));  // still in progress
        gate.finish(3100);
        CHECK(!press(false, 3200) && !press(true, 4599));  // one millisecond left
        CHECK(!press(true, 4600));  // holding through the end of cooldown does not fire
        CHECK(!press(false, 4601) && press(true, 4602));
        std::printf("[PASS] Teleport hotkey: icon hit radius, key edge, busy and cooldown\n");
    }

    {
        const auto chime = lmap::makeCollectChime();
        CHECK(chime.size() == 44 + 44100 * 45 / 100 * 2);
        CHECK(std::memcmp(chime.data(), "RIFF", 4) == 0);
        CHECK(std::memcmp(chime.data() + 36, "data", 4) == 0);
    }

    // Automatic sync delay
    {
        using D = lmap::AutoSyncDelay;
        CHECK(D::target(1.0 / 60.0, false) == 13 && D::target(1.0 / 60.0, true) == 25);
        CHECK(D::target(0.025, true) == 40);
        CHECK(D::target(0.0, false) == 0 && D::target(1.0, true) == 117);
        D d;
        CHECK(!d.update(1.0, 0.025, 5, false) && d.valueMs() == 40);  // too few frames seen
        CHECK(d.update(1.1, 0.025, 12, false) && d.valueMs() == 23);
        // Seen in game: the measure swings between 14 and 17 ms, the delay must stay put
        double now = 2.0;
        int seen = 13;
        D swing;
        CHECK(swing.update(now, 0.0155, 12, true));
        const int steady = swing.valueMs();
        for (int i = 0; i < 1200; ++i, now += 0.016) CHECK(!swing.update(now, (i / 35) % 2 ? 0.014 : 0.017, ++seen, true));
        CHECK(swing.valueMs() == steady);
        // A lasting change is followed
        for (int i = 0; i < 400; ++i, now += 0.033) d.update(now, 0.040, ++seen, false);
        CHECK(std::abs(d.valueMs() - 40) <= 4);
        const int kept = d.valueMs();
        CHECK(!d.update(now + 9.0, 0.020, 0, false) && d.valueMs() == kept);  // map reopened: last value kept

        // Frames counted while the map moves, started over when it closes
        lmap::CameraSyncBuffer buf;
        lmap::NativeMapSnapshot s = snap;
        for (int i = 0; i < 20; ++i) {
            s.fullComposite.c[3][0] += 1.0f;
            buf.push(1.0 + i * 0.030, s);
        }
        CHECK(buf.frameSamples() == 19 && std::fabs(buf.estGameFrameSec() - 0.030) < 0.001);
        buf.clear();
        CHECK(buf.frameSamples() == 0);

        // The player's own setting is kept, and a manual step starts from the delay in use
        lmap::OverlayAppState ast;
        ast.cfg.syncDelayMs = 55;
        ast.autoSyncDelayMs = 23;
        CHECK(ast.syncDelayMs() == 55);
        ast.cfg.autoSync = true;
        CHECK(ast.syncDelayMs() == 23 && ast.cfg.syncDelayMs == 55);
        std::printf("[PASS] Automatic sync delay: formula, steadiness, own setting kept\n");
    }

    // Inverse projection + visible world rect (pins culling): round-trip and
    // containment — every world point projecting into the margin-expanded
    // viewport must lie inside the rect, rotated camera included.
    {
        double wx = 0.0, wy = 0.0;
        CHECK(snap.unprojectNormToWorld(0.5f, 0.5f, wx, wy));
        CHECK(std::fabs(wx - 1000.0) < 0.01 && std::fabs(wy - 500.0) < 0.01);
        const double pts[4][2] = {{1000.0, 500.0}, {1400.0, 900.0}, {-2000.0, 2000.0}, {4000.0, -1000.0}};
        for (const auto& p : pts) {
            float pnx = 0.0f, pny = 0.0f;
            CHECK(snap.projectWorldToNorm(p[0], p[1], 10.0, pnx, pny));
            CHECK(snap.unprojectNormToWorld(pnx, pny, wx, wy));
            CHECK(std::fabs(wx - p[0]) < 0.05 && std::fabs(wy - p[1]) < 0.05);
        }
        double minWx = 0.0, minWy = 0.0, maxWx = 0.0, maxWy = 0.0;
        CHECK(snap.visibleWorldRect(1920.0f, 1080.0f, 24.0f, minWx, minWy, maxWx, maxWy));
        CHECK(std::fabs(minWx - (-2936.0)) < 1.0 && std::fabs(maxWx - 4936.0) < 1.0);
        CHECK(std::fabs(minWy - (-1756.0)) < 1.0 && std::fabs(maxWy - 2756.0) < 1.0);

        // Rotated camera (30 deg): the corner AABB must still contain every
        // point that projects into the expanded viewport.
        lmap::NativeMapSnapshot rot = snap;
        const double th = 30.0 * 3.141592653589793 / 180.0;
        const double cs = std::cos(th), sn = std::sin(th);
        rot.fullComposite = lmap::Mat4Col{};
        rot.fullComposite.c[0][0] = static_cast<float>(0.25 * cs);
        rot.fullComposite.c[1][0] = static_cast<float>(0.25 * sn);
        rot.fullComposite.c[3][0] = static_cast<float>(960.0 - 0.25 * cs * 1000.0 - 0.25 * sn * 500.0);
        rot.fullComposite.c[0][1] = static_cast<float>(0.25 * sn);
        rot.fullComposite.c[1][1] = static_cast<float>(-0.25 * cs);
        rot.fullComposite.c[3][1] = static_cast<float>(540.0 - 0.25 * sn * 1000.0 + 0.25 * cs * 500.0);
        rot.fullComposite.c[3][3] = 1.0f;
        CHECK(rot.visibleWorldRect(1920.0f, 1080.0f, 24.0f, minWx, minWy, maxWx, maxWy));
        for (double gx = -4000.0; gx <= 6000.0; gx += 137.0) {
            for (double gy = -3000.0; gy <= 4000.0; gy += 149.0) {
                float px = 0.0f, py = 0.0f;
                if (!rot.projectWorldToDip(gx, gy, 1920.0f, 1080.0f, px, py)) continue;
                if (px >= -24.0f && px <= 1920.0f + 24.0f && py >= -24.0f && py <= 1080.0f + 24.0f) {
                    CHECK(gx >= minWx - 0.5 && gx <= maxWx + 0.5 && gy >= minWy - 0.5 && gy <= maxWy + 0.5);
                }
            }
        }
        std::printf("[PASS] Inverse projection and visible world rect verified (incl. rotated camera)\n");
    }

    // VODKA at 150% DPI reports 5160x2160, but its matrix projects into 3440x1440.
    auto vodkawide = snap;
    vodkawide.vpW = 5160.0f;
    vodkawide.vpH = 2160.0f;
    vodkawide.fullComposite.c[3][0] += 760.0f;
    vodkawide.fullComposite.c[3][1] += 180.0f;
    CHECK(vodkawide.projectWorldToNorm(1000.0, 500.0, 10.0, nx, ny));
    CHECK(std::abs(nx - 1.0f / 3.0f) < 1e-5f && std::abs(ny - 1.0f / 3.0f) < 1e-5f);
    CHECK(vodkawide.resolveProjectionExtent(3439.0f, 1440.0f));
    float sx = 0.0f, sy = 0.0f;
    CHECK(vodkawide.projectWorldToDip(1400.0, 900.0, 3439.0f / 1.5f, 1440.0f / 1.5f, sx, sy));
    CHECK(std::abs(sx * 1.5f - 1820.0f) < 0.01f && std::abs(sy * 1.5f - 620.0f) < 0.01f);
    auto matchingViewport = snap;
    CHECK(!matchingViewport.resolveProjectionExtent(1920.0f, 1080.0f));
    auto scaledProjection = snap;
    scaledProjection.vpW = 2880.0f;
    scaledProjection.vpH = 1620.0f;
    scaledProjection.fullComposite.c[3][0] += 480.0f;
    scaledProjection.fullComposite.c[3][1] += 270.0f;
    CHECK(!scaledProjection.resolveProjectionExtent(1920.0f, 1080.0f));

    // Forcing 3440x1440 in the launcher: the 4K map matrix and the 5160x2160 UI coexist.
    auto forcedOutput = snap;
    forcedOutput.vpW = 5160.0f;
    forcedOutput.vpH = 2160.0f;
    forcedOutput.fullComposite.c[3][0] += 960.0f;
    forcedOutput.fullComposite.c[3][1] += 540.0f;
    CHECK(forcedOutput.projectWorldToNorm(1000.0, 500.0, 10.0, nx, ny));
    CHECK(std::abs(nx - 1920.0f / 5160.0f) < 1e-5f && std::abs(ny - 0.5f) < 1e-5f);
    CHECK(forcedOutput.resolveProjectionExtent(3439.0f, 1440.0f));
    CHECK(forcedOutput.vpW == 3840.0f && forcedOutput.vpH == 2160.0f);
    CHECK(forcedOutput.projectWorldToDip(1400.0, 900.0, 3439.0f / 1.5f, 1440.0f / 1.5f, sx, sy));
    CHECK(std::abs(sx - (2020.0f / 3840.0f) * (3439.0f / 1.5f)) < 0.01f);
    CHECK(std::abs(sy - (980.0f / 2160.0f) * (1440.0f / 1.5f)) < 0.01f);
    lmap::MapProjectionExtent projection;
    auto movingCamera = forcedOutput;
    movingCamera.vpW = 5160.0f;
    projection.apply(movingCamera, 3439, 1440);
    CHECK(movingCamera.vpW == 3840.0f);
    movingCamera.vpW = 5160.0f;
    movingCamera.fullComposite.c[3][0] += 20.0f;
    projection.apply(movingCamera, 3439, 1440);
    CHECK(movingCamera.vpW == 3840.0f);
    movingCamera.vpW = 5160.0f;
    projection.apply(movingCamera, 2560, 1440);
    CHECK(movingCamera.vpW == 5160.0f);
    std::printf("[PASS] VODKA ultrawide projection at 150%% DPI and with forced output resolution\n");

    // 3. CameraSyncBuffer motion-sync tests (keyframe dedup, positive delay lerp, resting anchor, negative extrap + stop decay)
    {
        lmap::CameraSyncBuffer buf;
        // Game pans at 45 FPS (~22ms/frame), +100m in X per game frame; overlay polls every 8ms
        auto s0 = makePanSnap(1000.0f, 500.0f);
        auto s1 = makePanSnap(1100.0f, 500.0f);
        auto s2 = makePanSnap(1200.0f, 500.0f);
        auto s3 = makePanSnap(1300.0f, 500.0f);

        buf.push(1.000, s0);
        buf.push(1.008, s0);  // duplicate same game frame -> must NOT create staircase entry
        buf.push(1.016, s0);
        buf.push(1.022, s1);
        buf.push(1.030, s1);
        buf.push(1.044, s2);
        buf.push(1.066, s3);
        CHECK(buf.size() == 4);
        lmap::NativeMapSnapshot held{};
        CHECK(buf.holdLast(1.140, 33, held));
        CHECK(held.camCenterX == s3.camCenterX);
        // A capture missed mid-pan stays on the delayed timeline (targetT=1.047, between s2@1.044 and s3@1.066)
        CHECK(buf.holdLast(1.080, 33, held));
        CHECK(std::fabs(held.camCenterX - (1200.0f + 100.0f * 3.0f / 22.0f)) < 0.5f);
        CHECK(buf.holdLast(1.080, 0, held));
        CHECK(held.camCenterX == s3.camCenterX);
        CHECK(!buf.holdLast(1.170, 33, held));

        // Positive delay: at now=1.066 with delay=33ms -> targetT=1.033 (exact midpoint between s1@1.022 and s2@1.044)
        lmap::NativeMapSnapshot out{};
        CHECK(buf.sample(1.066, 33, out));
        CHECK(std::fabs(out.camCenterX - 1150.0f) < 0.5f);
        CHECK(out.projectWorldToNorm(1150.0, 500.0, 10.0, nx, ny));
        CHECK(std::fabs(nx - 0.5f) < 1e-4f);

        // Zero delay: returns freshest keyframe immediately
        CHECK(buf.sample(1.066, 0, out));
        CHECK(std::fabs(out.camCenterX - 1300.0f) < 1e-4f);

        // Negative delay (-11ms) while actively moving: extrapolates half a frame ahead (1350.0)
        CHECK(buf.sample(1.066, -11, out));
        CHECK(std::fabs(out.camCenterX - 1350.0f) < 1.0f);

        // Once stopped (age > 2.6 * dt), negative delay settles cleanly to exact resting position (1300.0)
        CHECK(buf.sample(1.140, -11, out));
        CHECK(std::fabs(out.camCenterX - 1300.0f) < 1e-4f);

        // Resting anchor test: idle for 2 seconds, then starts panning to s4@3.140
        buf.push(3.124, s3);  // last seen stationary
        auto s4 = makePanSnap(1400.0f, 500.0f);
        buf.push(3.140, s4);
        // The anchor is spread one estimated game frame back (est ~= 21 ms after
        // the 22 ms gaps above), not placed at the last poll that saw s3: the
        // delayed sample starts moving earlier instead of holding still for the
        // whole sync delay and then crossing a game frame of motion in 4 ms.
        // Sample at now=3.172 with delay=40ms -> targetT=3.132, between
        // anchor@3.119 and s4@3.140: 1300 + 100 * 0.619 ~= 1361.9.
        CHECK(buf.sample(3.172, 40, out));
        CHECK(std::fabs(out.camCenterX - 1361.9f) < 1.0f);

        // One long game frame (110 ms) in the middle of a pan: the pins hold, then follow the map
        buf.push(3.162, makePanSnap(1500.0f, 500.0f));
        buf.push(3.268, makePanSnap(1500.0f, 500.0f));
        buf.push(3.272, makePanSnap(2000.0f, 500.0f));
        CHECK(buf.sample(3.300, 40, out));  // targetT=3.260: the map has not jumped yet
        CHECK(std::fabs(out.camCenterX - 1500.0f) < 1.0f);
        CHECK(buf.sample(3.312, 40, out));
        CHECK(std::fabs(out.camCenterX - 2000.0f) < 1.0f);
    }
    std::printf("[PASS] CameraSyncBuffer latency compensation, dedup, resting anchor & stop-decay verified\n");

    {
        std::vector<lmap::FocusRecord> previous{{0x101, 10, {}}, {0x201, 20, {}},
                                                {0x301, 30, {}}, {0x401, 40, {}}};
        auto current = previous;
        current[1].bytes[0x114] = 8;
        current[0].bytes[1] = current[2].bytes[1] = 1;
        current[0].bytes[2] = current[1].bytes[2] = current[2].bytes[2] = 2;
        current[3] = {0x401, 41, {}};
        current[3].bytes[3] = 3;
        current.push_back({0x501, 50, {}});
        current.back().bytes[4] = 4;
        std::vector<lmap::FocusOffsetDiff> offsets;
        CHECK(lmap::diffFocusRecords(previous, current, offsets) == 3);
        CHECK(offsets[0x114].count == 1);
        CHECK(offsets[0x114].changes[0].handle == 0x201);
        CHECK(offsets[0x114].changes[0].mapGenieId == 20);
        CHECK(offsets[0x114].changes[0].before == 0 && offsets[0x114].changes[0].after == 8);
        CHECK(offsets[1].count == 2);
        CHECK(offsets[2].count == 3);
        CHECK(offsets[3].count == 0 && offsets[4].count == 0);
        CHECK(lmap::diffFocusRecords({}, current, offsets) == 0);
        CHECK(offsets[0x114].count == 0);
    }
    {
        // Blip probe: the pool's slot rule (VISE 0.8.0) and the nearest marker within the distance
        CHECK(lmap::blipSlotUsed(0x05000003u, 0x3u));
        CHECK(!lmap::blipSlotUsed(0x05000001u, 0x3u));
        CHECK(!lmap::blipSlotUsed(0x85000003u, 0x3u));
        CHECK(lmap::blipSlotAlive(7u, 0x05000003u, 0x3u, (7u << 8u) | 0x05u, 0, 1));
        CHECK(!lmap::blipSlotAlive(7u, 0x05000003u, 0x3u, (7u << 8u) | 0x06u, 0, 1));
        CHECK(!lmap::blipSlotAlive(7u, 0x05000003u, 0x3u, (7u << 8u) | 0x05u, 1, 1));
        CHECK(!lmap::blipSlotAlive(7u, 0x05000003u, 0x3u, (7u << 8u) | 0x05u, 0, 0));
        lmap::BlipPoolHeader header;
        header.entries = 0x1000u;
        header.flags = 0x2000u;
        header.stride = lmap::kBlipStride;
        header.count = 4096u;
        CHECK(lmap::blipPoolLayoutOk(header));
        header.stride = 0x140u;
        CHECK(!lmap::blipPoolLayoutOk(header));
        header.stride = lmap::kBlipStride;
        header.count = lmap::kBlipPoolMaxCount + 1u;
        CHECK(!lmap::blipPoolLayoutOk(header));

        auto ds = std::make_unique<lmap::Dataset>();  // its grids are too big for the stack
        for (double x : {0.0, 40.0, 100.0}) {
            lmap::Marker m;
            m.wx = x;
            m.wy = 0.0;
            ds->markers.push_back(m);
        }
        ds->buildWorldGrid();
        ds->loaded = true;
        const lmap::ProbeMatch found = lmap::nearestMarker(*ds, 30.0, 0.0, 60.0);
        CHECK(found.marker == 1 && std::fabs(found.dist - 10.0) < 1e-9);
        CHECK(lmap::nearestMarker(*ds, 300.0, 0.0, 60.0).marker == -1);
        CHECK(lmap::nearestMarker(*ds, 70.0, 0.0, 25.0).marker == -1);
        std::printf("[PASS] Blip probe: slot rule of the game's pool, nearest marker within the distance\n");
    }

    {
        using namespace lmap;
        // Recreate the pool's fixed-location layout with a stock Ammu-Nation
        // observation from the archived probe. No getter is invoked.
        std::vector<uint8_t> entry(kBlipStride);
        std::array<uint8_t, 0x34> pool{};
        std::array<uintptr_t, 6> vtable{};
        struct Location {
            uintptr_t table;
            uintptr_t flags;
            std::array<float, 3> xyz;
        } location{reinterpret_cast<uintptr_t>(vtable.data()), 0, {-2138.3f, -5535.2f, 5.3f}};
        const auto store = [](auto& bytes, size_t offset, auto value) {
            std::memcpy(bytes.data() + offset, &value, sizeof(value));
        };
        uint32_t flags = 0x01000001u;
        uintptr_t poolPointer = reinterpret_cast<uintptr_t>(pool.data());
        const uintptr_t global = reinterpret_cast<uintptr_t>(&poolPointer);
        vtable[5] = global - kBlipPoolRva + kBlipFixedCoordsGetterRva;
        store(pool, 0x00, reinterpret_cast<uintptr_t>(entry.data()));
        store(pool, 0x08, kBlipStride);
        store(pool, 0x0C, 1u);
        store(pool, 0x28, reinterpret_cast<uintptr_t>(&flags));
        store(pool, 0x30, 1u);
        store(entry, kBlipHandleOff, 1u);
        store(entry, kBlipPublishedOff, uint8_t{1});
        store(entry, kBlipLocationOff, reinterpret_cast<uintptr_t>(&location));
        BlipPoolHeader header;
        ProbeBlip blip;
        size_t count = 0;
        uint32_t unreadable = 0;
        CHECK(readBlipPool(global, &header, &blip, 1, &count, &unreadable) == PoolRead::Ok);
        CHECK(count == 1 && unreadable == 0 && blip.positionRead);
        CHECK(blip.x == location.xyz[0] && blip.y == location.xyz[1] && blip.z == location.xyz[2]);
        ++vtable[5];
        CHECK(readBlipPool(global, &header, &blip, 1, &count, &unreadable) == PoolRead::Ok);
        CHECK(count == 1 && unreadable == 0 && !blip.positionRead);
        store(entry, kBlipLocationOff, uintptr_t{1});
        CHECK(readBlipPool(global, &header, &blip, 1, &count, &unreadable) == PoolRead::Ok);
        CHECK(count == 0 && unreadable == 1);
        const std::unordered_set<uint32_t> ours{1};
        BlipPoolUsage usage;
        CHECK(readBlipPool(global, &header, nullptr, 1, &count, &unreadable, nullptr, 1, &usage, &ours) == PoolRead::Ok);
        CHECK(header.count == 1 && usage.used == 1 && usage.owned == 1 && usage.nonModLive == 0);
        usage = {};
        CHECK(readBlipPool(global, &header, nullptr, 1, &count, &unreadable, nullptr, 1, &usage) == PoolRead::Ok);
        CHECK(usage.used == 1 && usage.owned == 0 && usage.nonModLive == 1);
        store(entry, kBlipPublishedOff, uint8_t{0});
        usage = {};
        CHECK(readBlipPool(global, &header, nullptr, 1, &count, &unreadable, nullptr, 1, &usage, &ours) == PoolRead::Ok);
        CHECK(usage.used == 1 && usage.owned == 0 && usage.nonModLive == 0);
        size_t omitted = 0;
        store(entry, kBlipPublishedOff, uint8_t{1});
        CHECK(readBlipPool(global, &header, &blip, 1, &count, &unreadable, nullptr, 1, nullptr,
                           &ours, nullptr, &omitted) == PoolRead::Ok);
        CHECK(count == 0 && unreadable == 0 && omitted == 1);

        // Unused slots also consume the deadline. A fake 0.2 ms slot cost and
        // a 0.5 ms budget allow three slots, for at most one slot of overrun.
        constexpr uint32_t slots = 19;
        std::vector<uint32_t> slotFlags(slots, 0);
        store(pool, 0x0C, slots);
        store(pool, 0x28, reinterpret_cast<uintptr_t>(slotFlags.data()));
        static int64_t clockUs;
        const auto clock = []() -> int64_t {
            const auto now = clockUs;
            clockUs += 200;
            return now;
        };
        uint32_t cursor = 0;
        for (unsigned tick = 0; cursor < slots; ++tick) {
            CHECK(tick < 7);
            clockUs = 1;
            const TickBudget budget(clock, 500);
            const uint32_t before = cursor;
            CHECK(readBlipPool(global, &header, &blip, 1, &count, &unreadable, &cursor, slots, nullptr,
                               nullptr, &budget) == PoolRead::Ok);
            const auto processed = cursor - before;
            CHECK(processed == std::min(3u, slots - before) && processed * 200 <= 500 + 200);
        }
        // Calibrate the expected number of budgeted ticks with the observed
        // pool size and a mix of owned, mapped, unmapped and unused slots.
        constexpr uint32_t observedSlots = 3300, ownSlots = 874, liveStock = 132;
        entry.resize(observedSlots * kBlipStride);
        slotFlags.resize(observedSlots);
        store(pool, 0x00, reinterpret_cast<uintptr_t>(entry.data()));
        store(pool, 0x0C, observedSlots);
        store(pool, 0x28, reinterpret_cast<uintptr_t>(slotFlags.data()));
        vtable[5] = global - kBlipPoolRva + kBlipFixedCoordsGetterRva;
        constexpr uint32_t mappedSprite = 0x48B01986u;
        std::array<uint32_t, 3> spriteData{0, 0, mappedSprite};
        std::unordered_set<uint32_t> owns, mapped{mappedSprite};
        for (uint32_t i = 0; i < ownSlots + liveStock; ++i) {
            const size_t offset = i * kBlipStride;
            const uint32_t handle = (i << 8u) | 1u;
            slotFlags[i] = 0x01000001u;
            store(entry, offset + kBlipHandleOff, handle);
            store(entry, offset + kBlipPublishedOff, uint8_t{1});
            store(entry, offset + kBlipLocationOff, reinterpret_cast<uintptr_t>(&location));
            if (i < ownSlots) owns.insert(handle);
            else if (i % 2 == 0) store(entry, offset + kBlipSpriteOff, reinterpret_cast<uintptr_t>(spriteData.data()));
        }
        cursor = 0;
        ScanPassTiming timing;
        omitted = 0;
        size_t matches = 0;
        std::array<ProbeBlip, 8> scratch;
        while (cursor < observedSlots) {
            const auto start = qpcNow();
            const TickBudget budget;
            while (cursor < observedSlots && budget.available()) {
                CHECK(readBlipPool(global, &header, scratch.data(), scratch.size(), &count, &unreadable, &cursor,
                                   static_cast<uint32_t>(scratch.size()), nullptr, &owns, &budget, &omitted,
                                   &mapped) == PoolRead::Ok);
                CHECK(unreadable == 0);
                matches += count;
            }
            timing.add(static_cast<uint64_t>((qpcNow() - start) * 1000000 / qpcFrequency()));
        }
        CHECK(omitted == ownSlots && matches == liveStock / 2);
        std::printf("[INFO] Synthetic stock scan: %u slots, %.3f ms, %u ticks, max %.3f ms/tick\n",
                    observedSlots, timing.totalUs / 1000.0, timing.ticks, timing.maxUs / 1000.0);
        CHECK(canScanStockBlips(Config::kServicesPinMode, false));
        CHECK(!canScanStockBlips(Config::kServicesPinMode, true));
        for (const int mode : {-1, 1, 2}) {
            CHECK(!canScanStockBlips(mode, false) && !canScanStockBlips(mode, true));
        }
        CHECK(plainPopupDescription(L"**Security:** [High](https://example.test/a(b))\n<HTTPS://example.test/>") ==
              L"Security: High\n");
        CHECK(plainPopupDescription(L"Already plain [text].") == L"Already plain [text].");
        const auto [hint, notes] = splitSafeHint(
            L"Safe code: 0300. Code location: on the wall map.\n\n"
            L"The safe code changes each time. Code location: on the worktable.\n\nSecurity: High");
        CHECK(hint == L"Safe code: 0300. Code location: on the wall map.\n\n"
                      L"The safe code changes each time. Code location: on the worktable.");
        CHECK(notes == L"Security: High");
        const auto [viHint, viNotes] = splitSafeHint(L"M\u00e3 k\u00e9t: 7777.\n\nOther notes");
        CHECK(viHint == L"M\u00e3 k\u00e9t: 7777." && viNotes == L"Other notes");
        const auto [frHint, frNotes] = splitSafeHint(L"Le code du coffre varie.");
        CHECK(frHint == L"Le code du coffre varie." && frNotes.empty());
        const auto [emptyHint, normalNotes] = splitSafeHint(L"Location: near the docks.\n\nSafe code: 1234.");
        CHECK(emptyHint.empty() && normalNotes == L"Location: near the docks.\n\nSafe code: 1234.");
        std::printf("[PASS] Blip pool: fixed coordinates, unsupported getter and unreadable location\n");
    }

    {
        auto ds = std::make_unique<lmap::Dataset>();
        const auto addPin = [&](int64_t id, int category, double wx) {
            lmap::Marker pin;
            pin.id = id;
            pin.catId = category;
            pin.wx = wx;
            pin.wy = 100.0;
            ds->markers.push_back(pin);
        };
        addPin(1, 10, 115.0);
        addPin(2, 20, 100.0);
        addPin(3, 10, 216.0);
        addPin(4, 10, 310.0);
        addPin(5, 10, 303.0);
        ds->buildWorldGrid();
        ds->loaded = true;

        const std::unordered_map<uint32_t, int> types{{0x1234u, 10}};
        const std::vector<lmap::ProbeBlip> gameBlips{
            {1, 0, 0, 0x1234u, 100.0f, 100.0f, 25.0f},
            {2, 0, 0, 0x1234u, 200.0f, 100.0f, 0.0f},
            {3, 0, 0, 0x1234u, 300.0f, 100.0f, 0.0f},
            {4, 0, 0, 0x5678u, 216.0f, 100.0f, 0.0f},
        };
        std::set<int64_t> hidden;
        for (const auto& blip : gameBlips) {
            const auto* marker = lmap::gameBlipDuplicate(*ds, blip, types);
            if (marker) hidden.insert(marker->id);
        }
        CHECK(hidden.size() == 2 && hidden.count(1) == 1 && hidden.count(5) == 1);
        CHECK(lmap::gameBlipDuplicate(*ds, gameBlips[0], types, 20.0, 0.0) == nullptr);
        CHECK(lmap::gameBlipDuplicate(*ds, gameBlips[1], types, -20.0, 0.0) == &ds->markers[2]);
        ds->markers[2].positionOverridden = true;
        CHECK(lmap::gameBlipDuplicate(*ds, gameBlips[1], types, -20.0, 0.0) == nullptr);
        std::printf("[PASS] Game pins: only the nearest same-category pin within 15 m of a known sprite is hidden\n");
    }

    {
        // The mouse over the map: Windows sends the wheel to the window under the cursor, so the
        // overlay must let it through to the game's window (another thread) while the menu is closed,
        // and keep it while the menu is open. Two small real windows, no input sent.
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"LeonidaVerifyMouseWnd";
        RegisterClassW(&wc);
        std::atomic<HWND> game{nullptr};
        std::atomic<bool> created{false};
        std::thread gameThread([&] {
            HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"",
                                     WS_POPUP, 0, 0, 40, 40, nullptr, nullptr, wc.hInstance, nullptr);
            ShowWindow(h, SW_SHOWNOACTIVATE);
            game = h;
            created = true;
            MSG m;
            while (GetMessageW(&m, nullptr, 0, 0) > 0) {
                if (m.message == WM_APP) break;
                DispatchMessageW(&m);
            }
            if (h) DestroyWindow(h);
        });
        while (!created) Sleep(1);
        HWND overlay = CreateWindowExW(lmap::overlayExStyle(false), wc.lpszClassName, L"", WS_POPUP,
                                       0, 0, 40, 40, nullptr, nullptr, wc.hInstance, nullptr);
        HWND under[4] = {};
        const bool menu[4] = {false, true, false, true};
        for (int i = 0; i < 4; ++i) {
            lmap::applyOverlayStyle(overlay, menu[i]);
            ShowWindow(overlay, SW_SHOWNOACTIVATE);
            SetWindowPos(overlay, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            under[i] = WindowFromPoint(POINT{20, 20});
        }
        DestroyWindow(overlay);
        // Copy mode (Wine): the picture given by UpdateLayeredWindow, its backdrop black at alpha 1 with the menu open
        HWND copied = CreateWindowExW(lmap::overlayExStyle(false, true), wc.lpszClassName, L"", WS_POPUP,
                                      0, 0, 40, 40, nullptr, nullptr, wc.hInstance, nullptr);
        HWND underCopied[2] = {};
        {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = 40;
            bi.bmiHeader.biHeight = -40;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            HDC dc = CreateCompatibleDC(nullptr);
            void* bits = nullptr;
            HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            HGDIOBJ old = SelectObject(dc, bmp);
            for (int i = 0; i < 2; ++i) {
                const bool open = i == 1;
                std::fill_n(static_cast<uint32_t*>(bits), 40 * 40, open ? 0x01000000u : 0u);
                lmap::applyOverlayStyle(copied, open, true);
                POINT from{0, 0};
                SIZE size{40, 40};
                BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
                CHECK(UpdateLayeredWindow(copied, nullptr, nullptr, &size, dc, &from, 0, &blend, ULW_ALPHA));
                ShowWindow(copied, SW_SHOWNOACTIVATE);
                SetWindowPos(copied, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                underCopied[i] = WindowFromPoint(POINT{20, 20});
            }
            SelectObject(dc, old);
            DeleteObject(bmp);
            DeleteDC(dc);
        }
        DestroyWindow(copied);
        const HWND gameWnd = game;
        PostMessageW(gameWnd, WM_APP, 0, 0);
        gameThread.join();
        CHECK(gameWnd && overlay);
        CHECK(under[1] == overlay && under[3] == overlay);  // menu open: its list scrolls
        CHECK(under[0] == gameWnd && under[2] == gameWnd);  // menu closed: the map zooms
        CHECK(copied && underCopied[0] == gameWnd && underCopied[1] == copied);
    }
    std::printf("[PASS] Overlay window: the mouse wheel goes to the game, to the menu while it is open (copy mode too)\n");

    {
        // Collected game pins: selection in the active mode and persistence of both settings.
        using lmap::CollectedDisplay;
        const auto path = std::filesystem::temp_directory_path() / "blipmap_collected_display_test.ini";
        auto data = std::make_unique<lmap::MapDataStore>();
        auto& ds = data->mapgenie;
        ds.loaded = true;
        ds.categories.resize(2);
        for (int i = 0; i < 2; ++i) {
            ds.categories[i].enabled = true;
            ds.categories[i].pinMode = i;
        }
        ds.markers.resize(3);
        for (int i = 0; i < 3; ++i) {
            auto& marker = ds.markers[i];
            marker.catIndex = i == 2 ? 0 : 1;
            marker.collectedCached = i != 1;
            marker.progressKey = std::to_string(i);
            marker.wx = i;
        }
        ds.buildWorldGrid();

        lmap::Config written, read;
        CHECK(written.collectedDisplay == CollectedDisplay::Hide);
        for (const auto display : {CollectedDisplay::Dim, CollectedDisplay::Hide}) {
            written.collectedDisplay = display;
            CHECK(written.save(path));
            CHECK(read.load(path) && read.collectedDisplay == display);
            const bool dim = read.collectedDisplay == CollectedDisplay::Dim;
            std::vector<lmap::MapDataStore::NearbyMarker> pins;
            data->nearestUncollected(0.0, 0.0, 100.0, 10, pins, dim, 1);
            CHECK(pins.size() == (dim ? 2u : 1u));
            CHECK(pins.back().progressKey == "1" && !pins.back().collected);
            if (dim) CHECK(pins.front().progressKey == "0" && pins.front().collected);
        }
        std::filesystem::remove(path);
        std::printf("[PASS] Game pins: hide and dim collected pins, collected_display INI round trip\n");
    }

    {
        const auto folder = std::filesystem::temp_directory_path() / ("lmt_exact_" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(folder);
        const auto json = folder / "mapgenie.json";
        CHECK(lmap::writeWholeFile(json, R"({
            "groups":[{"id":1,"name":"Loot","categories":[{"id":2,"name":"Safe"},{"id":3,"name":"Service"}]}],
            "markers":[
                {"id":1,"catId":2,"wx":2,"wy":3},
                {"id":2,"catId":2,"wx":4,"wy":5},
                {"id":3,"catId":2,"wx":6,"wy":7},
                {"id":4,"catId":3,"wx":111,"wy":-200}
            ]})"));
        CHECK(lmap::writeWholeFile(folder / "exact_positions.txt",
            "# x/y/z and x/y rows\nmg:1 110 -200 -8.5 raw_one\nmg:2 130 -200 raw_two\n"));
        auto data = std::make_unique<lmap::MapDataStore>();
        auto& ds = data->mapgenie;
        CHECK(ds.loadFromJson(json, data->progress));
        CHECK(ds.markers.size() == 4);
        CHECK(ds.markers[0].wx == 110 && ds.markers[0].wy == -200 && ds.markers[0].wz == -8.5);
        CHECK(ds.markers[1].wx == 130 && ds.markers[1].wy == -200 && !ds.markers[1].wz);
        CHECK(ds.markers[2].wx == 6 && ds.markers[2].wy == 7 && !ds.markers[2].positionOverridden);

        ds.setAllCategories(true);
        ds.categories[0].pinMode = 1;
        ds.categories[1].pinMode = 0;
        CHECK(data->pickWaypointTarget(111, -200, 1).index == 0);
        CHECK(data->pickWaypointTarget(150, -200, 1).index == 1);
        CHECK(!data->pickWaypointTarget(150.1, -200, 1).valid());
        ds.markers[0].collectedCached = true;
        CHECK(!data->pickWaypointTarget(111, -200, 1).valid());
        std::filesystem::remove_all(folder);
    }

    // 4. Load the MapGenie dataset
    lmap::OverlayAppState st;
    st.baseDir = assetsDir;
    st.cfg = cfg;
    st.nativeMap = snap;
    CHECK(st.data.loadAll(assetsDir));
    CHECK(st.data.mapgenie.markers.size() > 4000);
    {
        auto data = std::make_unique<lmap::MapDataStore>();
        CHECK(data->loadAll(assetsDir));
        data->mapgenie.setAllCategories(true);
        std::vector<lmap::MapDataStore::NearbyMarker> candidates;
        for (int mode = -1; mode < lmap::Config::kPinModes; ++mode) {
            for (bool dim : {false, true}) {
                data->nearestUncollected(0.0, 0.0, 1.0e7, data->mapgenie.markers.size(), candidates, dim, mode);
                for (const auto& pin : candidates) CHECK(pin.category && pin.category->id != 29149);
            }
        }

        unsigned sites = 0;
        std::vector<lmap::WorldPoint> markers;
        constexpr size_t counts[] = {5, 7, 6, 6, 6, 0, 5, 6};
        for (const auto& site : data->mapgenie.markers) {
            if (site.catId != 29148) continue;
            CHECK(!site.positionOverridden && !site.wz);
            const auto ref = data->pickWaypointTarget(site.wx, site.wy, 1);
            CHECK(data->getMarker(ref) == &site);
            CHECK(site.id >= 1098975 && site.id <= 1098982);
            data->uncollectedDiveTreasures(ref, markers);
            CHECK(markers.size() == counts[site.id - 1098975]);
            ++sites;
            if (site.id == 1098975) {
                const lmap::WorldPoint snuffBox{-3251.557373046875, -7489.97119140625, -10.930463790893555};
                CHECK(std::find(markers.begin(), markers.end(), snuffBox) != markers.end());
                CHECK(data->markCollectedKeys({"mg:1098837"}, false) == 1);
                data->uncollectedDiveTreasures(ref, markers);
                CHECK(markers.size() == 4 && std::find(markers.begin(), markers.end(), snuffBox) == markers.end());
            }
        }
        CHECK(sites == 8);
        data->uncollectedDiveTreasures({}, markers);
        CHECK(markers.empty());
        std::printf("[PASS] Dive sites: exact treasure targets skip collected items and never become pin candidates\n");
    }
    {
        // Game pins: one pin mode shown at a time (data/pin_modes.txt), every MapGenie category in one
        auto& mg = st.data.mapgenie;
        int cats[lmap::Config::kPinModes] = {}, markers[lmap::Config::kPinModes] = {};
        for (const auto& c : mg.categories) {
            CHECK(c.pinMode >= 0 && c.pinMode < lmap::Config::kPinModes);
            ++cats[c.pinMode];
        }
        for (const auto& marker : mg.markers) {
            CHECK(marker.catIndex >= 0 && marker.catIndex < static_cast<int>(mg.categories.size()));
            ++markers[mg.categories[marker.catIndex].pinMode];
        }
        CHECK(cats[0] == 63 && cats[1] == 37 && cats[2] == 51);
        CHECK(markers[0] == 1810 && markers[1] == 1651 && markers[2] == 901);
        const auto category = [&](int id) -> const lmap::Category& {
            return mg.categories.at(mg.catIdToIndex.at(id));
        };
        const auto pin = [&](int64_t id) {
            return std::find_if(mg.markers.begin(), mg.markers.end(),
                                [id](const auto& marker) { return marker.id == id; });
        };
        const auto gangCar = pin(1091193);
        const auto openWorldCar = pin(1109685);
        CHECK(gangCar != mg.markers.end() && gangCar->catId == 30296);
        CHECK(openWorldCar != mg.markers.end() && openWorldCar->catId != 30296);
        CHECK(category(30296).totalCount == 20 && category(30296).iconRect.x == 672);
        CHECK(category(openWorldCar->catId).iconRect.x == category(29096).iconRect.x);
        CHECK(category(10296).totalCount == 106 && category(10296).iconRect.valid());
        CHECK(category(10296).iconRect.y != category(29083).iconRect.y);

        std::vector<bool> before;
        for (const auto& c : mg.categories) before.push_back(c.enabled);
        mg.setAllCategories(true);
        for (int mode = 0; mode < lmap::Config::kPinModes; ++mode) {
            const auto [enabled, total] = mg.countPinCategories(mode);
            CHECK(enabled == static_cast<size_t>(cats[mode]) && enabled == total);
        }
        for (auto& category : mg.categories) {
            if (category.pinMode == 2) category.enabled = false;
        }
        CHECK(mg.countPinCategories(2).enabled == 0 && mg.countPinCategories(2).total == 51);
        CHECK(mg.countPinCategories(0).enabled == 63 && mg.countPinCategories(1).enabled == 37);
        mg.setAllCategories(true);
        std::vector<lmap::MapDataStore::NearbyMarker> inMode;
        st.data.nearestUncollected(0.0, 0.0, 1.0e7, 100000, inMode, true, 1);
        CHECK(inMode.size() == 1606);
        for (const auto& n : inMode) CHECK(n.category && n.category->pinMode == 1);

        std::ifstream reviewedTypes(assetsDir / "data" / "game_blip_types.txt");
        const auto stockTypes = lmap::loadGameBlipTypes(reviewedTypes, mg);
        CHECK(stockTypes.at(0x66DB6F9Du) == 29041);
        CHECK(stockTypes.at(0x6A226E4Eu) == 29033 && stockTypes.at(0x5EB74940u) == 29055);
        CHECK(stockTypes.at(0x40523E2Eu) == 29029);
        std::unordered_set<int64_t> sprayPins;
        for (const auto& xy : {std::pair{-2962.3f, -3442.2f}, std::pair{-6427.5f, -6280.6f},
                               std::pair{-2484.5f, -6042.4f}}) {
            const lmap::ProbeBlip spray{1, 0, 0, 0x40523E2Eu, xy.first, xy.second};
            const auto* duplicate = lmap::gameBlipDuplicate(mg, spray, stockTypes);
            CHECK(duplicate && duplicate->catId == 29029);
            sprayPins.insert(duplicate->id);
        }
        CHECK(sprayPins.size() == 3);
        CHECK(!stockTypes.contains(0x682549AAu));
        CHECK(!stockTypes.contains(0x9386A142u) && !stockTypes.contains(0x7FEC961Bu));
        std::istringstream proposals("# Synthetic mappings for all modes\nA0 29041\nA1 29114\nA2 29019\nA3 -1\n");
        const auto proposedTypes = lmap::loadGameBlipTypes(proposals, mg);
        CHECK(proposedTypes.size() == 1 && proposedTypes.at(0xA0u) == 29041);
        const std::array proposedCategories{29041, 29114, 29019};
        for (int mode = 0; mode < lmap::Config::kPinModes; ++mode) {
            const int category = proposedCategories[mode];
            const auto marker = std::find_if(mg.markers.begin(), mg.markers.end(),
                [&](const auto& entry) { return entry.catId == category; });
            CHECK(marker != mg.markers.end());
            const lmap::ProbeBlip stock{1, 0, 0, 0xA0u + static_cast<uint32_t>(mode),
                                       static_cast<float>(marker->wx), static_cast<float>(marker->wy)};
            const auto* duplicate = lmap::gameBlipDuplicate(mg, stock, proposedTypes);
            const bool services = mode == lmap::Config::kServicesPinMode;
            if (services) CHECK(duplicate && duplicate->id == marker->id);
            else CHECK(!duplicate);
            const std::unordered_set<int64_t> dupes{marker->id};
            lmap::MapDataStore::PinExclusions exclusions;
            st.data.nearestUncollected(marker->wx, marker->wy, 25.0, 100, inMode, true, mode, &dupes, 0.0, 0.0,
                                           &exclusions);
            CHECK(exclusions.dupes == (services ? 1 : 0));
            CHECK(std::none_of(inMode.begin(), inMode.end(), [&](const auto& pin) { return pin.markerId == marker->id; })
                  == services);
        }

        // A group of two modes: its switch moves only the categories of the shown mode, and is kept
        int robberies = -1;
        for (int g = 0; g < static_cast<int>(mg.groups.size()); ++g) if (mg.groups[g].name == "Robberies") robberies = g;
        CHECK(robberies >= 0);
        int loot = 0, services = 0;
        for (int ci : mg.groups[robberies].categoryIndices) (mg.categories[ci].pinMode == 1 ? loot : services) += 1;
        CHECK(loot == 3 && services == 10);
        mg.toggleGroup(robberies, 1);
        CHECK(mg.countPinCategories(1).enabled == 34 && mg.countPinCategories(0).enabled == 63);
        const auto tmpModes = std::filesystem::temp_directory_path() / "blipmap_modes_test.txt";
        CHECK(st.data.saveFilters(tmpModes));
        mg.setAllCategories(true);
        CHECK(st.data.loadFilters(tmpModes));
        std::filesystem::remove(tmpModes);
        for (int ci : mg.groups[robberies].categoryIndices) CHECK(mg.categories[ci].enabled == (mg.categories[ci].pinMode != 1));
        mg.toggleGroup(robberies, 1);
        for (int ci : mg.groups[robberies].categoryIndices) CHECK(mg.categories[ci].enabled);
        for (size_t i = 0; i < before.size(); ++i) mg.categories[i].enabled = before[i];

        // The icons of each mode: one slot per atlas cell, at half size, every category served
        lmap::RgbaImage atlas;
        for (const auto& c : mg.categories) {
            atlas.width = std::max(atlas.width, c.iconRect.x + c.iconRect.w);
            atlas.height = std::max(atlas.height, c.iconRect.y + c.iconRect.h);
        }
        atlas.pixels.assign(static_cast<size_t>(atlas.width) * atlas.height * 4, 0);
        for (size_t i = 0; i < atlas.pixels.size(); i += 4) {
            atlas.pixels[i] = 200;
            atlas.pixels[i + 3] = (i / 4) % 2 ? 255 : 0;
        }
        const std::array<size_t, 3> expectedIcons{60, 17, 12};
        for (int mode = 0; mode < lmap::Config::kPinModes; ++mode) {
            const auto icons = lmap::cutPinIcons(mg, mode, atlas);
            CHECK(icons.size() == expectedIcons[mode] && icons.size() <= lmap::kPinIconSlots);
            std::set<int> served;
            std::set<std::array<int, 4>> cells;
            for (const auto& icon : icons) {
                CHECK(cells.insert(icon.cell).second);
                CHECK(icon.rgba.size() == static_cast<size_t>(icon.width) * icon.height * 4);
                for (int id : icon.catIds) CHECK(served.insert(id).second);
            }
            for (const auto& c : mg.categories) {
                if (c.pinMode == mode && c.iconRect.valid()) CHECK(served.count(c.id) == 1);
            }
        }
        // 2x2 texels: one opaque, three clear -> its colour at a quarter of the alpha
        lmap::RgbaImage quad{2, 2, std::vector<uint8_t>(16, 0)};
        quad.pixels[0] = 255; quad.pixels[1] = 10; quad.pixels[3] = 255;
        const auto half = lmap::halveRgbaRect(quad, lmap::IconRect{0, 0, 2, 2});
        CHECK(half.width == 1 && half.height == 1 && half.pixels[0] == 255 && half.pixels[1] == 10 && half.pixels[3] == 64);
        CHECK(lmap::halveRgbaRect(quad, lmap::IconRect{1, 0, 2, 2}).pixels.empty());

        // The pin_mode setting is kept by its name
        const auto tmpIni = std::filesystem::temp_directory_path() / "blipmap_pinmode_test.ini";
        lmap::Config modeCfg;
        CHECK(modeCfg.pinMode == 1);
        modeCfg.pinMode = 2;
        CHECK(modeCfg.save(tmpIni));
        lmap::Config modeRead;
        CHECK(modeRead.load(tmpIni) && modeRead.pinMode == 2 && modeRead.pinInfo == lmap::PinInfo::Simple);
        CHECK(modeRead.popup.x == 0.0f && modeRead.popup.y == 1.0f);
        modeCfg.popup.move(140, 175, 800, 600, 300, 250, 20);
        modeCfg.pinInfo = lmap::PinInfo::Full;
        CHECK(modeCfg.save(tmpIni) && modeRead.load(tmpIni));
        CHECK(modeRead.pinInfo == lmap::PinInfo::Full);
        CHECK(std::abs(modeRead.popup.x - 120.0f / 460.0f) < 0.00001f && modeRead.popup.y == 0.5f);
        const auto resized = modeRead.popup.rect(1100, 800, 600, 350, 20);
        CHECK(std::abs(resized.left - 140.0f) < 0.001f && resized.top == 225.0f);
        modeCfg.popup.move(900, -10, 800, 600, 300, 250, 20);
        const auto clamped = modeCfg.popup.rect(800, 600, 300, 250, 20);
        CHECK(clamped.left == 480 && clamped.top == 20 && clamped.right == 780 && clamped.bottom == 270);
        modeCfg.popup = {};
        const auto reset = modeCfg.popup.rect(800, 600, 300, 250, 20);
        CHECK(reset.left == 20 && reset.top == 330 && reset.right == 320 && reset.bottom == 580);
        const auto oversized = modeCfg.popup.rect(800, 600, 900, 700, 20);
        CHECK(oversized.left == 0 && oversized.top == 0 && oversized.right == 800 && oversized.bottom == 600);
        modeCfg.pinInfo = lmap::PinInfo::Simple;
        CHECK(modeCfg.save(tmpIni) && modeRead.load(tmpIni));
        CHECK(modeRead.pinInfo == lmap::PinInfo::Simple);
        std::filesystem::remove(tmpIni);
        std::filesystem::remove(tmpIni.wstring() + L".bak");

        CHECK(mg.regions.size() == 112);
        const auto& region = mg.regions.back();
        CHECK(mg.nearestRegion(region.tx, region.ty) == &region);

    }
    std::printf("[PASS] Game pins: three pin modes, groups switched within the shown one, icons cut per mode, popup bounds and region, pin info saved\n");
    {
        // Filters kept between sessions (filters.txt next to progress.json), by group and category name
        CHECK(st.data.filtersPath == assetsDir / "filters.txt");
        auto& mg = st.data.mapgenie;
        mg.applyPresetCoreCollectibles();
        int onIdx = -1, offIdx = -1;
        for (int i = 0; i < static_cast<int>(mg.categories.size()); ++i) {
            if (mg.categories[i].enabled && onIdx < 0) onIdx = i;
            if (!mg.categories[i].enabled && offIdx < 0) offIdx = i;
        }
        CHECK(onIdx >= 0 && offIdx >= 0);
        {
            const auto* ds = &mg;
            // The file names a category by its group and its name: each pair must be unique
            std::set<std::string> keys;
            for (const auto& c : ds->categories) {
                CHECK(c.groupIndex >= 0 && c.groupIndex < static_cast<int>(ds->groups.size()));
                const std::string key = ds->groups[c.groupIndex].name + '\t' + c.name;
                CHECK(key.find('\n') == std::string::npos && std::count(key.begin(), key.end(), '\t') == 1);
                CHECK(keys.insert(key).second);
            }
        }
        mg.categories[onIdx].enabled = false;
        mg.categories[offIdx].enabled = true;
        std::vector<bool> expectedMg;
        for (const auto& c : mg.categories) expectedMg.push_back(c.enabled);

        const auto tmpFilters = std::filesystem::temp_directory_path() / "blipmap_filters_test.txt";
        std::filesystem::remove(tmpFilters);
        CHECK(!st.data.loadFilters(tmpFilters));  // no file: nothing changes
        CHECK(st.data.saveFilters(tmpFilters));
        mg.applyPresetCoreCollectibles();
        CHECK(mg.categories[onIdx].enabled && !mg.categories[offIdx].enabled);
        CHECK(st.data.loadFilters(tmpFilters));
        for (size_t i = 0; i < mg.categories.size(); ++i) CHECK(mg.categories[i].enabled == expectedMg[i]);
        {
            // Everything hidden is remembered too (not mistaken for "no filters saved")
            mg.setAllCategories(false);
            CHECK(st.data.saveFilters(tmpFilters));
            mg.applyPresetCoreCollectibles();
            CHECK(st.data.loadFilters(tmpFilters));
            for (const auto& c : mg.categories) CHECK(!c.enabled);
        }
        {
            // A category missing from the file (added by a data update) keeps the default;
            // unknown names, other sources and broken lines are ignored
            const auto& group = mg.groups[mg.categories[onIdx].groupIndex];
            std::ofstream f(tmpFilters, std::ios::binary);
            f << "# comment\n"
              << "mapgenie\t0\t" << group.name << "\t" << mg.categories[onIdx].name << "\n"
              << "mapgenie\t1\tNo such group\tNo such category\n"
              << "gamersky\t0\tLegacy group\tLegacy category\n"
              << "elsewhere\t1\t" << group.name << "\t" << mg.categories[onIdx].name << "\n"
              << "mapgenie\t1\n"
              << "broken line\n";
        }
        mg.applyPresetCoreCollectibles();
        std::vector<bool> preset;
        for (const auto& c : mg.categories) preset.push_back(c.enabled);
        CHECK(st.data.loadFilters(tmpFilters));
        for (size_t i = 0; i < mg.categories.size(); ++i) {
            CHECK(mg.categories[i].enabled == (static_cast<int>(i) == onIdx ? false : static_cast<bool>(preset[i])));
        }
        CHECK(st.data.saveFilters(tmpFilters));
        std::string savedRows;
        CHECK(lmap::readWholeFile(tmpFilters, savedRows) == lmap::FileRead::Read);
        CHECK(savedRows.find("gamersky\t0\tLegacy group\tLegacy category") != std::string::npos);
        CHECK(savedRows.find("mapgenie\t1\tNo such group\tNo such category") != std::string::npos);
        std::filesystem::remove(tmpFilters);
        // The rest of the checks run on the default filters, whatever the installed filters.txt holds
        mg.applyPresetCoreCollectibles();
        std::printf("[PASS] Filters kept between sessions: saved, restored, defaults for new categories\n");
    }
    {
        // Marker texts per language (data/markers.<code>.json), switched while running
        const auto dataDir = assetsDir / "data";
        {
            std::ifstream raw(dataDir / "mapgenie.json", std::ios::binary);
            std::ostringstream all;
            all << raw.rdbuf();
            const std::string text = all.str();
            CHECK(text.find("\"titleFr\"") == std::string::npos && text.find("\"descFr\"") == std::string::npos &&
                  text.find("\"nameFr\"") == std::string::npos);
        }
        const lmap::Marker* otis = nullptr;
        for (const auto& marker : st.data.mapgenie.markers) {
            if (marker.id == 1098212) otis = &marker;
        }
        CHECK(otis != nullptr && otis->progressKey == "mg:1098212");
        CHECK(st.data.applyMarkerLanguage(dataDir, "fr"));
        CHECK(otis->displayTitle() == L"Otis Adams – Bleu sarcelle");
        CHECK(otis->displayDescription().find(L"chaise noire") != std::wstring::npos);
        // Check the French 1.4 texts with the reviewed safe-code headers, plus the newer yellow boxes.
        {
            std::ifstream snapFile(assetsDir.parent_path() / "native-overlay" / "tests" / "data" / "marker_texts_1.4.json",
                               std::ios::binary);
            if (!snapFile.is_open()) {
                std::printf("[SKIP] French marker texts: snapshot not found beside the assets folder\n");
            } else {
                std::ostringstream all;
                all << snapFile.rdbuf();
                lmap::Json snapshot;
                CHECK(lmap::Json::parse(all.str(), snapshot));
                const auto& snapMarkers = snapshot.get("markers")->obj;
                size_t titles = 0, descs = 0;
                for (const auto& marker : st.data.mapgenie.markers) {
                    auto it = snapMarkers.find(std::to_string(marker.id));
                    if (it == snapMarkers.end() && marker.catId == 10296) {
                        CHECK(marker.wtitleLocal.starts_with(L"Coffre jaune"));
                        continue;
                    }
                    const std::wstring title = it == snapMarkers.end() ? L"" : lmap::MapDataStore::utf8ToWide(it->second.getString("title"));
                    const std::wstring desc = it == snapMarkers.end() ? L"" : lmap::MapDataStore::utf8ToWide(it->second.getString("desc"));
                    CHECK(marker.wtitleLocal == title && marker.wdescLocal == desc);
                    titles += title.empty() ? 0 : 1;
                    descs += desc.empty() ? 0 : 1;
                }
                CHECK(titles == 1597 && descs == 3155);
                size_t names = 0;
                for (const auto& g : st.data.mapgenie.groups) {
                    const auto* fr = snapshot.get("groups")->get(g.name);
                    CHECK(g.wnameLocal == (fr ? lmap::MapDataStore::utf8ToWide(fr->str) : L""));
                    names += fr ? 1 : 0;
                }
                for (const auto& c : st.data.mapgenie.categories) {
                    const auto* fr = snapshot.get("categories")->get(c.name);
                    if (c.id == 10296 && !fr) CHECK(c.wnameLocal == L"Coffre jaune");
                    else CHECK(c.wnameLocal == (fr ? lmap::MapDataStore::utf8ToWide(fr->str) : L""));
                }
                CHECK(names > 0);
            }
        }
        // English: no file, the data's own text; switching back gives the same French again
        CHECK(!st.data.applyMarkerLanguage(dataDir, "en"));
        CHECK(otis->displayTitle() == L"Otis Adams - Teal");
        CHECK(otis->displayDescription().find(L"black chair") != std::wstring::npos);
        for (const auto& marker : st.data.mapgenie.markers) CHECK(marker.wtitleLocal.empty() && marker.wdescLocal.empty());
        CHECK(st.data.applyMarkerLanguage(dataDir, "fr"));
        CHECK(otis->displayTitle() == L"Otis Adams – Bleu sarcelle");
        CHECK(!st.data.applyMarkerLanguage(dataDir, "es"));
        CHECK(otis->displayTitle() == L"Otis Adams - Teal");
        // Russian: every group named, the titles and descriptions stay English
        CHECK(st.data.applyMarkerLanguage(dataDir, "ru"));
        CHECK(otis->displayTitle() == L"Otis Adams - Teal");
        for (const auto& g : st.data.mapgenie.groups) CHECK(!g.wnameLocal.empty());
        // Every id of every markers.<code>.json exists in mapgenie.json
        {
            std::unordered_set<std::string> ids;
            for (const auto& marker : st.data.mapgenie.markers) ids.insert(std::to_string(marker.id));
            size_t files = 0;
            for (const auto& entry : std::filesystem::directory_iterator(dataDir)) {
                const std::wstring name = entry.path().filename().wstring();
                if (name.rfind(L"markers.", 0) != 0 || entry.path().extension() != L".json") continue;
                std::ifstream raw(entry.path(), std::ios::binary);
                std::ostringstream all;
                all << raw.rdbuf();
                lmap::Json texts;
                CHECK(lmap::Json::parse(all.str(), texts) && texts.isObject());
                if (const auto* markers = texts.get("markers")) {
                    for (const auto& [markerId, value] : markers->obj) CHECK(ids.count(markerId) == 1);
                }
                ++files;
            }
            CHECK(files >= 1);
        }
        CHECK(st.data.applyMarkerLanguage(dataDir, "fr"));
        std::printf("[PASS] French MapGenie details, original text, and progress key\n");
        std::printf("[PASS] Marker texts per language: 1.4 French unchanged, live switch, English fallback\n");
    }
    {
        auto& data = st.data;
        const auto findMarker = [&](int64_t id) {
            const auto& markers = data.mapgenie.markers;
            const auto it = std::find_if(markers.begin(), markers.end(),
                                         [id](const auto& marker) { return marker.id == id; });
            return lmap::MarkerRef{static_cast<int>(it - markers.begin())};
        };
        const auto house = findMarker(1097659);
        const auto port = findMarker(1097629);
        const auto* category = data.getCategory(house);
        CHECK(category != nullptr && category == data.getCategory(port));
        CHECK(category->totalCount == 10);

        const auto savedProgress = data.progress;
        const auto savedPath = data.progressPath;
        data.progressPath = std::filesystem::temp_directory_path() /
            ("blipmap_meditation_" + std::to_string(GetCurrentProcessId()) + ".json");
        data.progress = {};
        data.mapgenie.recountCollected(data.progress);
        CHECK(data.markCollectedKeys({"mg:1097629"}, false) == 1);
        CHECK(data.isCollected(house) && data.isCollected(port) && category->collectedCount == 1);
        CHECK(data.markCollectedKeys({"mg:1097659"}, false) == 0);
        CHECK(!data.toggleCollected(house));
        CHECK(!data.isCollected(house) && !data.isCollected(port) && category->collectedCount == 0);
        for (const auto& oldTicks : {std::vector<std::string>{"mg:1097659"},
                                     std::vector<std::string>{"mg:1097629"},
                                     std::vector<std::string>{"mg:1097659", "mg:1097629"}}) {
            data.progress = {};
            for (const auto& key : oldTicks) data.progress.setTick(key, true);
            data.mapgenie.recountCollected(data.progress);
            CHECK(data.isCollected(house) && data.isCollected(port) && category->collectedCount == 1);
        }
        std::filesystem::remove(data.progressPath);
        data.progress = savedProgress;
        data.progressPath = savedPath;
        data.mapgenie.recountCollected(data.progress);
        std::printf("[PASS] Alternative meditation tutorial pins share one checklist entry\n");
    }
    {
        // Game progress sync: hash table, add-only marking (in memory, restored afterwards)
        lmap::GameItemMap items;
        CHECK(items.load(assetsDir / "data" / "game_items.txt"));
        CHECK(items.items().size() >= 600);
        CHECK(items.find(0x12345678u) == nullptr);
        const lmap::GameItem* fresh = nullptr;
        size_t resolved = 0;
        for (const auto& item : items.items()) {
            CHECK(items.find(item.hash) == &item);
            CHECK(item.kind == 'c' || item.kind == 'g' || item.kind == 'k' || item.kind == 's' ||
                  item.kind == 'n' || item.kind == 't' || item.kind == 'r' || item.kind == 'd' ||
                  item.kind == 'h' || item.kind == 'v' || lmap::isCounterKind(item.kind) || item.kind == 'a' || lmap::isPoolKind(item.kind));
            if (lmap::isSetKind(item.kind)) {
                CHECK(items.sets().count(item.progressKey) == 1);
                ++resolved;
                continue;
            }
            if (lmap::isPoolKind(item.kind) || item.kind == 'n' || lmap::isCounterKind(item.kind)) {
                CHECK(items.pool(item.progressKey) != nullptr && !items.pool(item.progressKey)->empty());
                ++resolved;
                continue;
            }
            if (item.progressKey.starts_with("reading:")) {
                CHECK(item.kind == 'c');
                ++resolved;
                continue;
            }
            bool known = false;
            for (const auto& m : st.data.mapgenie.markers) {
                if (m.progressKey == item.progressKey) { known = true; break; }
            }
            if (known) ++resolved;
            if (known && !fresh && !st.data.progress.isCollected(item.progressKey)) fresh = &item;
        }
        CHECK(resolved == items.items().size());
        CHECK(fresh != nullptr);
        const auto collected = [&] {
            int count = 0;
            for (const auto& category : st.data.mapgenie.categories) count += category.collectedCount;
            return count;
        };
        const int collBefore = collected();
        const std::vector<std::string> keys = {fresh->progressKey, "mg:0-unknown", fresh->progressKey};
        CHECK(st.data.markCollectedKeys(keys, false) == 1);
        CHECK(st.data.progress.isCollected(fresh->progressKey));
        CHECK(st.data.markCollectedKeys(keys, false) == 0);
        CHECK(collected() == collBefore + 1);
        st.data.progress.collected.erase(fresh->progressKey);
        st.data.mapgenie.recountCollected(st.data.progress);
        CHECK(collected() == collBefore);
        // Sets: nothing until every member is found, then all the set's markers at once, only once
        CHECK(items.sets().count("kenton_wrecks") == 1);
        const auto& kenton = items.sets().at("kenton_wrecks");
        CHECK(kenton.memberCount == 30 && kenton.progressKeys.size() == 35);
        for (const auto& key : kenton.progressKeys) {
            bool known = false;
            for (const auto& m : st.data.mapgenie.markers) {
                if (m.progressKey == key) { known = true; break; }
            }
            CHECK(known);
        }
        std::vector<uint32_t> members;
        for (const auto& item : items.items()) {
            if (item.kind == 's' && item.progressKey == "kenton_wrecks") members.push_back(item.hash);
        }
        CHECK(members.size() == 30);
        lmap::GameSyncResolver resolver;
        std::vector<std::string> resolvedKeys;
        std::vector<uint32_t> partial(members.begin(), members.end() - 1);
        partial.push_back(fresh->hash);
        partial.push_back(members.front());  // duplicate member must not count twice
        resolver.resolve(items, partial, resolvedKeys);
        CHECK(resolvedKeys.size() == 1 && resolvedKeys[0] == fresh->progressKey);
        resolvedKeys.clear();
        resolver.resolve(items, {members.back()}, resolvedKeys);
        CHECK(resolvedKeys.size() == 35);
        resolvedKeys.clear();
        resolver.resolve(items, members, resolvedKeys);
        CHECK(resolvedKeys.empty());

        {
            const std::pair<uint32_t, const char*> magazines[] = {
                {0x5E1FABD5u, "mg:1099442"}, {0x4E590C48u, "mg:1099443"},
                {0xF288D4ADu, "mg:1099444"}, {0xDDC7AB2Bu, "mg:1099445"},
                {0xE219F40Fu, "mg:1099440"}, {0xADBF8B5Bu, "mg:1099441"},
                {0x75E0E07Eu, "mg:1099446"}, {0x143BA13Fu, "mg:1099469"},
            };
            for (const auto& [hash, key] : magazines) {
                const auto* item = items.find(hash);
                CHECK(item && item->kind == 'c' && item->progressKey == key);
                lmap::LearnedItems learned;
                CHECK(learned.add(hash, "mg:1"));
                lmap::GameSyncResolver magazineResolver;
                std::vector<std::string> exact;
                magazineResolver.resolve(items, {hash}, exact, &learned);
                CHECK(exact.size() == 1 && exact.front() == key);
            }


            using namespace lmap;
            namespace fs = std::filesystem;
            const auto folder = fs::temp_directory_path() /
                                ("blipmap_resync_" + std::to_string(GetCurrentProcessId()));
            fs::create_directories(folder);
            auto data = std::make_unique<MapDataStore>();
            data->progressPath = folder / "progress.json";
            // Legacy game-derived ticks load alongside all other collected keys.
            CHECK(writeWholeFile(data->progressPath, R"({"collected":["mg:1099442"],"game_derived":["mg:1099442"]})"));
            CHECK(data->progress.load(data->progressPath, 0) == ProgressLoad::Read);
            CHECK(data->mapgenie.loadFromJson(assetsDir / "data" / "mapgenie.json", data->progress));
            const auto& markers = data->mapgenie.markers;
            const auto manual = std::find_if(markers.begin(), markers.end(), [](const auto& marker) {
                return marker.progressKey == "mg:1099443";
            });
            CHECK(manual != markers.end());
            const MarkerRef manualRef{static_cast<int>(manual - markers.begin())};
            CHECK(data->toggleCollected(manualRef));
            CHECK(data->markCollectedKeys({"mg:1099444"}, false) == 1);

            auto bridge = std::make_unique<SharedBridge>();
            GameSyncResolver sync;
            const auto applyUpdates = [&] {
                std::vector<uint32_t> hashes;
                std::vector<SharedBridge::FoundAt> positions;
                std::optional<GameSnapshot> snapshot;
                std::optional<std::vector<ProbeBlip>> blips;
                bridge->takeSyncUpdates(hashes, positions, snapshot, blips);
                if (snapshot) {
                    sync = {};
                    hashes = std::move(snapshot->foundHashes);
                }
                std::vector<std::string> keys;
                sync.resolve(items, hashes, keys);
                return data->markCollectedKeys(keys);
            };

            bridge->finishLoad(1, GameSnapshot{{0xDDC7AB2Bu}});  // startup: one confirmed find
            CHECK(applyUpdates() == 1);
            const auto original = data->progress.collected;
            CHECK(original.size() == 4);
            CHECK(applyUpdates() == 0 && data->progress.collected == original);  // map close: no confirmed finds
            CHECK(bridge->resync.status(0) == ResyncStatus::Idle);
            bridge->resync.request();
            CHECK(bridge->resync.start(false) == ResyncKind::Manual);
            bridge->finishLoad(2, GameSnapshot{});  // manual sweep
            CHECK(applyUpdates() == 0 && data->progress.collected == original);
            bridge->resync.finish(1);
            bridge->finishLoad(3, GameSnapshot{});  // reload / generation change
            CHECK(applyUpdates() == 0 && data->progress.collected == original);
            CHECK(data->progress.load(data->progressPath, 0) == ProgressLoad::Read);
            CHECK(data->progress.collected == original);

            BackgroundWriter writer(std::chrono::hours(1));
            data->writer = &writer;
            CHECK(data->markCollectedKeys({"mg:1099446"}) == 1);  // queued write
            auto beforeReset = data->progress.collected;
            const HANDLE held = CreateFileW(data->progressPath.c_str(), GENERIC_READ, 0, nullptr,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            CHECK(held != INVALID_HANDLE_VALUE);
            CHECK(!data->resetProgress() && data->progress.collected == beforeReset);
            CHECK(bridge->resync.status(2) == ResyncStatus::Done);
            CloseHandle(held);

            bridge->pushFound(0xE219F40Fu);  // queued before reset
            CHECK(data->resetProgress());
            bridge->requestProgressReset();
            CHECK(data->progress.collected.empty() && !data->getMarker(manualRef)->collectedCached);
            CHECK(bridge->resync.start(true) == ResyncKind::None && bridge->resync.status(3) == ResyncStatus::Pending);
            bridge->finishLoad(4, GameSnapshot{{0xE219F40Fu}});  // an older scan publishing after reset
            CHECK(applyUpdates() == 0 && data->progress.collected.empty());

            ProgressStore disk;
            CHECK(disk.load(data->progressPath, 0) == ProgressLoad::Read && disk.collected.empty());
            size_t resetBackups = 0;
            for (const auto& entry : fs::directory_iterator(folder)) {
                if (!entry.path().filename().wstring().starts_with(L"progress.json.reset-")) continue;
                CHECK(disk.load(entry.path(), 0) == ProgressLoad::Read && disk.collected == beforeReset);
                ++resetBackups;
            }
            CHECK(resetBackups == 1 && fs::exists(folder / "progress.json.bak"));
            writer.flush();
            data->writer = nullptr;
            CHECK(disk.load(data->progressPath, 0) == ProgressLoad::Read && disk.collected.empty());

            CHECK(bridge->resync.start(false) == ResyncKind::ProgressReset);
            bridge->finishLoad(5, GameSnapshot{{0xDDC7AB2Bu}, true});
            CHECK(applyUpdates() == 1);
            CHECK(data->progress.collected == std::unordered_set<std::string>{"mg:1099445"});
            fs::remove_all(folder);
            std::printf("[PASS] Add-only load and resync, reset backup, queued resync, and pending writes\n");
        }

        // Position pools: the nearest uncollected marker of the pool, never one already collected
        {
            const auto* ahol = items.pool("ahol");
            CHECK(ahol != nullptr && ahol->size() == 112);
            CHECK(items.pool("watch") != nullptr && items.pool("watch")->size() == 34);
            const lmap::Marker* target = nullptr;
            for (const auto& m : st.data.mapgenie.markers) {
                if (m.progressKey == ahol->front()) { target = &m; break; }
            }
            CHECK(target != nullptr);
            const bool wasCollected = st.data.progress.isCollected(target->progressKey);
            st.data.progress.collected.erase(target->progressKey);
            st.data.mapgenie.recountCollected(st.data.progress);  // resync the per-marker collected cache
            double dist = -1.0;
            CHECK(st.data.nearestUncollectedKey(*ahol, target->wx + 3.0, target->wy - 4.0, 60.0, &dist) == target->progressKey);
            CHECK(std::fabs(dist - 5.0) < 0.01);
            CHECK(st.data.nearestUncollectedKey(*ahol, target->wx + 3.0, target->wy - 4.0, 4.0).empty());
            // Along a path (a base jump is reported at the landing, its marker is the take-off): the
            // uncollected marker nearest to any point of the path
            {
                const std::vector<std::pair<double, double>> path = {
                    {target->wx + 900.0, target->wy}, {target->wx + 6.0, target->wy + 8.0}, {target->wx + 500.0, target->wy}};
                double along = -1.0;
                CHECK(st.data.nearestUncollectedKeyAlong(*ahol, path, 60.0, &along) == target->progressKey);
                CHECK(std::fabs(along - 10.0) < 0.01);
                CHECK(st.data.nearestUncollectedKeyAlong(*ahol, {{target->wx + 900.0, target->wy}}, 60.0).empty());
                CHECK(st.data.nearestUncollectedKeyAlong(*ahol, {}, 60.0).empty());
            }
            {
                // Game pin targets: nearest first, only enabled categories, never collected ones
                auto& ds = st.data.mapgenie;
                const bool wasEnabled = ds.categories[target->catIndex].enabled;
                ds.categories[target->catIndex].enabled = true;
                std::vector<lmap::MapDataStore::NearbyMarker> nearby;
                st.data.nearestUncollected(target->wx, target->wy, 300.0, 5, nearby);
                CHECK(!nearby.empty() && nearby.size() <= 5 && nearby.front().progressKey == target->progressKey);
                for (size_t i = 1; i < nearby.size(); ++i) CHECK(nearby[i - 1].dist <= nearby[i].dist && nearby[i].dist <= 300.0);
                ds.categories[target->catIndex].enabled = false;
                st.data.nearestUncollected(target->wx, target->wy, 300.0, 5, nearby);
                for (const auto& n : nearby) CHECK(n.progressKey != target->progressKey);
                ds.categories[target->catIndex].enabled = true;
                st.data.progress.collected.insert(target->progressKey);
                st.data.mapgenie.recountCollected(st.data.progress);
                st.data.nearestUncollected(target->wx, target->wy, 300.0, 5, nearby);
                for (const auto& n : nearby) CHECK(n.progressKey != target->progressKey);
                st.data.nearestUncollected(target->wx, target->wy, 300.0, 5, nearby, true);
                CHECK(!nearby.empty() && nearby.front().progressKey == target->progressKey);
                st.data.progress.collected.erase(target->progressKey);
                st.data.mapgenie.recountCollected(st.data.progress);
                ds.categories[target->catIndex].enabled = wasEnabled;
            }
            st.data.progress.collected.insert(target->progressKey);
            st.data.mapgenie.recountCollected(st.data.progress);
            CHECK(st.data.nearestUncollectedKey(*ahol, target->wx, target->wy, 1.0).empty());
            if (!wasCollected) st.data.progress.collected.erase(target->progressKey);
            st.data.mapgenie.recountCollected(st.data.progress);
            // Collected cache: every marker's cached flag mirrors the progress store,
            // and the world grid returns exactly the brute-force rect contents.
            for (const auto& m : st.data.mapgenie.markers) {
                CHECK(m.collectedCached == st.data.progress.isCollected(m.progressKey));
            }
            {
                std::vector<int> viaGrid;
                const double rects[4][4] = {
                    {target->wx - 300.0, target->wy - 300.0, target->wx + 300.0, target->wy + 300.0},
                    {target->wx - 5000.0, target->wy - 5000.0, target->wx + 5000.0, target->wy + 5000.0},
                    {target->wx + 100000.0, target->wy, target->wx + 101000.0, target->wy + 1000.0},
                    {-1e9, -1e9, 1e9, 1e9}};
                for (const auto& r : rects) {
                    st.data.mapgenie.queryWorldRect(r[0], r[1], r[2], r[3], viaGrid);
                    std::set<int> gridSet(viaGrid.begin(), viaGrid.end());
                    CHECK(gridSet.size() == viaGrid.size());  // no duplicates
                    size_t brute = 0;
                    for (int i = 0; i < static_cast<int>(st.data.mapgenie.markers.size()); ++i) {
                        const auto& m = st.data.mapgenie.markers[i];
                        const bool inside = m.wx >= r[0] && m.wx <= r[2] && m.wy >= r[1] && m.wy <= r[3];
                        CHECK(gridSet.count(i) == (inside ? 1u : 0u));
                        if (inside) ++brute;
                    }
                    CHECK(viaGrid.size() == brute);
                }
            }
            // A 'p' hash alone never yields a key through the plain resolver
            uint32_t poolHash = 0;
            for (const auto& item : items.items()) {
                if (item.kind == 'p') { poolHash = item.hash; break; }
            }
            std::vector<std::string> none;
            lmap::GameSyncResolver plain;
            plain.resolve(items, {poolHash}, none);
            CHECK(poolHash != 0 && none.empty());
            // Reading counter proximity uses the locations of all copies.
            const lmap::GameItem* reading = items.find(0xF00DFD81u);
            CHECK(reading != nullptr && reading->kind == 'n' && reading->progressKey == "reading");
            CHECK(items.pool("reading") != nullptr && items.pool("reading")->size() == 60);
            // Fallback icon rules: a category rule wins over its group's rule
            lmap::PinFallbackRules iconRules;
            CHECK(iconRules.load(assetsDir / "data" / "minimap_icons.txt"));
            const lmap::PinFallbackRule* weaponRule = iconRules.match("Unique Weapon Variant", "Exploration");
            CHECK(weaponRule != nullptr && weaponRule->sprite == "blip_weapon_pistol" &&
                  weaponRule->spriteHash == lmap::joaat("blip_weapon_pistol"));
            const lmap::PinFallbackRule* bookRule = iconRules.match("Magazine, Book, or Comic", "Exploration");
            CHECK(bookRule != nullptr && bookRule->sprite.empty() && bookRule->spriteHash == 0 &&
                  bookRule->styleHash == lmap::joaat("blip_style_investigation"));
            CHECK(iconRules.match("ATM", "Points of Interest") == nullptr);
            // Style family (watches, clothes, magazine looks): the sunglasses emoji (catalog round 6)
            const lmap::PinFallbackRule* watchRule = iconRules.match("Watch", "Style");
            CHECK(watchRule != nullptr && watchRule->sprite == "blip_emoji_sunglasses" &&
                  watchRule->styleHash == lmap::joaat("blip_style_pickup_object"));
            // 1.14: icons of their own for places that shared their group's, or had none
            {
                const std::tuple<const char*, const char*, const char*> own[] = {
                    {"Safe", "Robberies", "blip_lock"},
                    {"Contact", "Robberies", "blip_npc"},
                    {"Kitty Litter Lab", "Robberies", "blip_emoji_poop"},
                    {"Top Fun Drones", "Racing", "blip_plane"},
                    {"Base Jump", "Stunts", "blip_plane"},
                    {"Knife Flight", "Stunts", "blip_plane"},
                    {"Shooting Range", "Activities", "blip_emoji_gun"},
                    {"Ammu-Nation", "Points of Interest", "blip_emoji_gun"},
                    {"Club", "Points of Interest", "blip_emoji_party"},
                    // their groups keep theirs
                    {"ATM (Towable)", "Robberies", "blip_cash"},
                    {"Stunt Jump", "Stunts", "blip_car"},
                    {"Racing Challenge", "Racing", "blip_car"},
                    {"Arcade Machine", "Activities", ""}};
                for (const auto& [category, group, sprite] : own) {
                    const lmap::PinFallbackRule* rule = iconRules.match(category, group);
                    CHECK(rule != nullptr && rule->sprite == sprite);
                }
                // A name the game does not have gives an invisible blip: only those seen in game
                const std::set<std::string> seen = {"", "blip_weapon_pistol", "blip_cash", "blip_car", "blip_boat", "blip_plane",
                    "blip_lock", "blip_npc", "blip_emoji_skull", "blip_emoji_camera", "blip_emoji_money", "blip_emoji_fire",
                    "blip_emoji_heart", "blip_emoji_star", "blip_emoji_eyes", "blip_emoji_diamond", "blip_emoji_gun",
                    "blip_emoji_party", "blip_emoji_poop", "blip_emoji_sunglasses"};
                for (const auto& rule : iconRules.rules()) CHECK(seen.count(rule.sprite) == 1);
                std::printf("[PASS] Fallback game pin icons: category and group rules, known game sprites\n");
            }
            for (const auto& rule : iconRules.rules()) {
                bool named = false;
                for (const auto& c : st.data.mapgenie.categories) named = named || c.name == rule.name;
                for (const auto& g : st.data.mapgenie.groups) named = named || g.name == rule.name;
                CHECK(named);
            }
            lmap::PinFallbackRules defaults;
            defaults.loadDefaults();
            CHECK(defaults.match("Unique Weapon Variant", "") != nullptr && defaults.match("Safe", "Robberies") == nullptr);
            size_t counters = 0;
            for (const auto& item : items.items()) counters += item.kind == 'n' ? 1 : 0;
            CHECK(counters == 6);

            // Statistic ids as the game reads them: 32-bit {base, qualifier, owner}
            {
                uint64_t statIdBuf[4];
                lmap::makeStatId(0x7B9F9321u, 0, 0x2E7A0F25u, statIdBuf);  // gang location: the location is the owner
                CHECK(statIdBuf[0] == 0x7B9F9321ull && statIdBuf[1] == 0x2E7A0F25ull && statIdBuf[2] == 0 && statIdBuf[3] == 0);
                lmap::makeStatId(0x11111111u, 0x0C900C07u, lmap::joaat("story000"), statIdBuf);
                CHECK(statIdBuf[0] == 0x0C900C0711111111ull && statIdBuf[1] == lmap::joaat("story000"));
            }
            // Stunts (kind t: exact marker; kind j: by position) and meditation spots (kind m: by position)
            {
                size_t stunts = 0, baseJumps = 0, meditations = 0;
                for (const auto& item : items.items()) {
                    stunts += item.kind == 't' ? 1 : 0;
                    baseJumps += item.kind == 'j' ? 1 : 0;
                    meditations += item.kind == 'm' ? 1 : 0;
                }
                CHECK(stunts == 372 && baseJumps == 25 && meditations == 18);
                CHECK(items.pool("base_jump") != nullptr && items.pool("base_jump")->size() == 25);
                CHECK(items.pool("meditation") != nullptr && items.pool("meditation")->size() == 11);
                CHECK(items.poolItemCount("base_jump") == 25 && items.poolItemCount("meditation") == 18);
                // The stunt jump the game reported done in the probe is the marker ticked by hand
                const lmap::GameItem* jump = items.find(0x0C900C07u);
                CHECK(jump != nullptr && jump->kind == 't');
                std::vector<std::string> stuntKeys;
                lmap::GameSyncResolver stuntResolver;
                stuntResolver.resolve(items, {0x0C900C07u}, stuntKeys);
                CHECK(stuntKeys.size() == 1 && stuntKeys[0] == jump->progressKey);
                // Position kinds give a key only once learnt or when their pool is complete
                stuntKeys.clear();
                stuntResolver.resolve(items, {0x8335543Eu}, stuntKeys);
                CHECK(stuntKeys.empty());
                std::vector<uint32_t> allBase;
                for (const auto& item : items.items()) if (item.kind == 'j') allBase.push_back(item.hash);
                stuntResolver.resolve(items, allBase, stuntKeys);
                CHECK(stuntKeys.size() == 25);
            }
            // Robbery locations (stat robbed.<location>, owner story000): kind r with an exact marker,
            // kind q for the three names used twice (position pools of two markers)
            {
                size_t exactRob = 0, pairRob = 0;
                for (const auto& item : items.items()) {
                    exactRob += item.kind == 'r' ? 1 : 0;
                    pairRob += item.kind == 'q' ? 1 : 0;
                }
                CHECK(exactRob == 160 && pairRob == 8);
                CHECK(lmap::isPoolKind('q') && !lmap::isPoolKind('r'));
                for (const auto& item : items.items()) {
                    if (item.kind != 'q') continue;
                    CHECK(items.pool(item.progressKey) != nullptr && items.pool(item.progressKey)->size() == 2);
                    CHECK(items.poolItemCount(item.progressKey) == 2);
                }
                // Donovan Banks & Co., robbed in the probe of 1.8, is its own marker
                const lmap::GameItem* donovan = items.find(0xCBAC4A98u);
                CHECK(donovan != nullptr && donovan->kind == 'r');
                bool titled = false;
                for (const auto& m : st.data.mapgenie.markers) {
                    if (m.progressKey == donovan->progressKey) titled = m.title == "Donovan Banks & Co.";
                }
                CHECK(titled);
                std::vector<std::string> robKeys;
                lmap::GameSyncResolver robResolver;
                robResolver.resolve(items, {0xCBAC4A98u}, robKeys);
                CHECK(robKeys.size() == 1 && robKeys[0] == donovan->progressKey);
            }
            // Activities (1.12): drone routes (kind d), race challenges (kind h), shooting ranges (kind a: one
            // id per course, the range's marker once every course has a medal)
            {
                size_t routes = 0, challenges = 0, courses = 0;
                std::unordered_map<std::string, int> perMarker;
                for (const auto& item : items.items()) {
                    routes += item.kind == 'd' ? 1 : 0;
                    challenges += item.kind == 'h' ? 1 : 0;
                    courses += item.kind == 'a' ? 1 : 0;
                    if (item.kind == 'd' || item.kind == 'h') perMarker[item.progressKey]++;
                }
                CHECK(routes == 42 && challenges == 13 && courses == 42);
                CHECK(perMarker.size() == 55);  // one marker each
                auto titleOf = [&](const std::string& key) {
                    for (const auto& m : st.data.mapgenie.markers) if (m.progressKey == key) return m.title;
                    return std::string();
                };
                // What the game answered in the session of 15 December
                const lmap::GameItem* draper = items.find(lmap::joaat("draperisland.routea"));
                CHECK(draper != nullptr && draper->kind == 'd' && draper->progressKey == "mg:1091790");
                lmap::GameStat stat;
                CHECK(lmap::gameStatOf(*draper, stat));
                CHECK(stat.base == lmap::joaat("completionstate") && stat.qualifier == lmap::joaat("routea") &&
                      stat.owner == lmap::joaat("draperisland") && !stat.isBool);
                CHECK(!stat.done(0) && stat.done(1) && stat.done(3));  // flown, then flown under par
                const lmap::GameItem* dirt = items.find(lmap::joaat("mudclubmxambienttimetrial"));
                CHECK(dirt != nullptr && dirt->kind == 'h' && titleOf(dirt->progressKey) == "Thrillbilly Mud Club - Dirt Track Trial");
                const lmap::GameItem* oval = items.find(0x5F1C728Du);
                CHECK(oval != nullptr && titleOf(oval->progressKey) == "Thrillbilly Mud Club - Oval Trial");
                CHECK(lmap::gameStatOf(*dirt, stat));
                CHECK(stat.base == lmap::joaat("highestmedal") && stat.qualifier == dirt->hash && stat.owner == lmap::joaat("story000"));
                CHECK(!stat.done(0) && !stat.done(1) && stat.done(2) && stat.done(3) && stat.done(4));  // bronze at least
                const lmap::GameItem* zombie = items.find(lmap::joaat("rodgersundeadrange.beginner"));
                CHECK(zombie != nullptr && zombie->kind == 'a' && zombie->progressKey == "rodgersundeadrange");
                CHECK(lmap::gameStatOf(*zombie, stat));
                CHECK(stat.base == lmap::joaat("highestmedal") && stat.qualifier == lmap::joaat("beginner") &&
                      stat.owner == lmap::joaat("rodgersundeadrange") && !stat.done(1) && stat.done(2));
                // The zombie range waits for its four courses; a range has three or four
                const auto& range = items.sets().at("rodgersundeadrange");
                CHECK(range.memberCount == 4 && range.progressKeys.size() == 1 &&
                      titleOf(range.progressKeys[0]) == "Rodgers Ranch Zombie Range");
                CHECK(items.sets().at("griffin3pointrange").memberCount == 3);
                lmap::GameSyncResolver ranges;
                std::vector<std::string> rangeKeys;
                ranges.resolve(items, {zombie->hash, lmap::joaat("rodgersundeadrange.intermediate"),
                                       lmap::joaat("rodgersundeadrange.advanced")}, rangeKeys);
                CHECK(rangeKeys.empty());
                ranges.resolve(items, {lmap::joaat("rodgersundeadrange.master")}, rangeKeys);
                CHECK(rangeKeys.size() == 1 && rangeKeys[0] == range.progressKeys[0]);
                // The statistics of the earlier kinds are unchanged
                CHECK(lmap::gameStatOf(*items.find(0x0C900C07u), stat));
                CHECK(stat.base == lmap::joaat("completionstate") && stat.qualifier == 0x0C900C07u &&
                      stat.owner == lmap::joaat("story000") && !stat.isBool && stat.done(1));
                CHECK(lmap::gameStatOf(*items.find(0xCBAC4A98u), stat) && stat.base == lmap::joaat("robbed") && stat.done(1));
                for (const auto& item : items.items()) {
                    const bool read = lmap::gameStatOf(item, stat);
                    CHECK(read == (std::string("tjmrqdhavxy").find(item.kind) != std::string::npos));
                    if (item.kind == 'm') CHECK(stat.isBool && stat.base == 0xA74BEE3Du && stat.done(1) && !stat.done(0));
                }
                std::printf("[PASS] Activities: 42 drone routes, 13 race challenges, 12 shooting ranges\n");
            }
            // Safes (1.13): ticked with the illegal operation they belong to. Circuits (kind v): the races of a
            // circuit, once the game counts as many different races won as the map has markers
            {
                size_t operations = 0, circuits = 0;
                for (const auto& item : items.items()) {
                    operations += item.kind == 'g' ? 1 : 0;
                    circuits += item.kind == 'v' ? 1 : 0;
                }
                CHECK(operations == 40 && circuits == 6);
                lmap::GameSyncResolver safes;
                std::vector<std::string> ticked;
                const uint32_t rvPark = lmap::joaat("compoundkingfishersbreedingcamp");
                safes.resolve(items, {rvPark}, ticked);
                CHECK(ticked.size() == 3);  // the operation and its two safes
                CHECK(std::find(ticked.begin(), ticked.end(), "mg:1090292") != ticked.end());
                CHECK(std::find(ticked.begin(), ticked.end(), "mg:1090293") != ticked.end());
                // An operation without a safe ticks its own marker only
                ticked.clear();
                safes.resolve(items, {lmap::joaat("compoundkingfishersfishingshacks")}, ticked);
                CHECK(ticked.size() == 1);
                std::vector<uint32_t> every;
                for (const auto& item : items.items()) if (item.kind == 'g') every.push_back(item.hash);
                ticked.clear();
                safes.resolve(items, every, ticked);
                CHECK(std::set<std::string>(ticked.begin(), ticked.end()).size() == 80);  // 40 operations, 40 safes

                const lmap::GameItem* mudClub = items.find(lmap::joaat("thrillbillymudclubgroup"));
                CHECK(mudClub != nullptr && mudClub->kind == 'v');
                lmap::GameStat stat;
                CHECK(lmap::gameStatOf(*mudClub, stat));
                CHECK(stat.base == lmap::joaat("uniqueraceswon") && stat.qualifier == mudClub->hash &&
                      stat.owner == lmap::joaat("story000") && !stat.isBool);
                CHECK(!stat.done(0) && !stat.done(7) && stat.done(8));
                ticked.clear();
                safes.resolve(items, {mudClub->hash}, ticked);
                CHECK(ticked.size() == 8);
                std::printf("[PASS] Safes with their operation, race circuits\n");
            }
            // Towed ATMs (1.13, kind x): the game only counts them (stat robbed.atmrobberylocations), each rise
            // ticks the towable ATM the player was at. Positions and path of the session of 15 December
            {
                const lmap::GameItem* atm = items.find(lmap::joaat("atmrobberylocations"));
                CHECK(atm != nullptr && atm->kind == 'x');
                const auto* pool = items.pool(atm->progressKey);
                CHECK(pool != nullptr && pool->size() == 127);
                lmap::GameStat stat;
                CHECK(lmap::gameStatOf(*atm, stat) && stat.base == lmap::joaat("robbed") && stat.owner == lmap::joaat("story000"));
                // Never from a hash alone: what was towed before the mod has no place
                std::vector<std::string> placed;
                lmap::GameSyncResolver atms;
                atms.resolve(items, {atm->hash}, placed);
                CHECK(placed.empty());

                const std::vector<std::pair<double, double>> first = {
                    {-6306, 4064}, {-6334, 3919}, {-6385, 3928}, {-6389, 3921}, {-6380, 3915}, {-6381, 3917}, {-6360, 3946}};
                const std::vector<std::pair<double, double>> second = {
                    {-6418, 3494}, {-6421, 3495}, {-6337, 2740}, {-6322, 2750}, {-6314, 2731}, {-6324, 2736}};
                double away = 0.0;
                CHECK(st.data.nearestKeyAlong(*pool, first, -6360, 3946, 150.0, 30.0, &away) == "mg:1090121" && away < 10.0);
                CHECK(st.data.nearestKeyAlong(*pool, second, -6324, 2736, 150.0, 30.0) == "mg:1090119");
                // A marker met on the way but left far behind is not the one
                CHECK(st.data.nearestKeyAlong(*pool, first, -6360, 4946, 150.0, 30.0).empty());
                CHECK(st.data.nearestKeyAlong(*pool, {}, -6360, 3946, 150.0, 30.0).empty());
                // Towed again: the same marker comes back, not its neighbour, even once collected
                const bool had = st.data.progress.isCollected("mg:1090121");
                st.data.progress.collected.insert("mg:1090121");
                CHECK(st.data.nearestKeyAlong(*pool, first, -6360, 3946, 150.0, 30.0) == "mg:1090121");
                if (!had) st.data.progress.collected.erase("mg:1090121");

                // One find per rise of one; the first reading and another save's value are only remembered
                lmap::CounterRise rise;
                CHECK(!rise.next(4) && !rise.next(4) && rise.next(5) && !rise.next(5));
                CHECK(!rise.next(0) && rise.next(1) && !rise.next(12) && rise.next(13));
                std::printf("[PASS] Towed ATMs: counter rises, nearest towable ATM of the path\n");
            }
            // Labs (1.13, kind y): the game only counts the optional tasks as a whole, so a rise ticks a lab
            // only when the player is right there. Position of the session of 15 December
            {
                const lmap::GameItem* lab = items.find(lmap::joaat("sidetaskscompleted"));
                CHECK(lab != nullptr && lab->kind == 'y' && lmap::isCounterKind('y') && lmap::isCounterKind('x'));
                const auto* pool = items.pool(lab->progressKey);
                CHECK(pool != nullptr && pool->size() == 20);
                lmap::GameStat stat;
                CHECK(lmap::gameStatOf(*lab, stat) && stat.base == lmap::joaat("sidetaskscompleted") &&
                      stat.qualifier == 0 && stat.owner == lmap::joaat("story000"));
                const lmap::CounterReach reach = lmap::counterReach('y');
                CHECK(reach.seconds == 10 && reach.fromPath < 66.0 &&  // two labs are 66 m apart at least
                       lmap::counterReach('x').seconds == 60);
                CHECK(st.data.nearestKeyAlong(*pool, {{-615, 1061}, {-631, 1066}}, -631, 1066, reach.fromPlayer, reach.fromPath) == "mg:1097658");
                // The lockup is larger than its marker: missed by 70 cm in game with a reach of 25 m
                CHECK(st.data.nearestKeyAlong(*pool, {{-721, 943}}, -721, 943, reach.fromPlayer, reach.fromPath) == "mg:1097654");
                // Another optional task ended a street away ticks nothing
                CHECK(st.data.nearestKeyAlong(*pool, {{-657, 970}}, -657, 970, reach.fromPlayer, reach.fromPath).empty());
                std::vector<std::string> placed;
                lmap::GameSyncResolver labs;
                labs.resolve(items, {lab->hash}, placed);
                CHECK(placed.empty());
                std::printf("[PASS] Labs: optional tasks counter, only right at a lab\n");
            }
            // Research probe of game statistics (stat_probe=1): one line per statistic
            {
                lmap::StatProbeEntry e;
                CHECK(lmap::parseStatProbeLine("stunt.jump.011ee08f int 0x1A2B3C4D 0x011EE08F", e));
                CHECK(e.label == "stunt.jump.011ee08f" && !e.isBool && e.base == 0x1A2B3C4Du && e.qualifier == 0x011EE08Fu);
                CHECK(lmap::parseStatProbeLine("meditation.2eeb9ddd bool 0xA74BEE3D 0x2EEB9DDD\r", e));
                CHECK(e.isBool && e.base == 0xA74BEE3Du && e.qualifier == 0x2EEB9DDDu);
                CHECK(lmap::parseStatProbeLine("count.meditations int 0x12345678 0x00000000", e) && e.qualifier == 0);
                CHECK(!lmap::parseStatProbeLine("# comment", e));
                CHECK(!lmap::parseStatProbeLine("", e));
                CHECK(!lmap::parseStatProbeLine("label float 0x1 0x2", e));
                CHECK(!lmap::parseStatProbeLine("label int 12 0x2", e));
                CHECK(!lmap::parseStatProbeLine("label int 0x1", e));
                CHECK(lmap::statProbeGroup("stunt.jump.011ee08f") == "stunt.jump");
                CHECK(lmap::statProbeGroup("count.meditations") == "count.meditations");

                // An owner of its own (a shooting range, a drone venue) as an optional last field
                CHECK(lmap::parseStatProbeLine("stunt.jump.011ee08f int 0x1A2B3C4D 0x011EE08F", e) && !e.hasOwner);
                CHECK(lmap::parseStatProbeLine("act.drone_route.capri.routea int 0x9164BFEF 0x00000012 0x00000034", e));
                CHECK(e.hasOwner && e.owner == 0x34u && e.qualifier == 0x12u);
                CHECK(!lmap::parseStatProbeLine("act.x int 0x1 0x2 nothex", e));
                CHECK(lmap::statProbeGroup("act.drone_route.capri.routea") == "act.drone_route");
                CHECK(lmap::statProbeGroup("act.race_won.063f3aef") == "act.race_won");

                // Activities are watched while playing: only a change after the first reading counts
                lmap::StatWatch watch;
                CHECK(lmap::StatWatch::watched("act.race_won.063f3aef") && !lmap::StatWatch::watched("stunt.jump.011ee08f"));
                int before = -1;
                CHECK(!watch.changed(7, 0, before));
                CHECK(!watch.changed(7, 0, before));
                CHECK(watch.changed(7, 1, before) && before == 0);
                CHECK(!watch.changed(7, 1, before));
                CHECK(!watch.changed(8, 5, before));

                // The list shipped: every activity, each statistic once
                std::ifstream list(assetsDir / "data" / "stat_probe.txt");
                CHECK(list.is_open());
                std::map<std::string, int> groups;
                std::set<std::tuple<uint32_t, uint32_t, uint32_t, bool>> ids;
                std::string text;
                while (std::getline(list, text)) {
                    if (text.empty() || text[0] == '#') continue;
                    CHECK(lmap::parseStatProbeLine(text, e));
                    ++groups[lmap::statProbeGroup(e.label)];
                    if (lmap::StatWatch::watched(e.label)) CHECK(ids.insert({e.base, e.qualifier, e.owner, e.hasOwner}).second);
                }
                CHECK(groups["act.race_won"] == 41 && groups["act.race_played"] == 41 && groups["act.challenge"] == 13);
                CHECK(groups["act.range"] == 42 && groups["act.range_runs"] == 42);
                CHECK(groups["act.drone_route"] == 42 && groups["act.drone_tries"] == 42 && groups["act.drone_found"] == 14);
                std::printf("[PASS] Research probe: activities with their own owner, changes watched while playing\n");
            }

            // Catch-up at load for 'p' items: the learnt marker of an id, kept on disk
            auto poolHashes = [&](const std::string& pool) {
                std::vector<uint32_t> out;
                for (const auto& item : items.items()) {
                    if (item.kind == 'p' && item.progressKey == pool) out.push_back(item.hash);
                }
                return out;
            };
            const std::vector<uint32_t> aholIds = poolHashes("ahol");
            const std::vector<uint32_t> watchIds = poolHashes("watch");
            CHECK(aholIds.size() == 112 && items.poolItemCount("ahol") == 112);
            CHECK(watchIds.size() == 34 && items.poolItemCount("watch") == 34);
            const std::filesystem::path learnedPath = std::filesystem::temp_directory_path() / "blipmap_learned_test.txt";
            std::filesystem::remove(learnedPath);
            {
                lmap::LearnedItems learned;
                learned.load(learnedPath);
                CHECK(learned.size() == 0 && learned.find(aholIds[0]) == nullptr);
                CHECK(learned.add(aholIds[0], ahol->front()));
                CHECK(!learned.add(aholIds[0], ahol->back()));
                CHECK(learned.add(watchIds[0], ahol->front()));  // a marker of another pool: never used
            }
            lmap::LearnedItems learned;
            learned.load(learnedPath);
            CHECK(learned.size() == 2 && learned.find(aholIds[0]) && *learned.find(aholIds[0]) == ahol->front());
            std::vector<std::string> caught;
            lmap::GameSyncResolver catchUp;
            catchUp.resolve(items, {aholIds[0], watchIds[0]}, caught, &learned);
            CHECK(caught.size() == 1 && caught[0] == ahol->front());
            std::filesystem::remove(learnedPath);
            // A pool with as many ids as markers: all its markers once every id is found, only once
            caught.clear();
            std::vector<uint32_t> watchAllButOne(watchIds.begin(), watchIds.end() - 1);
            catchUp.resolve(items, watchAllButOne, caught, nullptr);
            CHECK(caught.empty());
            catchUp.resolve(items, {watchIds.back()}, caught, nullptr);
            CHECK(caught.size() == 34 && caught == *items.pool("watch"));
            caught.clear();
            catchUp.resolve(items, watchIds, caught, nullptr);
            CHECK(caught.empty());
            // ...never for a pool with fewer ids than markers
            CHECK(items.poolItemCount("hoop") < items.pool("hoop")->size());
            catchUp.resolve(items, poolHashes("hoop"), caught, nullptr);
            CHECK(caught.empty());
            // A category counter reported without a position means the whole category is found
            uint32_t catId = 0;
            for (const auto& item : items.items()) {
                if (item.kind == 'n' && item.progressKey == "cat_37aacdeb") catId = item.hash;
            }
            CHECK(catId == 0x37AACDEBu);
            catchUp.resolve(items, {catId}, caught, nullptr);
            CHECK(caught.size() == 24 && caught == *items.pool("cat_37aacdeb"));
            caught.clear();
            catchUp.resolve(items, {catId}, caught, nullptr);
            CHECK(caught.empty());
            std::printf("[PASS] Catch-up at load: learnt markers, complete pools and categories\n");
        }

        std::printf("[PASS] Game sync: %zu game items resolve to markers, add-only marking\n", items.items().size());
    }

    {
        namespace fs = std::filesystem;
        const auto folder = fs::temp_directory_path() / ("blipmap_reading_" + std::to_string(GetCurrentProcessId()));
        fs::create_directories(folder / "data");
        for (const auto* file : {"mapgenie.json", "game_items.txt"}) {
            fs::copy_file(assetsDir / "data" / file, folder / "data" / file, fs::copy_options::overwrite_existing);
        }
        const auto progressFile = folder / "progress.json";
        const auto learnedFile = folder / "learned_items.txt";
        constexpr uint32_t ashes = 0x01832C64u, orca = 0x970DEBE3u, lethal = 0xF23C4E7Eu;
        const std::string partial = R"({"collected":["mg:1102848","mg:1099445"]})";
        CHECK(lmap::writeWholeFile(progressFile, partial));
        CHECK(lmap::writeWholeFile(learnedFile, "# comment\r\n01832C64 mg:1091829\r\n"
                                               "970DEBE3 mg:1091821\r\nF23C4E7E mg:1101562\r\n"));
        auto data = std::make_unique<lmap::MapDataStore>();
        lmap::LearnedItems learned;
        {
            lmap::BackgroundWriter writer;
            data->writer = &writer;
            CHECK(data->loadAll(folder));
            learned.load(learnedFile, &writer, data->gameItems().get());
            data->writer = nullptr;
        }
        CHECK(learned.size() == 1 && learned.find(lethal) && !learned.find(ashes) && !learned.find(orca));
        std::string text;
        CHECK(lmap::readWholeFile(learnedFile, text) == lmap::FileRead::Read);
        CHECK(text == "# comment\r\nF23C4E7E mg:1101562\r\n");
        lmap::ProgressStore saved;
        CHECK(saved.load(progressFile, 0) == lmap::ProgressLoad::Read && saved.collected == data->progress.collected);
        CHECK(saved.collected.size() == 5);
        CHECK(lmap::readWholeFile(lmap::withSuffix(progressFile, L".bak"), text) == lmap::FileRead::Read);
        CHECK(text == partial);

        const auto& items = *data->gameItems();
        const auto& offTheHook = *items.readingCopies("mg:1102848");
        CHECK(offTheHook.size() == 4);
        const auto markerRef = [&](const std::string& key) -> lmap::MarkerRef {
            const auto& markers = data->mapgenie.markers;
            const auto it = std::find_if(markers.begin(), markers.end(), [&](const auto& m) { return m.progressKey == key; });
            return it == markers.end() ? lmap::MarkerRef{} : lmap::MarkerRef{static_cast<int>(it - markers.begin())};
        };
        const auto allCopies = [&](bool value) {
            return std::all_of(offTheHook.begin(), offTheHook.end(), [&](const auto& key) {
                return data->progress.isCollected(key) == value && data->isCollected(markerRef(key)) == value;
            });
        };
        const auto ref = markerRef("mg:1091822");
        CHECK(allCopies(true) && data->getCategory(ref)->collectedCount == 4);
        CHECK(!data->toggleCollected(ref) && allCopies(false));
        CHECK(data->getCategory(ref)->collectedCount == 0);
        CHECK(data->toggleCollected(ref) && allCopies(true));
        CHECK(!data->toggleCollected(ref) && allCopies(false));
        // The same single marker key comes from proximity, a learned match or a completed set.
        CHECK(data->markCollectedKeys({"mg:1091823"}, false) == 4 && allCopies(true));
        CHECK(data->markCollectedKeys({"mg:1102848"}, false) == 0);

        lmap::GameSyncResolver resolver;
        std::vector<std::string> keys;
        resolver.resolve(items, {ashes, orca}, keys, &learned);
        CHECK(data->markCollectedKeys(keys, false) == 4);
        CHECK(data->progress.isCollected("mg:1115607") && data->progress.isCollected("mg:1101561"));
        CHECK(!data->progress.isCollected("mg:1091829"));
        CHECK(data->progress.isCollected("mg:1099445") && !data->progress.isCollected("mg:1099444"));

        keys.clear();
        resolver.resolve(items, {lethal}, keys, &learned);
        data->markCollectedKeys(keys);
        CHECK(data->progress.isCollected("mg:1101562") && data->progress.isCollected("mg:1101570"));
        CHECK(allCopies(true));
        CHECK(!data->toggleCollected(ref) && allCopies(false));
        constexpr uint32_t offHash = 0x4B05CAADu;
        keys.clear();
        resolver = {};
        resolver.resolve(items, {offHash}, keys, &learned);
        CHECK(data->markCollectedKeys(keys) == 4 && allCopies(true));
        fs::remove_all(folder);
        std::printf("[PASS] Reading copies: progress migration, manual toggles, verified IDs and resync\n");
    }

    {
        // progress.json: never lost to a damaged, cut, held or protected file
        namespace fs = std::filesystem;
        const auto dir = fs::temp_directory_path() / "leonida_progress_test";
        fs::remove_all(dir);
        const auto file = dir / "progress.json", bak = dir / "progress.json.bak", tmp = dir / "progress.json.tmp";
        auto put = [](const fs::path& where, const std::string& text) { std::ofstream(where, std::ios::binary) << text; };
        auto get = [](const fs::path& where) { std::string text; lmap::readWholeFile(where, text); return text; };
        auto damagedCopies = [&] {
            int n = 0;
            for (const auto& e : fs::directory_iterator(dir)) n += e.path().filename().string().find(".damaged-") != std::string::npos;
            return n;
        };
        using Load = lmap::ProgressLoad;
        lmap::ProgressStore full;
        CHECK(full.load(file, 0) == Load::Absent && full.collected.empty());
        for (int i = 0; i < 299; ++i) full.collected.insert("mg:" + std::to_string(1090000 + i));
        full.collected.insert("gs:42");
        CHECK(full.save(file) && !fs::exists(tmp) && !fs::exists(bak));
        full.collected.insert("mg:7");
        CHECK(full.save(file) && fs::exists(bak) && !fs::exists(tmp));
        lmap::ProgressStore again;
        CHECK(again.load(file, 0) == Load::Read && again.collected == full.collected && again.isCollected("gs:42"));
        CHECK(again.load(bak, 0) == Load::Read && again.collected.size() == 300);
        const std::string good = get(file);

        // Cut: the backup and what is still readable together; the damaged file is kept, the backup untouched
        put(file, good.substr(0, 1000));
        CHECK(again.load(file, 0) == Load::Damaged && again.collected.size() >= 300 && damagedCopies() == 1);
        CHECK(full.load(bak, 0) == Load::Read && full.collected.size() == 300);
        CHECK(full.load(file, 0) == Load::Read && full.collected == again.collected);
        // Cut without any backup (coming from 1.19): the whole keys before the cut
        fs::remove(bak);
        put(file, good.substr(0, 1000));
        CHECK(again.load(file, 0) == Load::Damaged && again.collected.size() > 60 && again.collected.size() < 90);
        for (const auto& k : again.collected) CHECK(good.find('"' + k + '"') != std::string::npos);
        // Empty, or another content
        fs::remove(bak);
        for (const char* text : {"", "{}", "[1,2]", "\x01\x02"}) {
            put(file, text);
            CHECK(again.load(file, 0) == Load::Damaged && again.collected.empty());
        }
        // Stopped between the old file and the new one
        fs::remove(file);
        put(tmp, good);
        CHECK(again.load(file, 0) == Load::Damaged && again.collected.size() == 301 && get(file).size() == good.size());

        // A cut temporary file alone: its whole keys. A stale one goes away, and a progress deleted on purpose stays so
        fs::remove(file);
        fs::remove(bak);
        put(tmp, good.substr(0, 1000));
        CHECK(again.load(file, 0) == Load::Damaged && again.collected.size() > 60);
        put(file, good);
        put(tmp, good);
        CHECK(again.load(file, 0) == Load::Read && !fs::exists(tmp));
        fs::remove(file);
        CHECK(again.load(file, 0) == Load::Absent && again.collected.empty());

        // Settings held at the start: neither read nor replaced with the defaults
        {
            const auto ini = dir / "test.ini";
            lmap::Config mine;
            mine.load(ini);
            mine.syncDelayMs = 77;
            CHECK(mine.save(ini));
            const std::string kept = get(ini);
            HANDLE h = CreateFileW(ini.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            lmap::Config held2;
            CHECK(!held2.load(ini) && held2.unread);
            CloseHandle(h);
            CHECK(!held2.save(ini) && get(ini) == kept);
            lmap::Config free2;
            CHECK(free2.load(ini) && free2.syncDelayMs == 77);
        }

        // Held by another program: not read, so not written over; taken in once it is free
        put(file, good);
        HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        CHECK(again.load(file, 0) == Load::Locked && again.collected.empty());
        again.collected.insert("mg:8");
        CHECK(!again.save(file) && !again.takeMerged());
        CloseHandle(held);
        CHECK(get(file) == good);
        CHECK(again.save(file) && again.takeMerged() && !again.takeMerged() && again.collected.size() == 302);
        CHECK(full.load(file, 0) == Load::Read && full.collected == again.collected);

        // Protected file: the failure is told, the file stays, nothing is left beside it
        SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_READONLY);
        full.collected.insert("mg:9");
        const std::string before = get(file);
        CHECK(!full.save(file) && get(file) == before && !fs::exists(tmp));
        SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL);
        CHECK(full.save(file));

        // The same through the map's data, with the message for the player
        {
            lmap::MapDataStore store;
            store.progressPath = file;
            SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_READONLY);
            using Notice = lmap::MapDataStore::ProgressNotice;
            CHECK(!store.saveProgress() && store.progressNotice == Notice::None);
            store.retryProgressSave();
            store.retryProgressSave();
            CHECK(store.progressNotice == Notice::NotSaved);
            SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL);
            store.progress.load(file, 0);
            store.retryProgressSave();
            store.progressNotice = Notice::None;
            for (int i = 0; i < 4; ++i) store.retryProgressSave();
            CHECK(store.progressNotice == Notice::None);
        }
        fs::remove_all(dir);
        std::printf("[PASS] Progress file: damaged, cut, held or protected, nothing lost\n");
    }

    {
        // One copy at a time; another save is noticed, play is not
        lmap::SingleInstance first, second;
        CHECK(first.claim() && first.claim() && !second.claim() && !first.stopAsked());
        lmap::SingleInstance::askOtherToStop();
        CHECK(first.stopAsked() && !second.claim());
        first.release();
        CHECK(second.claim() && !second.stopAsked());
        second.release();

        using Sign = lmap::SaveWatch::Sign;
        lmap::SaveWatch w;
        CHECK(w.player(false) == Sign::None && w.player(true) == Sign::None && w.player(true) == Sign::None);
        CHECK(w.player(false) == Sign::Gap && w.player(false) == Sign::None && w.player(true) == Sign::None);
        CHECK(w.completion(-1.0f) == Sign::None && w.completion(40.7f) == Sign::None && w.completion(40.7f) == Sign::None);
        CHECK(w.completion(41.2f) == Sign::None && w.completion(-1.0f) == Sign::None && w.completion(41.2f) == Sign::None);
        CHECK(w.completion(12.0f) == Sign::Progress && w.completion(12.1f) == Sign::None && w.completion(41.2f) == Sign::Progress);
        lmap::PassFinds finds;
        for (uint32_t i = 0; i < lmap::PassFinds::kMostAtOnce; ++i) finds.add({i, 0, 0, {}});
        CHECK(!finds.tooMany());
        finds.add({9, 0, 0, {}});
        CHECK(finds.tooMany() && finds.take().size() == 5 && finds.take().empty() && !finds.tooMany());
        std::printf("[PASS] One copy of the mod at a time; another save noticed\n");
    }

    // 5. Headless Direct2D render test for the game pin menu and popup
    Microsoft::WRL::ComPtr<ID3D11Device> d3dDev;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dCtx;
    D3D_FEATURE_LEVEL fl{};
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                      D3D11_SDK_VERSION, &d3dDev, &fl, &d3dCtx)));
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDev;
    CHECK(SUCCEEDED(d3dDev.As(&dxgiDev)));
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory;
    D2D1_FACTORY_OPTIONS opts{};
    CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                      &opts, reinterpret_cast<void**>(d2dFactory.GetAddressOf()))));
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDev;
    CHECK(SUCCEEDED(d2dFactory->CreateDevice(dxgiDev.Get(), &d2dDev)));
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2dCtx;
    CHECK(SUCCEEDED(d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dCtx)));

    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> rt;
    CHECK(SUCCEEDED(d2dCtx->CreateBitmap(D2D1::SizeU(1920, 1080), nullptr, 0, bp, &rt)));
    d2dCtx->SetTarget(rt.Get());

    lmap::IconAtlasManager icons;
    CHECK(icons.init(assetsDir, d2dCtx.Get()));
    CHECK(icons.mapgenieAtlas() != nullptr);
    std::printf("[PASS] WIC decoded the MapGenie icon atlas\n");

    lmap::UiRenderer ui;
    CHECK(ui.init(d2dFactory.Get(), d2dCtx.Get()));

    lmap::PlayerTelemetry tel{};
    tel.valid = true;
    tel.wx = 1000.0;
    tel.wy = 500.0;
    tel.wz = 12.0;

    {
        const auto oldCfg = st.cfg;
        const auto oldIni = st.iniPath;
        const auto oldMap = st.nativeMap;
        st.iniPath = tmpIni;
        st.menuOpen = true;
        st.nativeMap.active = true;
        st.cfg.overlayEnabled = true;
        st.cfg.pinInfo = lmap::PinInfo::Full;
        st.cfg.popup = {};

        lmap::SharedBridge bridge;
        lmap::InputController input;
        auto render = [&] { ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f); };
        auto click = [&](int id) {
            const auto it = std::find_if(st.buttons.begin(), st.buttons.end(), [id](const auto& button) { return button.id == id; });
            if (it == st.buttons.end()) return false;
            const auto rect = it->rect;
            input.onLButtonDown(st, bridge, (rect.left + rect.right) / 2.0f, (rect.top + rect.bottom) / 2.0f);
            return true;
        };

        for (const char* lang : {"en", "fr", "ru", "vi", "zh"}) {
            st.texts.load(assetsDir / "data" / "lang", lang);
            render();
            CHECK(st.listRect.bottom > st.listRect.top && !st.menuRows.empty());
            saveShot(d2dCtx.Get(), rt.Get(), std::string("game-pins-") + lang);
        }
        const auto preview = st.popupPreviewRect;
        const float x = (preview.left + preview.right) / 2.0f;
        const float y = (preview.top + preview.bottom) / 2.0f;
        input.onLButtonDown(st, bridge, x, y);
        CHECK(input.draggingPanel());
        input.onMouseMove(st, x + 300.0f, y - 200.0f);
        input.onLButtonUp(st);
        lmap::Config saved;
        CHECK(saved.load(tmpIni) && saved.popup.x > 0.0f && saved.popup.y < 1.0f);
        render();
        CHECK(st.popupPreviewRect.left > preview.left && st.popupPreviewRect.top < preview.top);
        CHECK(click(lmap::BTN_RESET_POPUP) && st.cfg.popup.x == 0.0f && st.cfg.popup.y == 1.0f);
        CHECK(click(lmap::BTN_SETTINGS) && st.settingsShown);
        render();
        const int delayBefore = st.syncDelayMs();
        CHECK(click(lmap::SET_SYNC_DELAY_PLUS) && st.cfg.syncDelayMs == delayBefore + 5);
        CHECK(click(lmap::SET_OFFSET_X_PLUS) && st.cfg.offsetWx == 10.0);
        CHECK(click(lmap::SET_OFFSET_Y_MINUS) && st.cfg.offsetWy == -10.0);

        const auto clickSetting = [&](int id) {
            const auto row = std::find_if(st.menuRows.begin(), st.menuRows.end(), [id](const auto& item) {
                return item.settingId == id;
            });
            if (row == st.menuRows.end()) return false;
            const float y = st.listRect.top + (static_cast<float>(row - st.menuRows.begin()) + 0.5f) *
                st.listRowHeight - st.listScroll;
            if (y >= st.listRect.bottom) return false;
            input.onLButtonDown(st, bridge, st.listRect.left + 10.0f, y);
            return true;
        };
        CHECK(clickSetting(lmap::SET_RESYNC));
        CHECK(bridge.resync.status(0) == lmap::ResyncStatus::Pending && bridge.resync.start(st.nativeMap.active) == lmap::ResyncKind::None);

        namespace fs = std::filesystem;
        const auto resetDir = fs::temp_directory_path() / ("blipmap_reset_click_" + std::to_string(GetCurrentProcessId()));
        CHECK(fs::create_directory(resetDir));
        const auto oldProgressPath = st.data.progressPath;
        const auto oldProgress = st.data.progress;
        st.data.progressPath = resetDir / "progress.json";
        CHECK(lmap::writeWholeFile(st.data.progressPath, R"({"collected":["mg:1099442"]})"));
        CHECK(st.data.progress.load(st.data.progressPath, 0) == lmap::ProgressLoad::Read);
        CHECK(st.data.progress.isCollected("mg:1099442"));
        CHECK(clickSetting(lmap::SET_PROGRESS_RESET) && st.data.progress.collected.empty());
        CHECK(bridge.resync.status(0) == lmap::ResyncStatus::Pending);
        CHECK(bridge.resync.start(st.nativeMap.active) == lmap::ResyncKind::None);
        CHECK(bridge.resync.start(false) == lmap::ResyncKind::ProgressReset);
        st.data.progressPath = oldProgressPath;
        st.data.progress = oldProgress;
        st.data.mapgenie.recountCollected(st.data.progress);
        fs::remove_all(resetDir);
        const bool syncBefore = st.cfg.gameSync;
        CHECK(clickSetting(lmap::SET_GAME_SYNC) && st.cfg.gameSync != syncBefore);
        CHECK(bridge.gameSyncEnabled.load() == st.cfg.gameSync);
        CHECK(clickSetting(lmap::SET_OVERLAY_ENABLED) && !st.cfg.overlayEnabled);
        CHECK(saved.load(tmpIni) && saved.syncDelayMs == delayBefore + 5 && !saved.autoSync &&
              saved.offsetWx == 10.0 && saved.offsetWy == -10.0 && saved.popup.x == 0.0f && saved.popup.y == 1.0f &&
              saved.gameSync == st.cfg.gameSync && !saved.overlayEnabled);
        CHECK(clickSetting(lmap::SET_OVERLAY_ENABLED) && st.cfg.overlayEnabled);

        float pinX = 0.0f, pinY = 0.0f;
        const auto& markers = st.data.mapgenie.markers;
        const auto visible = std::find_if(markers.begin(), markers.end(), [&](const auto& marker) {
            return st.nativeMap.projectWorldToDip(marker.wx, marker.wy, 1920, 1080, pinX, pinY) &&
                pinX > 0.0f && pinX < 1920.0f && pinY > 0.0f && pinY < 1080.0f;
        });
        CHECK(visible != markers.end());
        st.cfg.offsetWx = st.cfg.offsetWy = 0.0;
        st.menuOpen = false;
        render();
        CHECK(st.visiblePins.empty());
        st.liveGamePinIds.insert(visible->id);
        st.hoveredMarker = {static_cast<int>(visible - markers.begin())};
        render();
        CHECK(st.visiblePins.size() == 1 && lmap::pickProjectedPin(st.visiblePins, pinX, pinY) == st.hoveredMarker);
        st.liveGamePinIds.clear();
        st.hoveredMarker = {};
        st.settingsShown = false;
        st.cfg = oldCfg;
        st.iniPath = oldIni;
        st.nativeMap = oldMap;
    }

    {
        // The key that closes the menu is still held at the next look: not a new press
        CHECK(lmap::repeatsWhileHeld(VK_OEM_4) && lmap::repeatsWhileHeld(VK_OEM_6));
        lmap::KeyPress key;
        CHECK(!key.pressed(false) && key.pressed(true) && !key.pressed(true));
        key.ignoreHeld();  // the menu was open
        CHECK(!key.pressed(true) && !key.pressed(true) && !key.pressed(false) && key.pressed(true));
        key.ignoreHeld();
        CHECK(!key.pressed(false) && key.pressed(true));  // released before the menu closed
        CHECK(!lmap::repeatsWhileHeld('N') && !lmap::repeatsWhileHeld(VK_ESCAPE) && !lmap::repeatsWhileHeld(VK_BACK));
        // One press seen by both ways, in either order, counts once; the next press counts again
        lmap::KeyWays ways;
        using W = lmap::KeyWays;
        CHECK(ways.take(W::Own, 1.00) && !ways.take(W::ViceHook, 1.04));
        CHECK(ways.take(W::ViceHook, 2.00) && !ways.take(W::Own, 2.04));
        CHECK(ways.take(W::ViceHook, 2.20) && ways.take(W::Own, 3.00));
        std::printf("[PASS] Menu key: a held key is one press\n");
    }

    {
        // The game's own map cursor, moved by a keyboard and mouse mod (TrueKeys) while Windows' is hidden or held
        lmap::NativeMapSnapshot mapSnap;
        mapSnap.active = true;
        mapSnap.vpW = 3840.0f;
        mapSnap.vpH = 2160.0f;
        float x = -1.0f, y = -1.0f;
        CHECK(!lmap::steeredMapCursor(mapSnap, false, 1920.0f, 1080.0f, x, y));  // never set by the game
        mapSnap.cursorX = 1920.0f;
        mapSnap.cursorY = 1080.0f;
        CHECK(!lmap::steeredMapCursor(mapSnap, false, 1920.0f, 1080.0f, x, y));  // in the centre: a controller
        mapSnap.cursorX = 960.0f;
        mapSnap.cursorY = 1620.0f;
        CHECK(lmap::steeredMapCursor(mapSnap, false, 1920.0f, 1080.0f, x, y));
        CHECK(std::fabs(x - 480.0f) < 0.01f && std::fabs(y - 810.0f) < 0.01f);
        CHECK(!lmap::steeredMapCursor(mapSnap, true, 1920.0f, 1080.0f, x, y));  // Windows' cursor works: as before
        for (float bad : {-5.0f, 9000.0f, std::numeric_limits<float>::quiet_NaN()}) {
            mapSnap.cursorX = bad;
            CHECK(!lmap::steeredMapCursor(mapSnap, false, 1920.0f, 1080.0f, x, y));
        }
        // Windows' cursor: shown and free, hidden, shown without a picture, held in the centre
        const RECT screen{0, 0, 2560, 1440}, pin{1280, 720, 1281, 721};
        CHECK(lmap::windowsCursorUsable(true, true, screen));
        CHECK(!lmap::windowsCursorUsable(false, true, screen) && !lmap::windowsCursorUsable(true, false, screen));
        CHECK(!lmap::windowsCursorUsable(true, true, pin));
        std::printf("[PASS] Map cursor of the game: followed only when it is the one the mouse moves\n");
    }

    {
        // Read where the game keeps it, and kept up to date on a still map. A pretend game, in memory.
        constexpr size_t kImage = 0x8000000;
        auto* base = static_cast<uint8_t*>(VirtualAlloc(nullptr, kImage, MEM_RESERVE, PAGE_READWRITE));
        auto* heap = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x40000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        CHECK(base && heap);
        auto page = [&](size_t rva) { return VirtualAlloc(base + rva, 0x1000, MEM_COMMIT, PAGE_READWRITE) != nullptr; };
        CHECK(page(0) && page(0x74FC000) && page(0x7F00000) && page(0x22DA000));
        auto put = [](uint8_t* at, auto value) { std::memcpy(at, &value, sizeof(value)); };
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = 0x80;
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + 0x80);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->OptionalHeader.SizeOfImage = kImage;
        const uint8_t prologue[8] = {0x56, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0xCE};
        std::memcpy(base + 0x22DA8C0, prologue, 8);
        uint8_t *mgr = heap, *hub = heap + 0x1000, *buckets = heap + 0x1100, *entry = heap + 0x1200,
                *cam = heap + 0x2000, *vp = heap + 0x4000;
        put(base + 0x74FC260, mgr);
        put(mgr + 0x40D, uint8_t{1});
        put(base + 0x7F00518, hub);
        put(hub + 0x28, uint32_t{1});
        put(hub + 0x20, buckets);
        put(buckets, entry);
        put(entry, uint32_t{0x23});
        put(entry + 8, cam + 0x2B0);
        put(cam, cam);
        put(cam + 0x153, uint8_t{1});
        put(cam + 0x155, uint8_t{1});
        put(cam + 0x1C0, vp);
        put(vp + 0x1ABF4, uint8_t{1});
        put(vp + 0x19A44, 1920.0f);
        put(vp + 0x19A48, 1080.0f);
        put(vp + 0x19A58, 700.0f);
        put(vp + 0x19A5C, 300.0f);
        lmap::NativeMapCamReader reader;
        reader.init(base, lmap::kKnownGameBuild);
        lmap::NativeMapSnapshot mapSnap;
        CHECK(reader.pollSynced(10.0, 40, mapSnap) && mapSnap.active);
        CHECK(mapSnap.vpW == 1920.0f && mapSnap.cursorX == 700.0f && mapSnap.cursorY == 300.0f);
        put(vp + 0x19A58, 900.0f);  // the map does not move, the cursor does
        CHECK(reader.pollSynced(10.01, 40, mapSnap) && mapSnap.cursorX == 900.0f);
        put(vp + 0x1ABF4, uint8_t{0});  // one missed look
        CHECK(reader.pollSynced(10.02, 40, mapSnap) && mapSnap.active && mapSnap.cursorX == 900.0f);
        VirtualFree(heap, 0, MEM_RELEASE);
        VirtualFree(base, 0, MEM_RELEASE);
        std::printf("[PASS] Map cursor of the game: read from its place, on a still map too\n");
    }

    {
        // TrueKeys: found by its file, and only the keys both mods use are named
        const auto dir = std::filesystem::temp_directory_path() / "leonida_truekeys_test";
        std::filesystem::create_directories(dir);
        std::filesystem::remove(dir / "truekeys.ini");
        CHECK(!lmap::trueKeysIn({dir, {}}));
        { std::ofstream f(dir / "truekeys.ini"); f << "[options]\n"; }
        CHECK(lmap::trueKeysIn({{}, dir}));
        std::filesystem::remove_all(dir);

        lmap::Config keys;
        CHECK(lmap::keysSharedWithTrueKeys(keys) == "N, C");
        keys.menuKeyName = "F9";
        keys.quickCollectKeyName = "k";
        keys.parseKeys();
        CHECK(lmap::keysSharedWithTrueKeys(keys).empty());
        CHECK(keys.save(tmpIni));
        lmap::Config back;
        CHECK(back.load(tmpIni) && back.menuKey == VK_F9 && back.quickCollectKey == 'K');
        // G on the map is free in TrueKeys; opening the menu is for everywhere, the horn included
        lmap::Config g;
        g.menuKeyName = "G";
        g.quickCollectKeyName = "K";
        g.parseKeys();
        CHECK(lmap::keysSharedWithTrueKeys(g) == "G");
        std::printf("[PASS] TrueKeys: found, shared keys named and kept in the .ini\n");
    }

    {
        const lmap::Config oldCfg = st.cfg;
        const auto oldMap = st.nativeMap;
        const auto oldTarget = st.targetMarkerScreen;
        const auto oldTel = tel;
        st.menuOpen = false;
        st.hoveredMarker = {};
        st.targetMarkerScreen = {};
        st.nativeMap.active = true;
        st.cfg.overlayEnabled = true;
        st.cfg.pinInfo = lmap::PinInfo::Full;
        tel.screenFadedOut = false;
        lmap::RedrawGate gate;
        const auto ask = [&] { return gate.needed(st, tel, 1920, 1080); };
        CHECK(!lmap::overlayHasPicture(st));
        CHECK(ask() && !ask());
        st.nativeMap.fullComposite.c[3][0] += 0.01f;
        CHECK(!ask());  // projection can move without changing a visible overlay widget
        st.hoveredMarker = {3};
        CHECK(lmap::overlayHasPicture(st) && ask() && !ask());
        st.cfg.popup.x += 0.05f;
        CHECK(ask() && !ask());
        CHECK(gate.needed(st, tel, 1280, 720));
        st.menuOpen = true;
        CHECK(ask() && !ask());
        st.mouseX += 1.0f;
        CHECK(ask() && !ask());
        ++st.configRevision;
        CHECK(ask() && !ask());
        gate.reset();
        CHECK(ask() && !ask());
        st.menuOpen = false;
        st.nativeMap.active = false;
        CHECK(!lmap::overlayHasPicture(st));
        st.targetMarkerScreen = {1, 0.5f, 0.5f, 31.1f, true};
        CHECK(lmap::overlayHasPicture(st) && ask() && !ask());
        st.targetMarkerScreen.distance = 31.4f;
        CHECK(!ask());
        st.targetMarkerScreen.distance = 31.6f;
        CHECK(ask() && !ask());
        st.targetMarkerScreen.x = 0.6f;
        CHECK(ask() && !ask());
        st.targetMarkerScreen = {};
        st.treasureMarkerScreens = {{2, 0.3f, 0.5f, 33.0f, true}};
        CHECK(lmap::overlayHasPicture(st) && ask() && !ask());
        st.treasureMarkerScreens[0].y = 0.6f;
        CHECK(ask() && !ask());
        st.treasureMarkerScreens.clear();
        CHECK(!lmap::overlayHasPicture(st) && ask() && !ask());
        st.cfg = oldCfg;
        st.nativeMap = oldMap;
        st.targetMarkerScreen = oldTarget;
        tel = oldTel;
        std::printf("[PASS] Overlay pictures redraw on visual changes\\n");
    }

    {
        using namespace lmap;
        constexpr auto load = workFor(GameEvent::Load);
        CHECK(load.pins && load.validate && load.sync && load.waypoint);
        constexpr auto close = workFor(GameEvent::MapClose);
        CHECK(close.pins && close.validate && close.sync && close.waypoint);
        constexpr auto key = workFor(GameEvent::PauseKey);
        CHECK(!key.pins && !key.validate && key.sync && !key.waypoint);
        CHECK(workFor(GameEvent::Settings).pins && !workFor(GameEvent::Settings, true).pins);
        CHECK(workFor(GameEvent::Collected).pins && !workFor(GameEvent::Collected).sync);
        CHECK(workFor(GameEvent::Duplicates).pins && !workFor(GameEvent::Duplicates).sync);

        std::unordered_set<int64_t> dupes{1, 2};
        const auto match = [](int64_t id) -> std::optional<int64_t> {
            return id > 0 ? std::optional{id} : std::nullopt;
        };
        CHECK(replaceGameDupes(dupes, std::vector<int64_t>{2, 3, 3, 0}, match));
        CHECK(!dupes.contains(1) && dupes.contains(2) && dupes.contains(3) && dupes.size() == 2);
        CHECK(!replaceGameDupes(dupes, std::vector<int64_t>{3, 2}, match));
        CHECK(replaceGameDupes(dupes, std::vector<int64_t>{}, match) && dupes.empty());

        auto spriteCache = std::make_unique<PinSpriteCache>();
        SharedBridge::PinIcon icon;
        icon.width = icon.height = 1;
        icon.rgba = {0, 0, 0, 255};
        uint32_t addedSprites = 0;
        size_t restoredSprites = 0, warnings = 0, releasedSprites = 0;
        const auto addSprite = [&] { return PinSpriteCache::Registration{42, ++addedSprites}; };
        const auto restoreSprite = [&](uint32_t revision, uint32_t hash) {
            ++restoredSprites;
            return revision == 1 && hash == 42;
        };
        const auto warnLimit = [&] { ++warnings; };
        const auto releaseSprites = [&] {
            spriteCache->release([&](uint32_t hash) {
                if (hash != 42) return false;
                ++releasedSprites;
                return true;
            });
        };
        CHECK(spriteCache->acquire(icon, addSprite, restoreSprite, warnLimit) == 42);
        icon.cell[0] = 1;  // same name and pixels, from a different atlas cell
        CHECK(spriteCache->acquire(icon, addSprite, restoreSprite, warnLimit) == 42);
        CHECK(addedSprites == 1 && restoredSprites == 0 && spriteCache->active() == 1);
        releaseSprites();
        CHECK(releasedSprites == 1 && spriteCache->active() == 0 && spriteCache->names() == 1);
        CHECK(spriteCache->acquire(icon, addSprite, restoreSprite, warnLimit) == 42);
        CHECK(addedSprites == 1 && restoredSprites == 1);
        for (int cell = 1; cell < static_cast<int>(kPinSpriteAddLimit); ++cell) {
            releaseSprites();
            icon.rgba[0] = static_cast<uint8_t>(cell);
            CHECK(spriteCache->acquire(icon, addSprite, restoreSprite, warnLimit) == 42);
        }
        releaseSprites();
        icon.rgba[1] = 1;
        CHECK(spriteCache->acquire(icon, addSprite, restoreSprite, warnLimit) == 0);
        CHECK(spriteCache->acquire(icon, addSprite, restoreSprite, warnLimit) == 0);
        CHECK(warnings == 1 && addedSprites == 256 && spriteCache->adds() == 256);
        icon.rgba = {0, 0, 0, 255};
        CHECK(spriteCache->acquire(icon, addSprite, restoreSprite, warnLimit) == 42);
        CHECK(restoredSprites == 2 && addedSprites == 256);

        ResyncRequest resync;
        CHECK(resync.status(0) == ResyncStatus::Idle && resync.start(false) == ResyncKind::None);
        resync.request();
        resync.request();
        CHECK(resync.start(true) == ResyncKind::None && resync.status(1) == ResyncStatus::Pending);
        CHECK(resync.start(false) == ResyncKind::Manual && resync.status(2) == ResyncStatus::Running);
        resync.request();
        CHECK(resync.start(false) == ResyncKind::None);
        resync.finish(3);
        CHECK(resync.status(3) == ResyncStatus::Done && resync.status(4003) == ResyncStatus::Idle);
        resync.request();
        CHECK(resync.start(false) == ResyncKind::Manual);

        MissingPinHandles missing;
        std::vector<uint64_t> rebuild;
        for (uint64_t id : {11, 12, 13}) {
            if (missing.check(id, id == 12)) rebuild.push_back(id);
        }
        CHECK(rebuild.size() == 2 && rebuild[0] == 11 && rebuild[1] == 13);
        missing.created(11);
        missing.created(11);
        missing.created(12);
        CHECK(missing.checked() == 3 && missing.rebuilt() == 1);

        SharedBridge::GamePinTarget current, desired;
        CHECK(pinDelta(current, desired) == PinDelta::Keep);
        desired.dimmed = true;
        CHECK(pinDelta(current, desired) == PinDelta::Restyle);
        desired.wx = 12.0;
        CHECK(pinDelta(current, desired) == PinDelta::Replace);
        desired.wx = current.wx;
        desired.sprite = 1;
        CHECK(pinDelta(current, desired) == PinDelta::Replace);

        struct TestBudget {
            int remaining;
            bool available() const { return remaining > 0; }
        } budget{2};
        LatestWork<int> work;
        std::vector<int> finished;
        const auto apply = [&](int pin) {
            --budget.remaining;
            finished.push_back(pin);
            return true;
        };
        // A mode switch may retire pins across ticks. No new pin is live
        // before the old handles and their sprite holds are gone.
        std::vector<int> live{-1, -2};
        bool held = true;
        const auto remove = [&](auto it) {
            --budget.remaining;
            live.erase(it);
            return true;
        };
        const auto switchMode = [&] {
            if (!retirePinSet(live, budget, remove)) return;
            held = false;
            work.run(budget, [&](int pin) {
                if (held || std::any_of(live.begin(), live.end(), [](int id) { return id < 0; })) return false;
                live.push_back(pin);
                return apply(pin);
            });
        };
        work.replace({3, 4, 5});
        budget.remaining = 1;
        switchMode();
        CHECK(held && live == std::vector<int>({-2}) && finished.empty());
        budget.remaining = 2;
        switchMode();
        CHECK(!held && live == std::vector<int>({3}) && work.pending());
        budget.remaining = 2;
        // Once retirement completes, only run the incoming queue.
        work.run(budget, apply);
        CHECK(!work.pending() && finished == std::vector<int>({3, 4, 5}));

        CHECK(allowedPins(3300, 339) == 2833);
        CHECK(allowedPins(3300, 1522) == 1650);
        CHECK(allowedPins(3300, 3172) == 0 && allowedPins(3300, 3400) == 0);
        const std::vector<int> nearestFirst{7, 3, 9, 1};
        std::vector<int> selected;
        size_t cursor = 0;
        budget.remaining = 2;
        const auto prepare = [&](int pin) {
            --budget.remaining;
            return pin != 3;  // a pin whose collected style is unavailable
        };
        const size_t cap = allowedPins(3300, 3170);
        selectNearestPins(nearestFirst, cap, cursor, selected, budget, prepare);
        CHECK(selected == std::vector<int>({7}) && cursor == 2);
        budget.remaining = 2;
        selectNearestPins(nearestFirst, cap, cursor, selected, budget, prepare);
        CHECK(selected == std::vector<int>({7, 9}) && cursor == 3);

        finished.clear();
        budget.remaining = 2;
        work.replace({1, 2, 3, 4});
        work.run(budget, apply);
        CHECK(work.pending() && finished == std::vector<int>({1, 2}));
        work.replace({5, 6});
        work.run(budget, apply);
        CHECK(work.pending() && finished.size() == 2);
        budget.remaining = 5;
        work.run(budget, apply);
        CHECK(!work.pending() && finished == std::vector<int>({1, 2, 5, 6}));
    }

    {
        namespace fs = std::filesystem;
        const auto dir = fs::temp_directory_path() / "leonida_writer_test";
        const auto file = dir / "progress.json";
        const auto backup = dir / "progress.json.bak";
        CHECK(lmap::writeWholeFile(file, "original"));
        {
            lmap::BackgroundWriter writer(std::chrono::hours(1));
            CHECK(writer.submit(file, "intermediate", true));
            CHECK(writer.submit(file, "latest", true));
            writer.flush();
        }
        std::string bytes;
        CHECK(lmap::readWholeFile(file, bytes) == lmap::FileRead::Read && bytes == "latest");
        CHECK(lmap::readWholeFile(backup, bytes) == lmap::FileRead::Read && bytes == "original");
        {
            lmap::BackgroundWriter writer;
            CHECK(writer.submit(file, "latest", true));
        }
        CHECK(lmap::readWholeFile(backup, bytes) == lmap::FileRead::Read && bytes == "original");
        fs::remove(file);
        fs::remove(backup);
        fs::remove(dir);
    }

    {
        // Keys chosen in the settings, with real clicks and keys
        using namespace lmap;
        for (UINT vk = 1; vk < 0xFF; ++vk) CHECK(Config::parseKeyName(Config::keyName(vk), 0) == vk);
        CHECK(Config::keyLabel("F9") == L"F9" && Config::keyLabel("none") == L"\x2013" && !Config::keyLabel("0xDE").empty());
        const auto tmpDir = std::filesystem::temp_directory_path() / "blipmap_keys_test";
        std::filesystem::remove_all(tmpDir);
        std::filesystem::create_directories(tmpDir);
        const auto oldIni = st.iniPath, oldBase = st.baseDir, oldProgress = st.data.progressPath;
        const Config oldCfg = st.cfg;
        const auto oldMap = st.nativeMap;
        st.baseDir = assetsDir;
        st.iniPath = tmpDir / "test.ini";
        st.data.progressPath = tmpDir / "progress.json";
        st.cfg = Config{};
        st.cfg.parseKeys();
        st.nativeMap.active = true;
        st.menuOpen = true;
        st.settingsShown = true;
        st.listScroll = 0.0f;
        SharedBridge bridge;
        InputController input;
        input.setCallbacks([&](bool open) { st.menuOpen = open; st.keyCapture = -1; });
        auto draw = [&] { ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f); };
        auto key = [&](UINT vk) { input.onKeyDown(st, vk); };
        auto clickRow = [&](int setting) {
            draw();
            for (size_t i = 0; i < st.menuRows.size(); ++i) {
                if (st.menuRows[i].settingId != setting) continue;
                st.listScroll = std::clamp(i * st.listRowHeight, 0.0f, st.listMaxScroll);
                input.onLButtonDown(st, bridge, st.listRect.left + 40.0f, st.listRect.top + i * st.listRowHeight + 15.0f - st.listScroll);
                draw();
                return true;
            }
            return false;
        };
        const int menu = SET_KEY_0 + static_cast<int>(KeyAction::Menu), collect = SET_KEY_0 + static_cast<int>(KeyAction::Collect);

        key('O');
        CHECK(st.cfg.overlayEnabled);
        CHECK(clickRow(SET_OVERLAY_ENABLED) && !st.cfg.overlayEnabled);
        key('O');
        CHECK(!st.cfg.overlayEnabled);
        CHECK(clickRow(SET_OVERLAY_ENABLED) && st.cfg.overlayEnabled);
        CHECK(clickRow(collect) && st.keyCapture == static_cast<int>(KeyAction::Collect) && (st.keyCapture >= 0 || st.animTime < st.keyQuietUntil));
        saveShot(d2dCtx.Get(), rt.Get(), "touches-choix");
        key('N');  // the menu's own: refused, and the menu stays
        CHECK(st.keyCapture >= 0 && st.menuOpen && st.cfg.quickCollectKey == 'C');
        for (UINT vk : {VK_SHIFT, VK_RETURN, VK_UP, VK_OEM_4}) key(vk);
        CHECK(st.keyCapture >= 0 && st.cfg.quickCollectKey == 'C');
        key(VK_F9);
        CHECK(st.keyCapture < 0 && st.cfg.quickCollectKey == VK_F9 && st.cfg.quickCollectKeyName == "F9");
        CHECK((st.keyCapture >= 0 || st.animTime < st.keyQuietUntil));  // the same press, coming through ViceHook, does nothing
        st.animTime += 0.5;
        CHECK(!(st.keyCapture >= 0 || st.animTime < st.keyQuietUntil));
        CHECK(clickRow(collect));
        key(VK_ESCAPE);
        CHECK(st.keyCapture < 0 && st.menuOpen && st.cfg.quickCollectKey == VK_F9);

        // No key at all, except for the menu: nothing would open it any more
        CHECK(clickRow(collect));
        key(VK_BACK);
        CHECK(st.cfg.quickCollectKey == 0 && st.keyCapture < 0);
        CHECK(clickRow(menu));
        key(VK_BACK);
        CHECK(st.cfg.menuKey == 'N' && st.keyCapture >= 0);
        key(0xDE);  // a key without a name of its own
        CHECK(st.cfg.menuKey == 0xDE);
        Config written;
        CHECK(written.load(st.iniPath) && written.quickCollectKey == 0 && written.menuKey == 0xDE && written.quickTeleportKey == 'G');

        // A click elsewhere gives up, the menu closing too
        CHECK(clickRow(collect) && clickRow(SET_COLLECT_SOUND) && st.keyCapture < 0);
        CHECK(clickRow(SET_KEYS_RESET) && st.cfg.menuKey == 'N' && st.cfg.quickCollectKey == 'C');

        const int teleport = SET_KEY_0 + static_cast<int>(KeyAction::Teleport);
        CHECK(clickRow(teleport));
        key('J');
        CHECK(st.cfg.quickTeleportKey == 'J');
        CHECK(written.load(st.iniPath) && written.quickTeleportKey == 'J');
        st.animTime += 0.5;
        key('N');
        CHECK(!st.menuOpen);

        st.iniPath = oldIni;
        st.baseDir = oldBase;
        st.data.progressPath = oldProgress;
        st.cfg = oldCfg;
        st.nativeMap = oldMap;
        std::filesystem::remove_all(tmpDir);
        std::printf("[PASS] Keys chosen in the settings: taken, refused, removed, saved, used by the open menu\n");
    }

    ui.shutdown();
    icons.shutdown();
    CoUninitialize();
    std::printf("[PASS] Game pin menu and popup rendered\n");
    return 0;
}
