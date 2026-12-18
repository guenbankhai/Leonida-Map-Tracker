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
#include "../src/game_sync.h"
#include "../src/game_pin_icons.h"
#include "../src/game_pin_look.h"
#include "../src/ui_strings.h"
#include "../src/json_mini.h"
#include <sstream>
#include "../src/app_state.h"
#include "../src/blip_probe.h"
#include "../src/input_controller.h"
#include "../src/key_conflicts.h"
#include "../src/game_build.h"
#include "../src/native_map_cam.h"
#include "../src/collect_notice.h"
#include "../src/overlay_style.h"
#include "../src/pin_sprites.h"
#include "../src/redraw_gate.h"
#include "../src/safe_file.h"
#include "../src/single_instance.h"
#include "../src/tile_manager.h"
#include "../src/setup_guide.h"
#include "../src/teleport_plan.h"
#include "../src/update_check.h"
#include "../src/ui_renderer.h"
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
    std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / "leonidanativemap_test.ini";

    // 1. Config INI, ui_language & sync_delay_ms round-trip tests (pure KB/M, no gamepad)
    lmap::Config cfg;
    cfg.parseKeys();
    CHECK(cfg.targetMarker);
    CHECK(cfg.menuKey == 'N');
    CHECK(cfg.overlayToggleKey == 'O');
    CHECK(cfg.quickCollectKey == 'C');
    CHECK(cfg.quickTeleportKey == 'G');
    CHECK(cfg.syncDelayMs == 40);
    cfg.syncDelayMs = 55;
    CHECK(!cfg.autoSync && cfg.collectSound);
    cfg.collectSound = false;
    cfg.autoSync = true;
    {
        CHECK(cfg.showTracker && cfg.trackerCorner == 1);
        lmap::Config tracker = cfg;
        tracker.showTracker = false;
        tracker.targetMarker = false;
        tracker.trackerCorner = 3;
        CHECK(tracker.trackerX < 0.0f && tracker.trackerY < 0.0f);
        tracker.trackerX = 1830.5f;
        tracker.trackerY = 212.0f;
        CHECK(tracker.save(tmpIni));
        lmap::Config savedTracker;
        CHECK(savedTracker.load(tmpIni));
        CHECK(!savedTracker.targetMarker);
        CHECK(!savedTracker.showTracker && savedTracker.trackerCorner == 3);
        CHECK(savedTracker.trackerX == 1830.5f && savedTracker.trackerY == 212.0f);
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
            CHECK(old.isChinese() == (std::string(code) == "zh"));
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
        // The teleport message is never cut, even inside a long accented title
        std::string longTitle;
        for (int i = 0; i < 200; ++i) longTitle += "\xC3\xA9";  // "é" x 200
        const std::string done = lmap::formatTeleportDone("Téléportation vers %s (%.0f, %.0f, Z=%.1f)", longTitle, 1.0, 2.0, 3.5);
        CHECK(done.find(longTitle) != std::string::npos && done.size() > 400);
        CHECK(done.size() > 18 && done.compare(done.size() - 14, 14, " (1, 2, Z=3.5)") == 0);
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
        CHECK(en.entries.size() == lmap::kUiStringCount && lmap::kUiStringCount > 90);
        for (const auto& [key, text] : en.entries) CHECK(text.find(L"GTA") == std::wstring::npos);
        for (size_t i = 0; i < lmap::kUiStringCount; ++i) {
            const auto& def = lmap::kUiStrings[i];
            CHECK(en.entries.count(def.key) == 1 && en.entries.at(def.key) == def.en);
            CHECK(fr.entries.count(def.key) == 1);
            CHECK(lmap::formatSpecs(fr.entries.at(def.key)) == lmap::formatSpecs(def.en));
            if (zh.entries.count(def.key)) CHECK(lmap::formatSpecs(zh.entries.at(def.key)) == lmap::formatSpecs(def.en));
        }
        const auto snapshot = std::filesystem::current_path() / "native-overlay" / "tests" / "data" / "ui_texts_1.4.tsv";
        std::ifstream tsv(snapshot, std::ios::binary);
        if (!tsv.is_open()) {
            std::printf("[SKIP] Interface texts of 1.4: %s not found (run from the repository root)\n",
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
            // English texts reworded on purpose since 1.4 (the game is no longer named): old -> new
            const std::map<std::wstring, std::wstring> reworded = {
                {L"○ Open GTA VI world map (M / Pause Map) to project pins", L"○ Open the game's world map (M / Pause Map) to project pins"},
                {L"● Synced to GTA VI Native Map  (", L"● Synced to the game's map  ("},
            };
            size_t rewordedSeen = 0;
            while (std::getline(tsv, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                const size_t t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
                CHECK(t1 != std::string::npos && t2 != std::string::npos);
                const std::wstring wen = unescapeTsv(line.substr(0, t1));
                const std::wstring wzh = unescapeTsv(line.substr(t1 + 1, t2 - t1 - 1));
                const std::wstring wfr = unescapeTsv(line.substr(t2 + 1));
                const auto newEn = reworded.find(wen);
                const std::wstring expectedEn = newEn == reworded.end() ? wen : newEn->second;
                rewordedSeen += newEn == reworded.end() ? 0 : 1;
                bool found = en.name == wen && zh.name == wzh && fr.name == wfr;
                for (const auto& [key, text] : en.entries) {
                    if (found) break;
                    found = text == expectedEn && zh.entries.count(key) && zh.entries.at(key) == wzh && fr.entries.at(key) == wfr;
                }
                if (!found) std::fprintf(stderr, "[FAIL] 1.4 text not reproduced: %s\n", line.c_str());
                CHECK(found);
                ++checked;
            }
            CHECK(checked >= 100);
            CHECK(rewordedSeen == reworded.size());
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
        const lmap::MarkerRef ref{lmap::MapSource::MapGenie, 0};
        const lmap::ProjectedPin pins[] = {{ref, 100.0f, 200.0f, false, 12.0f}};
        CHECK(lmap::pickProjectedPin(pins, 111.0f, 200.0f) == ref);
        CHECK(lmap::pickProjectedPin(pins, 112.0f, 200.0f) == ref);
        CHECK(!lmap::pickProjectedPin(pins, 113.0f, 200.0f).valid());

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

    // Ticked by the game: a sound while playing, the message when the map opens
    {
        lmap::CollectNotice notice;
        CHECK(notice.takeMessage(true) == 0);
        CHECK(notice.collected(1, false) && notice.takeMessage(false) == 0);
        CHECK(notice.collected(2, false) && notice.takeMessage(false) == 0);
        CHECK(notice.takeMessage(true) == 3 && notice.takeMessage(true) == 0);  // all at once, then nothing
        CHECK(!notice.collected(1, true) && notice.takeMessage(true) == 1);     // map open: message, no sound

        const std::vector<uint8_t> wav = lmap::makeCollectChime();
        uint32_t riff = 0, data = 0;
        std::memcpy(&riff, &wav[4], 4);
        std::memcpy(&data, &wav[40], 4);
        CHECK(std::memcmp(wav.data(), "RIFF", 4) == 0 && riff == wav.size() - 8 && data == wav.size() - 44);
        int peak = 0;
        for (size_t i = 44; i + 1 < wav.size(); i += 2) {
            int16_t v = 0;
            std::memcpy(&v, &wav[i], 2);
            peak = std::max(peak, std::abs(static_cast<int>(v)));
        }
        CHECK(peak > 3000 && peak < 16000);  // heard, but never loud
        std::printf("[PASS] Collected: sound while playing, message on the map\n");
    }

    // New versions: numbers compared as numbers, nothing but digits and dots kept from the address
    {
        using lmap::isNewerVersion;
        CHECK(isNewerVersion("1.17", "1.16") && isNewerVersion("v1.100", "1.99") && isNewerVersion("2.0", "1.17"));
        CHECK(isNewerVersion("1.16.1", "1.16") && !isNewerVersion("1.16.0", "1.16"));
        CHECK(!isNewerVersion("1.16", "1.16") && !isNewerVersion("1.9", "1.16") && !isNewerVersion("1.17", "1.17-test1"));
        CHECK(!isNewerVersion("", "1.16") && !isNewerVersion("latest", "1.16") && !isNewerVersion("1.17", ""));
        const std::string base = "https://github.com/dimouch-design/Leonida-Map-Tracker/releases/";
        CHECK(lmap::versionFromReleaseUrl(base + "tag/v1.16") == "1.16");
        CHECK(lmap::versionFromReleaseUrl(base + "tag/v1.16%n<b>") == "1.16");
        CHECK(lmap::versionFromReleaseUrl(base + "tag/nightly").empty() && lmap::versionFromReleaseUrl(base).empty());
        CHECK(!lmap::versionNumbers(lmap::kVersion).empty());
        std::printf("[PASS] New versions: compared as numbers, address cleaned\n");
    }

    // A new .ini opens the guide, one from before the guide does not; the answers are kept
    {
        const auto ini = std::filesystem::temp_directory_path() / "leonidanativemap_setup.ini";
        std::filesystem::remove(ini);
        lmap::Config fresh, again, before;
        CHECK(!fresh.load(ini) && !fresh.setupDone && fresh.updateCheck == -1);
        CHECK(again.load(ini) && !again.setupDone && again.updateCheck == -1);  // left before the end: offered again
        again.setupDone = true;
        again.updateCheck = 1;
        again.save(ini);
        lmap::Config kept;
        CHECK(kept.load(ini) && kept.setupDone && kept.updateCheck == 1);
        { std::ofstream old(ini, std::ios::trunc); old << "[overlay]\nui_language=fr\n"; }
        CHECK(before.load(ini) && before.setupDone && before.updateCheck == -1);
        std::filesystem::remove(ini);
        std::printf("[PASS] Setup guide: new installation told from an older one\n");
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
        const auto path = std::filesystem::temp_directory_path() / "leonidanativemap_collected_display_test.ini";
        auto data = std::make_unique<lmap::MapDataStore>();
        auto& ds = data->mapgenie;
        ds.loaded = true;
        ds.source = lmap::MapSource::MapGenie;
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
            data->nearestUncollected(lmap::MapSource::MapGenie, 0.0, 0.0, 100.0, 10, pins, dim, 1);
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
        const auto source = lmap::MapSource::MapGenie;
        CHECK(ds.loadFromJson(json, source, data->progress));
        CHECK(ds.markers.size() == 4);
        CHECK(ds.markers[0].wx == 110 && ds.markers[0].wy == -200 && ds.markers[0].wz == -8.5);
        CHECK(ds.markers[1].wx == 130 && ds.markers[1].wy == -200 && !ds.markers[1].wz);
        CHECK(ds.markers[2].wx == 6 && ds.markers[2].wy == 7 && !ds.markers[2].positionOverridden);

        ds.setAllCategories(true);
        ds.categories[0].pinMode = 1;
        ds.categories[1].pinMode = 0;
        CHECK(data->pickWaypointTarget(source, 111, -200, 1).index == 0);
        CHECK(data->pickWaypointTarget(source, 150, -200, 1).index == 1);
        CHECK(!data->pickWaypointTarget(source, 150.1, -200, 1).valid());
        ds.markers[0].collectedCached = true;
        CHECK(!data->pickWaypointTarget(source, 111, -200, 1).valid());
        std::filesystem::remove_all(folder);
    }

    // 4. Load Gamersky + MapGenie datasets
    lmap::OverlayAppState st;
    st.baseDir = assetsDir;
    st.cfg = cfg;
    st.cfg.gamePins = false;
    st.nativeMap = snap;
    CHECK(st.data.loadAll(assetsDir));
    CHECK(st.data.gamersky.markers.size() > 4000);
    CHECK(st.data.mapgenie.markers.size() > 4000);
    {
        // Game pins: one pin mode shown at a time (data/pin_modes.txt), every MapGenie category in one
        auto& mg = st.data.mapgenie;
        int cats[lmap::Config::kPinModes] = {}, markers[lmap::Config::kPinModes] = {};
        for (const auto& c : mg.categories) {
            CHECK(c.pinMode >= 0 && c.pinMode < lmap::Config::kPinModes);
            ++cats[c.pinMode];
            markers[c.pinMode] += c.totalCount;
        }
        CHECK(cats[0] == 63 && cats[1] == 37 && cats[2] == 50);
        CHECK(markers[0] == 1810 && markers[1] == 1651 && markers[2] == 901);
        for (const auto& c : st.data.gamersky.categories) CHECK(c.pinMode == -1);

        std::vector<bool> before;
        for (const auto& c : mg.categories) before.push_back(c.enabled);
        mg.setAllCategories(true);
        st.data.gamersky.setAllCategories(true);
        std::vector<lmap::MapDataStore::NearbyMarker> inMode;
        st.data.nearestUncollected(lmap::MapSource::Both, 0.0, 0.0, 1.0e7, 100000, inMode, true, 1);
        CHECK(inMode.size() == 1651);
        for (const auto& n : inMode) CHECK(n.category && n.category->pinMode == 1);

        // A group of two modes: its switch moves only the categories of the shown mode, and is kept
        int robberies = -1;
        for (int g = 0; g < static_cast<int>(mg.groups.size()); ++g) if (mg.groups[g].name == "Robberies") robberies = g;
        CHECK(robberies >= 0);
        int loot = 0, services = 0;
        for (int ci : mg.groups[robberies].categoryIndices) (mg.categories[ci].pinMode == 1 ? loot : services) += 1;
        CHECK(loot == 3 && services == 10);
        mg.toggleGroup(robberies, 1);
        const auto tmpModes = std::filesystem::temp_directory_path() / "leonidanativemap_modes_test.txt";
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
        for (int mode = 0; mode < lmap::Config::kPinModes; ++mode) {
            const auto icons = lmap::cutPinIcons(mg, mode, atlas);
            CHECK(!icons.empty() && icons.size() <= lmap::kPinIconSlots);
            std::set<int> served;
            for (size_t i = 0; i < icons.size(); ++i) {
                CHECK(icons[i].slot == static_cast<int>(i) + 1);
                CHECK(icons[i].rgba.size() == static_cast<size_t>(icons[i].width) * icons[i].height * 4);
                for (int id : icons[i].catIds) CHECK(served.insert(id).second);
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
        const auto tmpIni = std::filesystem::temp_directory_path() / "leonidanativemap_pinmode_test.ini";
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
        auto& gs = st.data.gamersky;
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        int onIdx = -1, offIdx = -1;
        for (int i = 0; i < static_cast<int>(mg.categories.size()); ++i) {
            if (mg.categories[i].enabled && onIdx < 0) onIdx = i;
            if (!mg.categories[i].enabled && offIdx < 0) offIdx = i;
        }
        CHECK(onIdx >= 0 && offIdx >= 0 && !gs.categories.empty());
        for (const auto* ds : {&mg, &gs}) {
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
        const bool gsFirst = !gs.categories[0].enabled;
        gs.categories[0].enabled = gsFirst;
        std::vector<bool> expectedMg, expectedGs;
        for (const auto& c : mg.categories) expectedMg.push_back(c.enabled);
        for (const auto& c : gs.categories) expectedGs.push_back(c.enabled);

        const auto tmpFilters = std::filesystem::temp_directory_path() / "leonidanativemap_filters_test.txt";
        std::filesystem::remove(tmpFilters);
        CHECK(!st.data.loadFilters(tmpFilters));  // no file: nothing changes
        CHECK(st.data.saveFilters(tmpFilters));
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        CHECK(mg.categories[onIdx].enabled && !mg.categories[offIdx].enabled);
        CHECK(st.data.loadFilters(tmpFilters));
        for (size_t i = 0; i < mg.categories.size(); ++i) CHECK(mg.categories[i].enabled == expectedMg[i]);
        for (size_t i = 0; i < gs.categories.size(); ++i) CHECK(gs.categories[i].enabled == expectedGs[i]);
        {
            // Everything hidden is remembered too (not mistaken for "no filters saved")
            mg.setAllCategories(false);
            gs.setAllCategories(false);
            CHECK(st.data.saveFilters(tmpFilters));
            mg.applyPresetCoreCollectibles();
            gs.applyPresetCoreCollectibles();
            CHECK(st.data.loadFilters(tmpFilters));
            for (const auto& c : mg.categories) CHECK(!c.enabled);
            for (const auto& c : gs.categories) CHECK(!c.enabled);
        }
        {
            // A category missing from the file (added by a data update) keeps the default;
            // unknown names, other sources and broken lines are ignored
            const auto& group = mg.groups[mg.categories[onIdx].groupIndex];
            std::ofstream f(tmpFilters, std::ios::binary);
            f << "# comment\n"
              << "mapgenie\t0\t" << group.name << "\t" << mg.categories[onIdx].name << "\n"
              << "mapgenie\t1\tNo such group\tNo such category\n"
              << "elsewhere\t1\t" << group.name << "\t" << mg.categories[onIdx].name << "\n"
              << "mapgenie\t1\n"
              << "broken line\n";
        }
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        std::vector<bool> preset;
        for (const auto& c : mg.categories) preset.push_back(c.enabled);
        CHECK(st.data.loadFilters(tmpFilters));
        for (size_t i = 0; i < mg.categories.size(); ++i) {
            CHECK(mg.categories[i].enabled == (static_cast<int>(i) == onIdx ? false : static_cast<bool>(preset[i])));
        }
        std::filesystem::remove(tmpFilters);
        // The rest of the checks run on the default filters, whatever the installed filters.txt holds
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        std::printf("[PASS] Filters kept between sessions: saved, restored, defaults for new categories\n");
    }
    {
        // The user's own filter presets (presets.txt): the shown categories under a name
        using Store = lmap::MapDataStore;
        auto& data = st.data;
        auto& mg = data.mapgenie;
        auto& gs = data.gamersky;
        CHECK(data.presetsPath == assetsDir / "presets.txt");
        data.presets.clear();  // the installed ones, only in memory
        const auto tmpPresets = std::filesystem::temp_directory_path() / "leonidanativemap_presets_test.txt";
        std::filesystem::remove(tmpPresets);
        CHECK(!data.loadPresets(tmpPresets) && data.presets.empty());

        mg.setAllCategories(false);
        gs.setAllCategories(false);
        mg.categories[0].enabled = true;
        gs.categories[2].enabled = true;
        CHECK(data.storePreset(L"  Chasse été  ") == Store::PresetStored::Added);
        CHECK(data.presets.size() == 1 && data.presets[0].name == L"Chasse été");
        CHECK(data.presetShown(0));
        mg.categories[1].enabled = true;
        CHECK(!data.presetShown(0));
        CHECK(data.storePreset(L"Braquages") == Store::PresetStored::Added);
        CHECK(data.presetShown(1) && !data.presetShown(0));

        CHECK(data.applyPreset(0));
        CHECK(mg.categories[0].enabled && !mg.categories[1].enabled && gs.categories[2].enabled && data.presetShown(0));
        CHECK(!data.applyPreset(2) && !data.applyPreset(-1) && !data.presetShown(2));

        // Same name whatever the case: replaced in place
        mg.categories[3].enabled = true;
        CHECK(data.storePreset(L"CHASSE ÉTÉ") == Store::PresetStored::Replaced);
        CHECK(data.presets.size() == 2 && data.presets[0].name == L"CHASSE ÉTÉ" && data.presetShown(0));
        CHECK(data.storePreset(L"   ") == Store::PresetStored::Invalid);

        // Back from the file, names and choices; a category this version does not know is kept
        CHECK(data.savePresets(tmpPresets));
        { std::ofstream f(tmpPresets, std::ios::binary | std::ios::app); f << "mapgenie\tFuture group\tFuture category\nbroken\n"; }
        data.presets.clear();
        mg.setAllCategories(true);
        CHECK(data.loadPresets(tmpPresets) && data.presets.size() == 2);
        CHECK(data.presets[0].name == L"CHASSE ÉTÉ" && data.presets[1].name == L"Braquages");
        CHECK(data.applyPreset(0) && mg.categories[0].enabled && mg.categories[3].enabled && !mg.categories[1].enabled);
        CHECK(data.savePresets(tmpPresets));
        {
            std::ifstream f(tmpPresets, std::ios::binary);
            std::stringstream all;
            all << f.rdbuf();
            CHECK(all.str().find("mapgenie\tFuture group\tFuture category\n") != std::string::npos);
            CHECK(all.str().find("broken") == std::string::npos);
        }

        // A full list refuses a new name, still replaces an existing one
        while (data.presets.size() < Store::kMaxPresets) {
            CHECK(data.storePreset(L"P" + std::to_wstring(data.presets.size())) == Store::PresetStored::Added);
        }
        CHECK(data.storePreset(L"One more") == Store::PresetStored::Full && data.presets.size() == Store::kMaxPresets);
        CHECK(data.storePreset(L"braquages") == Store::PresetStored::Replaced);
        CHECK(data.removePreset(0) && data.presets[0].name == L"braquages" && !data.removePreset(99));

        std::filesystem::remove(tmpPresets);
        data.presets.clear();
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        std::printf("[PASS] Own filter presets: stored, applied, replaced, removed, back from the file\n");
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
        std::vector<lmap::MarkerRef> hits;
        st.data.search(lmap::MapSource::MapGenie, "BLEU SARCELLE", otis->wx, otis->wy, false, hits, 120, L"fr-FR");
        CHECK(!hits.empty() && st.data.getMarker(hits.front())->id == otis->id);
        st.data.search(lmap::MapSource::MapGenie, "fresque", otis->wx, otis->wy, false, hits, 120, L"fr-FR");
        CHECK(!hits.empty());
        // Every French text of 1.4 comes back, and only those
        {
            std::ifstream snapFile(std::filesystem::current_path() / "native-overlay" / "tests" / "data" / "marker_texts_1.4.json",
                               std::ios::binary);
            if (!snapFile.is_open()) {
                std::printf("[SKIP] Marker texts of 1.4: snapshot not found (run from the repository root)\n");
            } else {
                std::ostringstream all;
                all << snapFile.rdbuf();
                lmap::Json snapshot;
                CHECK(lmap::Json::parse(all.str(), snapshot));
                const auto& snapMarkers = snapshot.get("markers")->obj;
                size_t titles = 0, descs = 0;
                for (const auto& marker : st.data.mapgenie.markers) {
                    auto it = snapMarkers.find(std::to_string(marker.id));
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
                    CHECK(c.wnameLocal == (fr ? lmap::MapDataStore::utf8ToWide(fr->str) : L""));
                }
                CHECK(names > 0);
            }
        }
        // English: no file, the data's own text; switching back gives the same French again
        CHECK(!st.data.applyMarkerLanguage(dataDir, "en"));
        CHECK(otis->displayTitle() == L"Otis Adams - Teal");
        CHECK(otis->displayDescription().find(L"black chair") != std::wstring::npos);
        st.data.search(lmap::MapSource::MapGenie, "mural", otis->wx, otis->wy, false, hits, 120, L"");
        CHECK(!hits.empty());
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
        std::printf("[PASS] French MapGenie card, original text, search, and progress key\n");
        std::printf("[PASS] Marker texts per language: 1.4 French unchanged, live switch, English fallback\n");
    }
    {
        // Collection tracker: one row per group, enabled categories only, started first, completed last
        // (in-memory counts only, restored afterwards)
        auto& ds = st.data.mapgenie;
        std::vector<lmap::MapDataStore::TrackerEntry> entries;
        int coll = 0, total = 0;
        std::vector<int> saved;
        int expectedTotal = 0, enabledCats = 0;
        for (auto& c : ds.categories) {
            saved.push_back(c.collectedCount);
            c.collectedCount = 0;
            if (c.enabled) { expectedTotal += c.totalCount; ++enabledCats; }
        }
        st.data.trackerEntries(lmap::MapSource::MapGenie, entries, coll, total);
        CHECK(entries.size() >= 3 && static_cast<int>(entries.size()) < enabledCats);
        CHECK(coll == 0 && total == expectedTotal);
        int rowsTotal = 0;
        for (const auto& e : entries) {
            CHECK(ds.categories[e.catIdx].enabled && ds.categories[e.catIdx].groupIndex == e.groupIdx);
            rowsTotal += e.total;
        }
        CHECK(rowsTotal == expectedTotal);
        const auto startedEntry = entries.back();
        const auto doneEntry = entries.front();
        CHECK(startedEntry.total >= 2);
        ds.categories[startedEntry.catIdx].collectedCount = 1;
        for (int ci : ds.groups[doneEntry.groupIdx].categoryIndices) {
            if (ds.categories[ci].enabled) ds.categories[ci].collectedCount = ds.categories[ci].totalCount;
        }
        st.data.trackerEntries(lmap::MapSource::MapGenie, entries, coll, total);
        CHECK(entries.front().groupIdx == startedEntry.groupIdx && entries.front().collected == 1);
        CHECK(entries.back().groupIdx == doneEntry.groupIdx && entries.back().collected == doneEntry.total);
        CHECK(coll == 1 + doneEntry.total && total == expectedTotal);
        for (size_t i = 0; i < saved.size(); ++i) ds.categories[i].collectedCount = saved[i];
        std::printf("[PASS] Collection tracker: %zu tracked groups, %d markers\n", entries.size(), total);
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
            bool known = false;
            for (const auto& m : st.data.mapgenie.markers) {
                if (m.progressKey == item.progressKey) { known = true; break; }
            }
            if (known) ++resolved;
            if (known && !fresh && !st.data.progress.isCollected(item.progressKey)) fresh = &item;
        }
        CHECK(resolved == items.items().size());
        CHECK(fresh != nullptr);
        int collBefore = 0, totalBefore = 0, collAfter = 0, totalAfter = 0;
        st.data.totalsFor(lmap::MapSource::MapGenie, collBefore, totalBefore);
        const std::vector<std::string> keys = {fresh->progressKey, "mg:0-unknown", fresh->progressKey};
        CHECK(st.data.markCollectedKeys(keys, false) == 1);
        CHECK(st.data.progress.isCollected(fresh->progressKey));
        CHECK(st.data.markCollectedKeys(keys, false) == 0);
        st.data.totalsFor(lmap::MapSource::MapGenie, collAfter, totalAfter);
        CHECK(collAfter == collBefore + 1 && totalAfter == totalBefore);
        st.data.progress.collected.erase(fresh->progressKey);
        st.data.mapgenie.recountCollected(st.data.progress);
        st.data.totalsFor(lmap::MapSource::MapGenie, collAfter, totalAfter);
        CHECK(collAfter == collBefore);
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
                // Minimap targets: nearest first, only enabled categories, never collected ones
                auto& ds = st.data.mapgenie;
                const bool wasEnabled = ds.categories[target->catIndex].enabled;
                ds.categories[target->catIndex].enabled = true;
                std::vector<lmap::MapDataStore::NearbyMarker> nearby;
                st.data.nearestUncollected(lmap::MapSource::MapGenie, target->wx, target->wy, 300.0, 5, nearby);
                CHECK(!nearby.empty() && nearby.size() <= 5 && nearby.front().progressKey == target->progressKey);
                for (size_t i = 1; i < nearby.size(); ++i) CHECK(nearby[i - 1].dist <= nearby[i].dist && nearby[i].dist <= 300.0);
                st.data.nearestUncollected(lmap::MapSource::Gamersky, target->wx, target->wy, 300.0, 5, nearby);
                for (const auto& n : nearby) CHECK(n.progressKey != target->progressKey);
                ds.categories[target->catIndex].enabled = false;
                st.data.nearestUncollected(lmap::MapSource::MapGenie, target->wx, target->wy, 300.0, 5, nearby);
                for (const auto& n : nearby) CHECK(n.progressKey != target->progressKey);
                ds.categories[target->catIndex].enabled = true;
                st.data.progress.collected.insert(target->progressKey);
                st.data.mapgenie.recountCollected(st.data.progress);
                st.data.nearestUncollected(lmap::MapSource::MapGenie, target->wx, target->wy, 300.0, 5, nearby);
                for (const auto& n : nearby) CHECK(n.progressKey != target->progressKey);
                st.data.nearestUncollected(lmap::MapSource::MapGenie, target->wx, target->wy, 300.0, 5, nearby, true);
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
            // Category counters (kind 'n'): the reading category points at the reading markers
            // (one per title of the 45 the game counts, so it can never be reported complete;
            // a counter reported without a position is tested below)
            const lmap::GameItem* reading = items.find(0xF00DFD81u);
            CHECK(reading != nullptr && reading->kind == 'n' && reading->progressKey == "reading");
            CHECK(items.pool("reading") != nullptr && items.pool("reading")->size() == 60);
            // Minimap icon rules: a category rule wins over its group's rule
            lmap::MinimapIconRules iconRules;
            CHECK(iconRules.load(assetsDir / "data" / "minimap_icons.txt"));
            const lmap::MinimapIconRule* weaponRule = iconRules.match("Unique Weapon Variant", "Exploration");
            CHECK(weaponRule != nullptr && weaponRule->sprite == "blip_weapon_pistol" &&
                  weaponRule->spriteHash == lmap::joaat("blip_weapon_pistol"));
            const lmap::MinimapIconRule* bookRule = iconRules.match("Magazine, Book, or Comic", "Exploration");
            CHECK(bookRule != nullptr && bookRule->sprite.empty() && bookRule->spriteHash == 0 &&
                  bookRule->styleHash == lmap::joaat("blip_style_investigation"));
            CHECK(iconRules.match("ATM", "Points of Interest") == nullptr);
            // Style family (watches, clothes, magazine looks): the sunglasses emoji (catalog round 6)
            const lmap::MinimapIconRule* watchRule = iconRules.match("Watch", "Style");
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
                    const lmap::MinimapIconRule* rule = iconRules.match(category, group);
                    CHECK(rule != nullptr && rule->sprite == sprite);
                }
                // A name the game does not have gives an invisible blip: only those seen in game
                const std::set<std::string> seen = {"", "blip_weapon_pistol", "blip_cash", "blip_car", "blip_boat", "blip_plane",
                    "blip_lock", "blip_npc", "blip_emoji_skull", "blip_emoji_camera", "blip_emoji_money", "blip_emoji_fire",
                    "blip_emoji_heart", "blip_emoji_star", "blip_emoji_eyes", "blip_emoji_diamond", "blip_emoji_gun",
                    "blip_emoji_party", "blip_emoji_poop", "blip_emoji_sunglasses"};
                for (const auto& rule : iconRules.rules()) CHECK(seen.count(rule.sprite) == 1);
                std::printf("[PASS] Minimap icons: own icons of 1.14, only sprites seen in game\n");
            }
            for (const auto& rule : iconRules.rules()) {
                bool named = false;
                for (const auto& c : st.data.mapgenie.categories) named = named || c.name == rule.name;
                for (const auto& g : st.data.mapgenie.groups) named = named || g.name == rule.name;
                CHECK(named);
            }
            CHECK(iconRules.labelFor('k', 0xCB1AC53u) == 0xCB1AC53u);   // weapon kit: its own name
            CHECK(iconRules.labelFor('c', 0x00F01FA2u) == 0x33E2E9FDu);  // anything else: "Pick-up"
            CHECK(iconRules.labelFor(0, 0) == 0x33E2E9FDu);
            CHECK(iconRules.labelFor('k', 0) == 0x33E2E9FDu);
            lmap::MinimapIconRules defaults;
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
            const std::filesystem::path learnedPath = std::filesystem::temp_directory_path() / "leonidanativemap_learned_test.txt";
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
    std::printf("[PASS] Datasets loaded: Gamersky=%zu markers, MapGenie=%zu markers\n",
                st.data.gamersky.markers.size(), st.data.mapgenie.markers.size());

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
        for (int i = 0; i < 300; ++i) full.collected.insert("mg:" + std::to_string(1090000 + i));
        CHECK(full.save(file) && !fs::exists(tmp) && !fs::exists(bak));
        full.collected.insert("mg:7");
        CHECK(full.save(file) && fs::exists(bak) && !fs::exists(tmp));
        lmap::ProgressStore again;
        CHECK(again.load(file, 0) == Load::Read && again.collected == full.collected);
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
            mine.setupDone = true;
            CHECK(mine.save(ini));
            const std::string kept = get(ini);
            HANDLE h = CreateFileW(ini.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            lmap::Config held2;
            CHECK(!held2.load(ini) && held2.unread);
            CloseHandle(h);
            CHECK(!held2.save(ini) && get(ini) == kept);
            lmap::Config free2;
            CHECK(free2.load(ini) && free2.syncDelayMs == 77 && free2.setupDone);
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

    // 5. Headless Direct2D + WIC IconAtlas + Native Overlay + 3-Tab Control Menu render test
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
    CHECK(icons.gamerskyAtlas() != nullptr && icons.mapgenieAtlas() != nullptr);
    std::printf("[PASS] WIC decoded Gamersky & MapGenie icon atlases\n");

    lmap::UiRenderer ui;
    CHECK(ui.init(d2dFactory.Get(), d2dCtx.Get()));

    lmap::PlayerTelemetry tel{};
    tel.valid = true;
    tel.wx = 1000.0;
    tel.wy = 500.0;
    tel.wz = 12.0;

    // Test passive native-map pin projection & hover card
    st.menuOpen = false;
    st.hoveredMarker = {lmap::MapSource::Gamersky, 0};
    ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f);
    CHECK(!st.visiblePins.empty());
    std::printf("[PASS] Native map projection rendered %zu visible markers in viewport\n", st.visiblePins.size());

    // Pin sprites (point 2 of issue #3): tier maths, baked alphas, and a
    // pixel comparison of the sprite against the direct drawing.
    {
        CHECK(lmap::pinSpriteTier(7.5f) == 15);
        CHECK(lmap::pinSpriteTier(7.74f) == 15);
        CHECK(lmap::pinSpriteTier(7.76f) == 16);
        CHECK(lmap::pinSpriteTierRadius(20) == 10.0f);
        CHECK(lmap::pinSpriteHalf(13.5f) > 13.5f + 1.6f);
        CHECK(lmap::pinSpriteHalf(7.5f) > 7.5f * 0.72f + 4.4f);
        const auto bakedColl = lmap::pinSpriteBakedAlphas(true, true);
        CHECK(bakedColl.icon == 0.40f && bakedColl.badge == 0.96f);
        const auto bakedPlain = lmap::pinSpriteBakedAlphas(false, false);
        CHECK(bakedPlain.bg == 0.88f && bakedPlain.ring == 1.0f);

        const lmap::Category* spriteCat = nullptr;
        for (const auto& c : st.data.mapgenie.categories) {
            if (c.iconRect.valid()) { spriteCat = &c; break; }
        }
        CHECK(spriteCat != nullptr);

        lmap::PinSprites sprites;
        CHECK(!sprites.draw(d2dCtx.Get(), icons.mapgenieAtlas(), spriteCat, 80.0f, 80.0f, 10.0f, false, 1.0f));
        CHECK(sprites.init(d2dCtx.Get()));

        auto makeTarget = [&]() {
            Microsoft::WRL::ComPtr<ID2D1Bitmap1> bmp;
            d2dCtx->CreateBitmap(D2D1::SizeU(160, 160), nullptr, 0, bp, &bmp);
            return bmp;
        };
        auto readPixels = [&](ID2D1Bitmap1* from) {
            std::vector<uint8_t> px;
            Microsoft::WRL::ComPtr<ID2D1Bitmap1> copy;
            const auto props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, from->GetPixelFormat());
            if (FAILED(d2dCtx->CreateBitmap(from->GetPixelSize(), nullptr, 0, props, &copy)) ||
                FAILED(copy->CopyFromBitmap(nullptr, from, nullptr))) return px;
            D2D1_MAPPED_RECT map{};
            if (FAILED(copy->Map(D2D1_MAP_OPTIONS_READ, &map))) return px;
            const UINT w = from->GetPixelSize().width, h = from->GetPixelSize().height;
            for (UINT yy = 0; yy < h; ++yy) {
                const uint8_t* row = map.bits + yy * map.pitch;
                px.insert(px.end(), row, row + w * 4);
            }
            copy->Unmap();
            return px;
        };

        // Direct drawing of a collected pin (alpha 1: body at 0.40, badge at 0.96)
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
        CHECK(SUCCEEDED(d2dCtx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush)));
        auto directBmp = makeTarget();
        CHECK(directBmp != nullptr);
        d2dCtx->SetTarget(directBmp.Get());
        d2dCtx->BeginDraw();
        d2dCtx->Clear(D2D1::ColorF(0, 0, 0, 0));
        lmap::PinSprites::drawBody(d2dCtx.Get(), brush.Get(), icons.mapgenieAtlas(), spriteCat,
                                   80.0f, 80.0f, 10.0f, 0.84f * 0.40f, 0.90f * 0.40f, 0.40f);
        lmap::PinSprites::drawBadge(d2dCtx.Get(), brush.Get(), 80.0f, 80.0f, 10.0f, 0.96f);
        CHECK(SUCCEEDED(d2dCtx->EndDraw()));

        // Same pin through the sprite: queued first, drawn after buildPending
        auto spriteBmp = makeTarget();
        CHECK(spriteBmp != nullptr);
        d2dCtx->SetTarget(spriteBmp.Get());
        d2dCtx->BeginDraw();
        d2dCtx->Clear(D2D1::ColorF(0, 0, 0, 0));
        CHECK(!sprites.draw(d2dCtx.Get(), icons.mapgenieAtlas(), spriteCat, 80.0f, 80.0f, 10.0f, true, 1.0f));
        CHECK(SUCCEEDED(d2dCtx->EndDraw()));
        sprites.buildPending();
        CHECK(sprites.cachedCount() == 1);
        d2dCtx->BeginDraw();
        d2dCtx->Clear(D2D1::ColorF(0, 0, 0, 0));
        CHECK(sprites.draw(d2dCtx.Get(), icons.mapgenieAtlas(), spriteCat, 80.0f, 80.0f, 10.0f, true, 1.0f));
        CHECK(SUCCEEDED(d2dCtx->EndDraw()));

        const std::vector<uint8_t> directPx = readPixels(directBmp.Get());
        const std::vector<uint8_t> spritePx = readPixels(spriteBmp.Get());
        CHECK(!directPx.empty() && directPx.size() == spritePx.size());
        double diffSum = 0.0;
        std::size_t bigDiff = 0;
        for (std::size_t i = 0; i < directPx.size(); ++i) {
            const int d = std::abs(static_cast<int>(directPx[i]) - static_cast<int>(spritePx[i]));
            diffSum += d;
            if (d > 32) ++bigDiff;
        }
        const double meanDiff = diffSum / static_cast<double>(directPx.size());
        CHECK(meanDiff <= 4.0);
        CHECK(bigDiff * 50 < directPx.size());  // under 2% of channels far apart (antialiasing)

        // The collected badge is green in the sprite, inside the badge disc
        const std::size_t badgeIdx = (75 * 160 + 89) * 4;  // BGRA at (89, 75)
        CHECK(spritePx[badgeIdx + 1] > 120 && spritePx[badgeIdx + 1] > spritePx[badgeIdx + 2]);

        // Another size: the last sprite stands in at once, the right one comes next; then nothing waits
        auto drawAt = [&](float radius) {
            sprites.beginFrame();
            d2dCtx->BeginDraw();
            const bool drawn = sprites.draw(d2dCtx.Get(), icons.mapgenieAtlas(), spriteCat, 80.0f, 80.0f, radius, true, 1.0f);
            d2dCtx->EndDraw();
            return drawn;
        };
        CHECK(drawAt(10.0f) && !sprites.waiting());
        CHECK(drawAt(20.0f) && sprites.waiting() && sprites.cachedCount() == 0);  // the far size was dropped
        sprites.buildPending();
        CHECK(sprites.cachedCount() == 1 && drawAt(20.0f) && !sprites.waiting());

        // Many at once: a few per frame, all of them in the end
        {
            lmap::PinSprites many;
            CHECK(many.init(d2dCtx.Get()));
            const auto& cats = st.data.mapgenie.categories;
            auto drawAll = [&](float radius) {
                int direct = 0;
                many.beginFrame();
                d2dCtx->BeginDraw();
                for (const auto& c : cats) direct += many.draw(d2dCtx.Get(), icons.mapgenieAtlas(), &c, 80.0f, 80.0f, radius, false, 1.0f) ? 0 : 1;
                d2dCtx->EndDraw();
                many.buildPending();
                return direct;
            };
            CHECK(drawAll(10.0f) == static_cast<int>(cats.size()) && many.waiting() && many.cachedCount() >= 6);
            int frames = 1;
            while (many.waiting() && frames < 200) { drawAll(10.0f); ++frames; }
            CHECK(!many.waiting() && many.cachedCount() == cats.size());
            CHECK(drawAll(12.0f) == 0 && many.waiting());  // a zoom step: never the slow drawing again
            for (int i = 0; i < 5; ++i) CHECK(drawAll(12.0f + static_cast<float>(i)) == 0);  // quicker than they are made
            for (frames = 0; many.waiting() && frames < 200; ++frames) drawAll(16.0f);
            CHECK(!many.waiting() && many.cachedCount() == cats.size());
            many.shutdown();
            CHECK(!many.waiting() && many.cachedCount() == 0);
        }

        // The mod's own icons (data/arcade_icons.txt, icons/arcade_atlas.png)
        {
            auto& mg = st.data.mapgenie;
            auto catOf = [&](int id) { return &mg.categories[mg.catIdToIndex.at(id)]; };
            lmap::Category* books = catOf(29120);
            lmap::Category* trains = catOf(29038);
            const lmap::IconRect trainRect = trains->ownRect;
            trains->ownRect = {};  // as a category added by its source, not drawn yet
            CHECK(icons.ownAtlas() != nullptr);
            CHECK(books->ownRect.valid() && !trains->ownRect.valid());
            CHECK(icons.art(lmap::MapSource::MapGenie, books).own &&
                  icons.art(lmap::MapSource::MapGenie, books).atlas == icons.ownAtlas());
            CHECK(!icons.art(lmap::MapSource::MapGenie, trains).own &&
                  icons.art(lmap::MapSource::MapGenie, trains).atlas == icons.mapgenieAtlas());
            CHECK(icons.art(lmap::MapSource::Gamersky, nullptr).atlas == icons.gamerskyAtlas());
            trains->ownRect = trainRect;
            int served = 0;
            const auto atlasSize = icons.ownAtlas()->GetPixelSize();
            for (const auto* ds : {&st.data.gamersky, &st.data.mapgenie}) {
                for (const auto& c : ds->categories) {
                    if (!c.ownRect.valid()) continue;
                    ++served;
                    CHECK(static_cast<UINT>(c.ownRect.x + c.ownRect.w) <= atlasSize.width &&
                          static_cast<UINT>(c.ownRect.y + c.ownRect.h) <= atlasSize.height);
                }
            }
            CHECK(served == static_cast<int>(st.data.gamersky.categories.size() + st.data.mapgenie.categories.size()));  // every one

            // A place outside the picture, a damaged table, no table or no picture: the source's icon
            const lmap::IconRect good = books->ownRect;
            books->ownRect = {static_cast<int>(atlasSize.width) - 10, 0, 160, 160};
            CHECK(!icons.art(lmap::MapSource::MapGenie, books).own);
            books->ownRect = {2147483000, 0, 2147483000, 160};
            CHECK(!icons.art(lmap::MapSource::MapGenie, books).own);
            books->ownRect = good;
            const auto table = std::filesystem::temp_directory_path() / "leonida_own_icons.txt";
            {
                std::ofstream f(table, std::ios::trunc);
                f << "# note\n\nmg 29120 1 2 3 4\r\nmg 29120 1 2\nmg abc 1 2 3 4\nxx 29120 5 5 5 5\nmg 1 1 2 3 4\n"
                     "mg 29120 -8 0 9 9\nmg 29120 0 0 0 9\n\xff\xfe\n";
            }
            CHECK(st.data.loadOwnIcons(table) == 1 && books->ownRect.x == 1 && books->ownRect.h == 4);
            std::filesystem::remove(table);
            CHECK(st.data.loadOwnIcons(table) == 0);
            CHECK(st.data.loadOwnIcons(assetsDir / "data" / "arcade_icons.txt") == served && books->ownRect.x == good.x);
            lmap::IconAtlasManager none;
            CHECK(!none.init(std::filesystem::temp_directory_path() / "leonida_no_such_folder", d2dCtx.Get()));
            CHECK(!none.art(lmap::MapSource::MapGenie, books).own && none.art(lmap::MapSource::MapGenie, books).atlas == nullptr);

            // Three styles, one layout; the choice is kept in the .ini, an unknown one changes nothing
            ID2D1Bitmap* styles[lmap::Config::kIconStyles] = {};
            for (int i = 0; i < lmap::Config::kIconStyles; ++i) {
                icons.setStyle(i);
                styles[i] = icons.ownAtlas();
                CHECK(styles[i] != nullptr && styles[i]->GetPixelSize().width == atlasSize.width &&
                      styles[i]->GetPixelSize().height == atlasSize.height);
                CHECK(icons.art(lmap::MapSource::MapGenie, books).atlas == styles[i]);
            }
            CHECK(styles[0] != styles[1] && styles[1] != styles[2] && styles[0] != styles[2]);
            icons.setStyle(0);
            {
                const auto ini = std::filesystem::temp_directory_path() / "leonida_icon_style.ini";
                for (int i = 0; i < lmap::Config::kIconStyles; ++i) {
                    lmap::Config written, read;
                    written.iconStyle = i;
                    written.save(ini);
                    CHECK(read.load(ini) && read.iconStyle == i);
                }
                for (float size : lmap::Config::kUiScales) {  // size of the interface, kept
                    lmap::Config written, read;
                    written.uiScale = size;
                    written.save(ini);
                    CHECK(read.load(ini) && std::fabs(read.uiScale - size) < 0.001f);
                }
                { std::ofstream f(ini, std::ios::trunc); f << "[display]\nicon_style=cubist\nui_scale=9\n"; }
                lmap::Config odd;
                odd.load(ini);
                CHECK(odd.iconStyle == 0);
                CHECK(odd.uiScale == 1.5f);  // out of range: the nearest end
                std::filesystem::remove(ini);
            }

            // Prepared or drawn directly, the same picture; no disc behind it
            lmap::PinSprites own;
            CHECK(own.init(d2dCtx.Get()));
            auto shoot = [&](bool prepared, float radius) {
                d2dCtx->SetTarget(directBmp.Get());
                d2dCtx->BeginDraw();
                d2dCtx->Clear(D2D1::ColorF(0, 0, 0, 0));
                if (prepared) own.draw(d2dCtx.Get(), icons.ownAtlas(), books, 80.0f, 80.0f, radius, false, 1.0f, true);
                else lmap::PinSprites::drawBody(d2dCtx.Get(), brush.Get(), icons.ownAtlas(), books, 80.0f, 80.0f, radius, 1.0f, 1.0f, 1.0f, true);
                d2dCtx->EndDraw();
                return readPixels(directBmp.Get());
            };
            shoot(true, 13.5f);
            own.buildPending();
            const auto prepared = shoot(true, 13.5f), direct = shoot(false, 13.5f);
            CHECK(prepared.size() == direct.size() && !direct.empty());
            double off = 0.0;
            for (std::size_t i = 0; i < direct.size(); ++i) off += std::abs(static_cast<int>(prepared[i]) - static_cast<int>(direct[i]));
            CHECK(off / static_cast<double>(direct.size()) <= 4.0);
            CHECK(direct[(80 * 160 + 80) * 4 + 3] > 200);         // the book
            CHECK(direct[(65 * 160 + 65) * 4 + 3] < 20);          // its corner stays clear
            std::printf("[PASS] Own icons: %d categories, the others keep their source's, damaged table ignored\n", served);

            // Time to prepare every icon of a source, old then new
            for (const bool mine : {false, true}) {
                lmap::PinSprites timed;
                CHECK(timed.init(d2dCtx.Get()));
                d2dCtx->SetTarget(rt.Get());
                const auto t0 = std::chrono::steady_clock::now();
                do {
                    timed.beginFrame();
                    d2dCtx->BeginDraw();
                    for (const auto& c : mg.categories) {
                        if (!c.ownRect.valid()) continue;
                        timed.draw(d2dCtx.Get(), mine ? icons.ownAtlas() : icons.mapgenieAtlas(), &c, 80.0f, 80.0f, 11.0f, false, 1.0f, mine);
                    }
                    d2dCtx->EndDraw();
                    timed.buildPending();
                } while (timed.waiting());
                std::printf("       %s icons prepared in %.1f ms\n", mine ? "own" : "source",
                            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            }

            // And 600 drawn directly, as on the very first frame of the map
            for (const bool mine : {false, true}) {
                d2dCtx->SetTarget(rt.Get());
                const auto t0 = std::chrono::steady_clock::now();
                d2dCtx->BeginDraw();
                for (int i = 0; i < 600; ++i) {
                    lmap::PinSprites::drawBody(d2dCtx.Get(), brush.Get(), mine ? icons.ownAtlas() : icons.mapgenieAtlas(), books,
                                               40.0f + static_cast<float>(i % 40) * 40.0f, 40.0f + static_cast<float>(i / 40) * 40.0f,
                                               11.0f, 0.84f, 0.9f, 1.0f, mine);
                }
                d2dCtx->EndDraw();
                std::printf("       600 %s icons drawn directly in %.1f ms\n", mine ? "own" : "source",
                            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            }

            // To be looked at: every category at the sizes of the map
            if (std::getenv("LEONIDA_SHOTS")) {
                d2dCtx->SetTarget(rt.Get());
                d2dCtx->BeginDraw();
                d2dCtx->Clear(D2D1::ColorF(0, 0, 0, 0));
                float y = 30.0f;
                for (const float radius : {7.5f, 9.0f, 11.0f, 13.5f, 20.25f, 27.0f}) {
                    float x = 30.0f;
                    for (const auto& c : mg.categories) {
                        if (!c.ownRect.valid()) continue;
                        const bool first = std::none_of(static_cast<const lmap::Category*>(mg.categories.data()), static_cast<const lmap::Category*>(&c), [&](const lmap::Category& o) {
                            return o.ownRect.x == c.ownRect.x && o.ownRect.y == c.ownRect.y && o.ownRect.valid(); });
                        if (!first) continue;
                        lmap::PinSprites::drawBody(d2dCtx.Get(), brush.Get(), icons.ownAtlas(), &c, x, y, radius, 1.0f, 1.0f, 1.0f, true);
                        x += radius * 2.0f + 10.0f;
                        if (x > 1880.0f) { x = 30.0f; y += radius * 2.0f + 12.0f; }
                    }
                    y += radius * 2.0f + 22.0f;
                }
                d2dCtx->EndDraw();
                saveShot(d2dCtx.Get(), rt.Get(), "arcade-sizes");
            }
        }

        d2dCtx->SetTarget(rt.Get());
        std::printf("[PASS] Pin sprites match the direct drawing (mean diff %.2f)\n", meanDiff);
    }

    // Test every language across all 3 tabs, including the language and sync delay buttons.
    st.menuOpen = true;
    st.pinnedMarker = {lmap::MapSource::Gamersky, 0};
    st.settingsOpen = {false, false, false, false, true};  // the delay is in the last section
    bool foundSyncMinus = false, foundSyncPlus = false, foundLangBtn = false;
    for (const char* lang : {"zh", "en", "fr", "ru", "es"}) {  // es: no file, English shown
        st.cfg.uiLanguage = lang;
        st.texts.load(assetsDir / "data" / "lang", lang);
        for (int t = 0; t < 3; ++t) {
            st.activeTab = static_cast<lmap::MenuTab>(t);
            ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f);
            CHECK(!st.buttons.empty());
            for (const auto& b : st.buttons) {
                if (b.id == lmap::BTN_LANG_TOGGLE) foundLangBtn = true;
                if (t == 2 && b.id == lmap::SET_SYNC_DELAY_MINUS) foundSyncMinus = true;
                if (t == 2 && b.id == lmap::SET_SYNC_DELAY_PLUS) foundSyncPlus = true;
            }
        }
    }
    CHECK(foundSyncMinus && foundSyncPlus && foundLangBtn);

    {
        // Own presets in the menu, with real clicks and keys (files in the temporary folder)
        const auto tmpDir = std::filesystem::temp_directory_path() / "leonidanativemap_menu_test";
        std::filesystem::remove_all(tmpDir);
        std::filesystem::create_directories(tmpDir);
        const auto oldFilters = st.data.filtersPath, oldPresets = st.data.presetsPath, oldIni = st.iniPath;
        st.data.filtersPath = tmpDir / "filters.txt";
        st.data.presetsPath = tmpDir / "presets.txt";
        st.iniPath = tmpDir / "test.ini";
        auto& mg = st.data.mapgenie;
        lmap::SharedBridge bridge;
        lmap::InputController input;
        bool menuClosed = false;
        input.setCallbacks([&](bool open) { menuClosed = !open; });
        auto draw = [&] { ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f); };
        auto rectOf = [&](int id, D2D1_RECT_F& r) {
            for (const auto& b : st.buttons) if (b.id == id) { r = b.rect; return true; }
            return false;
        };
        auto shown = [&](int id) { D2D1_RECT_F r{}; draw(); return rectOf(id, r); };
        auto hover = [&](int id) {
            D2D1_RECT_F r{};
            draw();
            if (!rectOf(id, r)) return false;
            input.onMouseMove(st, (r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f);
            draw();
            return true;
        };
        auto click = [&](int id) {
            D2D1_RECT_F r{};
            if (!hover(id) || !rectOf(id, r)) return false;
            input.onLButtonDown(st, bridge, tel, (r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f);
            draw();
            return true;
        };
        // As Windows sends them: the key, then its character
        auto type = [&](const wchar_t* text) {
            for (const wchar_t* c = text; *c; ++c) { input.onKeyDown(st, bridge, tel, towupper(*c)); input.onChar(st, *c); }
        };
        const int P0 = lmap::BTN_USER_PRESET_0, D0 = lmap::BTN_USER_PRESET_DEL_0;

        st.pinnedMarker = {};
        st.activeTab = lmap::MenuTab::Filters;
        mg.setAllCategories(false);
        mg.categories[0].enabled = true;
        CHECK(shown(lmap::BTN_USER_PRESET_ADD) && !shown(P0));
        CHECK(click(lmap::BTN_USER_PRESET_ADD) && st.presetNaming && st.typingText());
        type(L"Banana");  // N is the menu key: it must be typed, not close the menu
        CHECK(!menuClosed && st.presetName == L"Banana");
        input.onKeyDown(st, bridge, tel, VK_BACK);
        CHECK(st.presetName == L"Banan");
        input.onKeyDown(st, bridge, tel, VK_RETURN);
        CHECK(!st.presetNaming && st.data.presets.size() == 1 && st.data.presets[0].name == L"Banan");
        CHECK(std::filesystem::exists(st.data.presetsPath));

        CHECK(click(lmap::BTN_PRESET_ALL) && mg.categories[1].enabled);
        CHECK(click(P0) && mg.categories[0].enabled && !mg.categories[1].enabled && st.data.presetShown(0));
        {
            // The preset applied is also the selection found at the next start
            mg.setAllCategories(true);
            CHECK(st.data.loadFilters(st.data.filtersPath) && st.data.presetShown(0));
        }

        // Escape leaves the naming, not the menu; an empty name saves nothing
        CHECK(click(lmap::BTN_USER_PRESET_ADD));
        input.onKeyDown(st, bridge, tel, VK_RETURN);
        CHECK(st.data.presets.size() == 1 && st.presetNaming);
        input.onKeyDown(st, bridge, tel, VK_ESCAPE);
        CHECK(!st.presetNaming && !menuClosed && st.data.presets.size() == 1);

        // Deleting takes two clicks, and another click gives up
        CHECK(hover(P0) && click(D0) && st.data.presets.size() == 1 && st.presetDeleteArmed == 0);
        CHECK(click(lmap::BTN_PRESET_NONE) && st.presetDeleteArmed < 0 && st.data.presets.size() == 1);
        CHECK(hover(P0) && click(D0) && click(D0) && st.data.presets.empty());

        // A full list stays inside the menu, above a usable list of categories
        for (size_t i = 0; i < lmap::MapDataStore::kMaxPresets; ++i) st.data.storePreset(std::to_wstring(i) + L" A rather long preset name");
        CHECK(st.data.presets[0].name.size() <= lmap::MapDataStore::kMaxPresetName);
        CHECK(shown(P0 + static_cast<int>(lmap::MapDataStore::kMaxPresets) - 1) && shown(lmap::BTN_USER_PRESET_ADD));
        for (const auto& b : st.buttons) {
            if (b.id < lmap::BTN_USER_PRESET_ADD) continue;
            CHECK(b.rect.left >= st.menuRect.left && b.rect.right <= st.menuRect.right && b.rect.bottom <= st.menuRect.bottom);
        }
        CHECK(st.listRect.bottom - st.listRect.top > 300.0f);

        st.data.presets.clear();
        st.data.filtersPath = oldFilters;
        st.data.presetsPath = oldPresets;
        st.iniPath = oldIni;
        mg.applyPresetCoreCollectibles();
        st.data.gamersky.applyPresetCoreCollectibles();
        std::filesystem::remove_all(tmpDir);
        std::printf("[PASS] Own filter presets in the menu: name typed, applied, deleted in two clicks\n");
    }

    {
        // The setup guide, with real clicks and keys (files in the temporary folder)
        auto& mg = st.data.mapgenie;
        const auto tmpDir = std::filesystem::temp_directory_path() / "leonidanativemap_guide_test";
        std::filesystem::remove_all(tmpDir);
        std::filesystem::create_directories(tmpDir);
        const auto oldFilters = st.data.filtersPath, oldIni = st.iniPath;
        const lmap::Config oldCfg = st.cfg;
        const auto oldBase = st.baseDir;
        st.baseDir = assetsDir;
        st.data.filtersPath = tmpDir / "filters.txt";
        st.iniPath = tmpDir / "test.ini";
        lmap::SharedBridge bridge;
        lmap::InputController input;
        int closed = 0;
        input.setCallbacks([&](bool open) { if (!open) ++closed; });
        auto draw = [&] { ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f); };
        auto click = [&](int id) {
            draw();
            for (const auto& b : st.buttons) {
                if (b.id != id) continue;
                input.onLButtonDown(st, bridge, tel, (b.rect.left + b.rect.right) * 0.5f, (b.rect.top + b.rect.bottom) * 0.5f);
                draw();
                return true;
            }
            return false;
        };
        const int C0 = lmap::BTN_SETUP_CHOICE_0;
        auto page = [&] { return static_cast<lmap::SetupStep>(st.setupStep); };
        using Step = lmap::SetupStep;

        st.menuOpen = true;
        st.pinnedMarker = {};
        st.cfg.collectSound = false;  // no chime during the tests
        st.cfg.setupDone = false;
        st.cfg.updateCheck = -1;
        st.cfg.minimapBlips = 0;
        st.cfg.autoSync = false;
        lmap::startSetup(st, false);
        CHECK(st.setupLanguages.size() >= 4 && !click(lmap::BTN_SETUP_BACK) && !click(lmap::BTN_TAB_FILTERS));
        for (size_t i = 0; i < st.setupLanguages.size(); ++i) {
            if (st.setupLanguages[i].first == "fr") CHECK(click(C0 + static_cast<int>(i)));
        }
        CHECK(st.cfg.uiLanguage == "fr" && st.texts.code() == "fr");
        input.onLButtonDown(st, bridge, tel, 5.0f, 5.0f);  // a click beside it does not close it
        CHECK(closed == 0 && st.setupOpen);

        CHECK(click(lmap::BTN_SETUP_NEXT) && page() == Step::Markers);
        CHECK(lmap::setupChoices(st).size() == 3);  // nothing to keep on a new installation
        CHECK(lmap::setupPageCount(st) == 8 && lmap::setupPageIndex(st) == 1);
        CHECK(click(C0 + 1) && st.data.mapgenie.categories.front().enabled && std::filesystem::exists(st.data.filtersPath));
        bool every = true;
        for (const auto& c : st.data.mapgenie.categories) every = every && c.enabled;
        CHECK(every && click(C0));
        every = true;
        for (const auto& c : st.data.mapgenie.categories) every = every && c.enabled;
        CHECK(!every);

        input.onKeyDown(st, bridge, tel, VK_RETURN);
        CHECK(page() == Step::Style && lmap::setupPageIndex(st) == 2);  // no Filter page unless wanted
        CHECK(lmap::setupChoices(st).size() == 3 && lmap::setupChoices(st)[0].active);
        CHECK(click(C0 + 2) && st.cfg.iconStyle == 2);
        input.onKeyDown(st, bridge, tel, VK_UP);
        CHECK(st.cfg.iconStyle == 1);
        {
            lmap::Config kept;
            CHECK(kept.load(st.iniPath) && kept.iconStyle == 1);
        }
        CHECK(icons.ownAtlas() == icons.art(lmap::MapSource::MapGenie, &st.data.mapgenie.categories[st.data.mapgenie.catIdToIndex.at(29120)]).atlas);
        st.cfg.iconStyle = 0;
        input.onKeyDown(st, bridge, tel, VK_LEFT);
        CHECK(page() == Step::Markers);
        {
            // The first filter: nothing shown at first, families ticked, a name, kept as a preset
            const auto oldPresets = st.data.presetsPath;
            const auto hadPresets = st.data.presets;
            st.data.presets.clear();
            st.data.presetsPath = tmpDir / "presets.txt";
            CHECK(click(C0 + lmap::kMarkersCreate) && lmap::setupPageCount(st) == 9);
            CHECK(click(lmap::BTN_SETUP_NEXT) && page() == Step::Filter);
            CHECK(lmap::setupChoices(st).size() == st.data.mapgenie.groups.size() && !lmap::anyFamilyShown(st));
            CHECK(st.setupFilterName == L"Mon filtre");
            CHECK(click(lmap::BTN_SETUP_NEXT) && page() == Step::Filter && st.data.presets.empty());  // nothing ticked
            CHECK(click(C0 + 1) && click(C0 + 3) && click(C0 + 3) && click(C0 + 5));
            const auto& groups = st.data.mapgenie.groups;
            for (size_t g = 0; g < groups.size(); ++g) {
                for (int ci : groups[g].categoryIndices) CHECK(st.data.mapgenie.categories[ci].enabled == (g == 1 || g == 5));
            }
            CHECK(click(lmap::BTN_SETUP_NAME) && st.typingText());
            for (int i = 0; i < 30; ++i) input.onKeyDown(st, bridge, tel, VK_BACK);
            for (const wchar_t* c = L"Banane N"; *c; ++c) { input.onKeyDown(st, bridge, tel, towupper(*c)); input.onChar(st, *c); }
            CHECK(st.setupFilterName == L"Banane N" && st.setupOpen);  // N typed, the guide not closed
            input.onKeyDown(st, bridge, tel, VK_RETURN);
            CHECK(!st.setupNaming && page() == Step::Filter);
            input.onKeyDown(st, bridge, tel, VK_RETURN);
            CHECK(page() == Step::Style && st.data.presets.size() == 1 && st.data.presets[0].name == L"Banane N");
            CHECK(st.data.presetShown(0) && std::filesystem::exists(st.data.presetsPath));
            input.onKeyDown(st, bridge, tel, VK_LEFT);
            CHECK(page() == Step::Filter);  // back on it, then forward: replaced, not doubled
            input.onKeyDown(st, bridge, tel, VK_RIGHT);
            CHECK(st.data.presets.size() == 1);

            // The name offered does not take the one of an existing filter
            st.data.presets[0].name = L"Mon filtre";
            CHECK(lmap::freeFilterName(st) == L"Mon filtre 2");

            // Left without ticking anything: the filters of before come back
            mg.applyPresetCoreCollectibles();
            const auto before = lmap::shownInAll(st);
            const lmap::Config saved = st.cfg;
            lmap::startSetup(st, false);
            st.setupStep = static_cast<int>(Step::Markers);
            CHECK(click(C0 + lmap::kMarkersCreate) && !lmap::anyFamilyShown(st));
            lmap::finishSetup(st);
            CHECK(lmap::shownInAll(st) == before);
            st.cfg = saved;

            st.data.presets = hadPresets;
            st.data.presetsPath = oldPresets;
            st.cfg.setupDone = false;
            lmap::startSetup(st, false);
            st.setupStep = static_cast<int>(Step::Minimap);
        }
        input.onKeyDown(st, bridge, tel, VK_DOWN);
        CHECK(st.cfg.minimapBlips == 5);
        input.onKeyDown(st, bridge, tel, VK_UP);
        input.onKeyDown(st, bridge, tel, VK_UP);
        CHECK(st.cfg.minimapBlips == 0 && click(C0 + 2) && st.cfg.minimapBlips == 10);
        CHECK(click(lmap::BTN_SETUP_NEXT) && page() == Step::Sync && click(C0) && st.cfg.autoSync);
        CHECK(click(lmap::BTN_SETUP_BACK) && page() == Step::Minimap && st.cfg.minimapBlips == 10);
        CHECK(click(lmap::BTN_SETUP_NEXT) && click(lmap::BTN_SETUP_NEXT) && page() == Step::Sound);
        CHECK(click(lmap::BTN_SETUP_NEXT) && page() == Step::Updates);
        for (const auto& c : lmap::setupChoices(st)) CHECK(!c.active);  // the player answers, nothing ticked for them
        CHECK(click(C0) && st.cfg.updateCheck == 1);
        CHECK(click(lmap::BTN_SETUP_NEXT) && page() == Step::Keys && st.setupOpen && !st.cfg.setupDone);
        CHECK(click(lmap::BTN_SETUP_NEXT) && !st.setupOpen && st.cfg.setupDone && closed == 1);
        {
            lmap::Config kept;
            CHECK(kept.load(st.iniPath) && kept.setupDone && kept.updateCheck == 1 && kept.minimapBlips == 10 && kept.autoSync);
        }

        // Closed half-way without an answer: no update check, and not asked again
        st.cfg.setupDone = false;
        st.cfg.updateCheck = -1;
        lmap::startSetup(st, false);
        input.onKeyDown(st, bridge, tel, VK_ESCAPE);
        CHECK(!st.setupOpen && st.cfg.setupDone && st.cfg.updateCheck == 0 && closed == 2);

        // An older installation: the one question, then the menu itself; the filters are not touched
        st.cfg.updateCheck = -1;
        lmap::startSetup(st, true);
        CHECK(page() == Step::Updates && !click(lmap::BTN_SETUP_BACK) && click(C0 + 1));
        CHECK(click(lmap::BTN_SETUP_NEXT) && !st.setupOpen && st.cfg.updateCheck == 0 && closed == 2);
        CHECK(click(lmap::BTN_TAB_FILTERS));
        lmap::startSetup(st, false);
        st.setupStep = static_cast<int>(Step::Markers);
        CHECK(lmap::setupChoices(st).size() == 4 && lmap::setupChoices(st)[3].active);

        // Every page in every language: inside its card, on small and large views
        st.newerVersion = L"1.18";
        st.setupMarkers = lmap::kMarkersCreate;
        st.setupFilterName = L"Mon filtre";
        st.toastTimer = 0.0;
        for (const char* lang : {"en", "fr", "ru", "zh"}) {
            st.setLanguage(lang);
            for (int i = 0; i < static_cast<int>(Step::Count); ++i) {
                st.setupStep = i;
                for (const float viewH : {720.0f, 1080.0f}) {
                    st.cfg.source = viewH < 800.0f ? lmap::MapSource::Both : lmap::MapSource::MapGenie;  // both: most families
                    ui.render(d2dCtx.Get(), st, icons, tel, viewH * 16.0f / 9.0f, viewH);
                    size_t choices = 0;
                    for (const auto& b : st.buttons) {
                        CHECK(b.rect.left >= st.menuRect.left && b.rect.right <= st.menuRect.right &&
                              b.rect.top >= st.menuRect.top && b.rect.bottom <= st.menuRect.bottom);
                        if (b.id >= C0 && b.id <= lmap::BTN_SETUP_CHOICE_LAST) ++choices;
                    }
                    CHECK(choices == lmap::setupChoices(st).size());
                }
                saveShot(d2dCtx.Get(), rt.Get(), std::string("guide-") + lang + "-" + std::to_string(i + 1));
            }
        }
        st.setupOpen = false;

        // The 100% tab: the figures of a real game, a line clicked, the player's filters back untouched
        {
            const auto& lines = lmap::progressLines();
            int weights = 0;
            for (const auto& l : lines) {
                weights += l.weight;
                for (int cid : l.categories) CHECK(st.data.mapgenie.catIdToIndex.count(cid) == 1);
            }
            CHECK(weights == 100);
            const float real[] = {52.47f, 72.27f, 38.461540f, 9.090909f, 0.0f, 5.882353f, 14.0f, 63.66f, 22.16f, 1.44f, 0.0f, 55.145f,
                                  100.0f, 0.0f, 11.0f, 24.242424f, 73.333336f, 13.333333f, 18.0f, 0.0f, 11.428571f, 3.3333333f, 10.0f, 0.0f,
                                  50.0f, 0.0f, 0.0f, 2.2222223f, 2.3809524f, 2.6666667f, 20.0f, 0.0f, 92.5f, 92.0f, 30.0f};
            static_assert(std::size(real) == lmap::kProgressLines);
            double sum = 0.0;
            for (size_t i = 0; i < lines.size(); ++i) {
                st.gameProgress.share[i] = real[i];
                sum += lines[i].weight * real[i] / 100.0;
            }
            CHECK(std::fabs(sum - 40.717) < 0.002);  // the total the game gave with these lines
            auto line = [&](const char* key) {
                for (int i = 0; i < static_cast<int>(lines.size()); ++i) if (std::string(lines[i].textKey) == key) return i;
                return -1;
            };
            CHECK(lmap::progressCount(lines[line("progress.tasks")], 72.27f) == 73);
            CHECK(lmap::progressCount(lines[line("progress.underwater")], 24.242424f) == 8);
            CHECK(lmap::progressCount(lines[line("progress.drugs")], 63.66f) == 63660);
            CHECK(lmap::progressCount(lines[0], -1.0f) == -1);
            CHECK(lmap::checkedShare(true, std::nanf("")) < 0.0f && lmap::checkedShare(false, 5.0f) < 0.0f &&
                  lmap::checkedShare(true, 1e9f) < 0.0f && lmap::checkedShare(true, 100.2f) == 100.0f);
            CHECK(lmap::groupShare(lmap::GameProgress{}, 1) < 0.0f);
            CHECK(std::fabs(lmap::groupShare(st.gameProgress, 2) - 71.5f) < 0.01f);
            CHECK(lmap::groupedNumber(250000, true) == L"250,000" && lmap::groupedNumber(999, true) == L"999" &&
                  lmap::groupedNumber(1000, false) == L"1\x202F" L"000");

            st.cfg.source = lmap::MapSource::MapGenie;
            st.data.mapgenie.applyPresetCoreCollectibles();
            const auto mine = lmap::shownInAll(st);
            st.saveFilters();
            auto fileText = [&] {
                std::ifstream in(st.data.filtersPath, std::ios::binary);
                return std::string(std::istreambuf_iterator<char>(in), {});
            };
            const std::string written = fileText();
            CHECK(!written.empty() && click(lmap::BTN_TAB_PROGRESS) && st.activeTab == lmap::MenuTab::Progress);
            draw();
            CHECK(st.menuRows.size() == lines.size() + lmap::kProgressGroups);
            auto clickLine = [&](const char* key) {
                for (size_t i = 0; i < st.menuRows.size(); ++i) {
                    if (st.menuRows[i].kind != lmap::MenuListRow::Kind::ProgressItem || st.menuRows[i].progressIdx != line(key)) continue;
                    st.listScroll = std::clamp(static_cast<float>(i) * 31.0f - 60.0f, 0.0f, st.listMaxScroll);
                    draw();
                    const float y = st.listRect.top + static_cast<float>(i) * 31.0f - st.listScroll + 12.0f;
                    input.onLButtonDown(st, bridge, tel, st.listRect.left + 60.0f, y);
                    input.onLButtonUp(st);
                    draw();
                    return true;
                }
                return false;
            };
            auto shownOnly = [&](const char* key) {
                for (const auto& c : st.data.gamersky.categories) if (c.enabled) return false;
                const auto& ids = lines[line(key)].categories;
                for (const auto& c : st.data.mapgenie.categories) {
                    if (c.enabled != (std::find(ids.begin(), ids.end(), c.id) != ids.end())) return false;
                }
                return true;
            };
            const bool hide = st.cfg.hideCollected;
            st.cfg.hideCollected = false;
            CHECK(clickLine("progress.flamingos"));
            CHECK(st.progressFocus == line("progress.flamingos") && shownOnly("progress.flamingos") && st.hidingCollected());
            st.saveFilters();
            CHECK(fileText() == written);  // the player's filters stay as they were on the disk
            CHECK(clickLine("progress.stunts"));
            CHECK(shownOnly("progress.stunts"));
            CHECK(clickLine("progress.animals"));  // nothing on the map: the line before stays
            CHECK(shownOnly("progress.stunts"));
            CHECK(clickLine("progress.stunts"));
            CHECK(st.progressFocus < 0 && lmap::shownInAll(st) == mine && !st.hidingCollected());
            CHECK(clickLine("progress.hoops"));
            CHECK(click(lmap::BTN_TAB_FILTERS) && st.progressFocus < 0 && lmap::shownInAll(st) == mine);
            CHECK(click(lmap::BTN_TAB_PROGRESS));
            CHECK(clickLine("progress.hoops"));
            lmap::startSetup(st, false);
            CHECK(st.progressFocus < 0 && lmap::shownInAll(st) == mine);
            lmap::finishSetup(st);
            st.cfg.source = lmap::MapSource::Gamersky;
            CHECK(!st.startProgressFocus(line("progress.hoops")) && lmap::shownInAll(st) == mine);
            st.cfg.source = lmap::MapSource::MapGenie;
            st.cfg.hideCollected = hide;

            st.activeTab = lmap::MenuTab::Progress;
            for (const char* lang : {"en", "fr", "ru"}) {
                st.setLanguage(lang);
                st.toastTimer = 0.0;
                st.gameProgress.total = -1.0f;
                st.listScroll = 0.0f;
                draw();
                st.gameProgress.total = 40.717f;
                draw();
                saveShot(d2dCtx.Get(), rt.Get(), std::string("onglet-") + lang + "-1");
                st.listScroll = 1e6f;
                draw();
                saveShot(d2dCtx.Get(), rt.Get(), std::string("onglet-") + lang + "-2");
            }
            st.setLanguage("fr");

            // The 100% filter: the categories of the unfinished lines, saved as any other filter
            {
                auto cat = [&](int cid) -> const lmap::Category& {
                    return st.data.mapgenie.categories[st.data.mapgenie.catIdToIndex.at(cid)];
                };
                CHECK(click(lmap::BTN_TAB_FILTERS) && !st.progressFilterShown());
                CHECK(click(lmap::BTN_PRESET_PROGRESS) && st.progressFilterShown());
                CHECK(cat(29182).enabled && cat(29019).enabled && cat(29167).enabled);
                CHECK(!cat(29149).enabled);                       // Kenton: 5 of 5 in this game
                CHECK(!cat(29036).enabled && !cat(29021).enabled);  // bus stops, ATMs: not in the checklist
                CHECK(fileText() != written);
                for (const char* lang : {"en", "ru", "fr"}) {
                    st.setLanguage(lang);
                    st.toastTimer = 0.0;
                    draw();
                    saveShot(d2dCtx.Get(), rt.Get(), std::string("filtre-100-") + lang);
                }
                const auto kept = st.gameProgress;
                st.gameProgress = {};  // nothing known yet: every line of the checklist
                CHECK(click(lmap::BTN_PRESET_PROGRESS) && cat(29149).enabled);
                st.gameProgress = kept;
                const auto shown = lmap::shownInAll(st);
                st.cfg.source = lmap::MapSource::Gamersky;
                CHECK(click(lmap::BTN_PRESET_PROGRESS) && lmap::shownInAll(st) == shown && !st.progressFilterShown());
                st.cfg.source = lmap::MapSource::MapGenie;
                CHECK(click(lmap::BTN_TAB_PROGRESS));
            }
            CHECK(clickLine("progress.flamingos"));
            saveShot(d2dCtx.Get(), rt.Get(), "onglet-fr-choisi");
            CHECK(clickLine("progress.flamingos"));
            st.toastTimer = 0.0;
            st.gameProgress = {};
            std::printf("[PASS] 100%% tab: figures, one line shown alone, the player's filters back untouched\n");
        }

        st.setLanguage("fr");
        st.activeTab = lmap::MenuTab::Settings;
        draw();
        bool updateButton = false;
        for (const auto& b : st.buttons) updateButton = updateButton || b.id == lmap::BTN_OPEN_RELEASE_PAGE;
        CHECK(updateButton);
        saveShot(d2dCtx.Get(), rt.Get(), "menu-fr-mise-a-jour");
        st.newerVersion.clear();
        draw();
        for (const auto& b : st.buttons) CHECK(b.id != lmap::BTN_OPEN_RELEASE_PAGE);

        st.cfg = oldCfg;
        st.baseDir = oldBase;
        st.data.filtersPath = oldFilters;
        st.iniPath = oldIni;
        st.data.mapgenie.applyPresetCoreCollectibles();
        st.data.gamersky.applyPresetCoreCollectibles();
        std::filesystem::remove_all(tmpDir);
        std::printf("[PASS] Setup guide: every page answered, closed, reopened, drawn in four languages\n");
    }

    {
        // The key that closes the menu is still held at the next look: not a new press
        lmap::KeyPress key;
        CHECK(!key.pressed(false) && key.pressed(true) && !key.pressed(true));
        key.ignoreHeld();  // the menu was open
        CHECK(!key.pressed(true) && !key.pressed(true) && !key.pressed(false) && key.pressed(true));
        key.ignoreHeld();
        CHECK(!key.pressed(false) && key.pressed(true));  // released before the menu closed
        CHECK(!lmap::repeatsWhileHeld('N') && !lmap::repeatsWhileHeld(VK_ESCAPE) && lmap::repeatsWhileHeld(VK_BACK));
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
        CHECK(keys.quickSourceKey == VK_TAB);
        CHECK(lmap::keysSharedWithTrueKeys(keys) == "N, C, TAB");
        keys.menuKeyName = "F9";
        keys.quickCollectKeyName = "k";
        keys.quickSourceKeyName = "none";
        keys.trueKeysTold = true;
        keys.parseKeys();
        CHECK(keys.quickSourceKey == 0 && lmap::keysSharedWithTrueKeys(keys).empty());
        CHECK(keys.save(tmpIni));
        lmap::Config back;
        CHECK(back.load(tmpIni) && back.quickSourceKey == 0 && back.menuKey == VK_F9 && back.trueKeysTold);
        // G on the map is free in TrueKeys; opening the menu is for everywhere, the horn included
        lmap::Config g;
        g.menuKeyName = "G";
        g.quickCollectKeyName = "K";
        g.quickSourceKeyName = "J";
        g.parseKeys();
        CHECK(lmap::keysSharedWithTrueKeys(g) == "G");
        std::printf("[PASS] TrueKeys: found, shared keys named, source key set in the .ini\n");
    }

    {
        // A pinned card can always be left (#7): it used to stay for good once the menu was closed
        const auto oldMap = st.nativeMap;
        const bool oldHover = st.cfg.showDetailOnHover;
        lmap::SharedBridge bridge;
        lmap::InputController input;
        int closed = 0;
        input.setCallbacks([&](bool open) { if (!open) { ++closed; st.menuOpen = false; } });
        const lmap::MarkerRef pinned{lmap::MapSource::MapGenie, 5}, other{lmap::MapSource::MapGenie, 3};
        st.setupOpen = false;
        st.buttons.clear();
        st.menuRect = st.listRect = st.trackerRect = st.detailRect = {};
        st.nativeMap.active = true;
        st.cfg.showDetailOnHover = true;
        st.visiblePins = {{pinned, 600.0f, 400.0f, false, 20.0f}, {other, 900.0f, 400.0f, false, 20.0f}};
        st.hoveredMarker = {};
        st.pinnedMarker = {};
        st.menuOpen = true;

        input.onLButtonDown(st, bridge, tel, 600.0f, 400.0f);
        CHECK(st.pinnedMarker == pinned && closed == 0);
        input.onMouseMove(st, 900.0f, 400.0f);  // menu open: the mouse may cross pins on its way to the card
        CHECK(st.hoveredMarker == other && st.activeDetailMarker() == pinned);

        st.menuOpen = false;  // menu closed: the pin under the mouse, then the pinned one again
        CHECK(st.activeDetailMarker() == other);
        st.cfg.showDetailOnHover = false;
        CHECK(st.activeDetailMarker() == pinned);
        st.cfg.showDetailOnHover = true;
        st.hoveredMarker = {};
        CHECK(st.activeDetailMarker() == pinned);

        st.menuOpen = true;
        st.detailScroll = 44.0f;
        input.onLButtonDown(st, bridge, tel, 1200.0f, 800.0f);  // empty map: unpinned first, menu closed next
        CHECK(!st.pinnedMarker.valid() && closed == 0 && st.menuOpen && st.detailScroll == 0.0f);
        input.onLButtonDown(st, bridge, tel, 1200.0f, 800.0f);
        CHECK(closed == 1);

        st.nativeMap.active = false;  // no map behind the menu: a pin found by search is kept for later
        st.menuOpen = true;
        st.pinnedMarker = pinned;
        input.onLButtonDown(st, bridge, tel, 1200.0f, 800.0f);
        CHECK(closed == 2 && st.pinnedMarker == pinned);

        st.pinnedMarker = {};
        st.hoveredMarker = {};
        st.visiblePins.clear();
        st.menuOpen = false;
        st.cfg.showDetailOnHover = oldHover;
        st.nativeMap = oldMap;
        std::printf("[PASS] Pinned card: left by a click on the empty map, or by hovering with the menu closed\n");
    }

    {
        // A still map is drawn once; whatever changes the picture has it drawn again at once
        const lmap::Config oldCfg = st.cfg;
        const auto oldMap = st.nativeMap;
        const auto oldTel = tel;
        st.menuOpen = false;
        st.pinnedMarker = {};
        st.hoveredMarker = {};
        st.toastTimer = 0.0;
        st.detailScroll = 0.0f;
        st.nativeMap.active = true;
        lmap::RedrawGate gate;
        double now = 100.0;
        auto ask = [&] { now += 0.001; return gate.needed(now, st, tel, 1920, 1080); };
        CHECK(ask() && !ask() && !ask());
        auto& cat = st.data.mapgenie.categories[0];
        const std::pair<const char*, std::function<void()>> changes[] = {
            {"camera", [&] { st.nativeMap.fullComposite.c[3][0] += 0.01f; }},
            {"hover", [&] { st.hoveredMarker = {lmap::MapSource::MapGenie, 3}; }},
            {"hover off", [&] { st.hoveredMarker = {}; }},
            {"card scrolled", [&] { st.detailScroll = 44.0f; }},
            {"marker ticked", [&] { ++cat.collectedCount; }},
            {"marker unticked", [&] { --cat.collectedCount; }},
            {"markers hidden", [&] { st.cfg.overlayEnabled = !st.cfg.overlayEnabled; }},
            {"source", [&] { st.cfg.source = lmap::MapSource::Both; }},
            {"collected hidden", [&] { st.cfg.hideCollected = !st.cfg.hideCollected; }},
            {"sync delay", [&] { st.cfg.autoSync = false; st.cfg.syncDelayMs += 5; }},
            {"language", [&] { st.cfg.uiLanguage = "xx"; }},
            {"icon size", [&] { st.cfg.iconScale = 1.5f; }},
            {"interface size", [&] { st.cfg.uiScale = 1.3f; }},
            {"icon style", [&] { st.cfg.iconStyle = 2; }},
            {"player", [&] { tel.wx += 1.0; }},
            {"fade", [&] { tel.screenFadedOut = !tel.screenFadedOut; }},
            {"interior", [&] { st.nativeMap.inInterior = !st.nativeMap.inInterior; }},
            {"centre", [&] { st.nativeMap.camCenterX += 1.0f; }},
            {"zoom", [&] { st.nativeMap.camZoom += 0.1f; }},
        };
        for (const auto& [what, change] : changes) {
            change();
            const bool first = ask(), second = ask();
            if (!first || second) std::fprintf(stderr, "redraw: %s\n", what);
            CHECK(first && !second);
        }
        now += 0.9 * lmap::RedrawGate::kSafetySec;  // still the same picture: nothing drawn
        CHECK(!ask() && !ask());
        now += 0.2 * lmap::RedrawGate::kSafetySec;  // the safety net
        CHECK(ask() && !ask());
        CHECK(gate.needed(now, st, tel, 1280, 720));
        ask();
        gate.reset();
        CHECK(ask() && !ask());

        // Animated or interactive: every time, then once more when it is over
        st.toastTimer = 1.0;
        CHECK(ask() && ask());
        st.toastTimer = 0.0;
        CHECK(ask() && !ask());
        st.pinnedMarker = {lmap::MapSource::MapGenie, 5};
        CHECK(ask() && ask());
        st.pinnedMarker = {};
        CHECK(ask() && !ask());
        st.menuOpen = true;
        CHECK(ask() && ask());
        st.menuOpen = false;
        CHECK(ask() && !ask());
        st.nativeMap.active = false;  // the list of what is near, while playing
        CHECK(ask() && ask());

        st.cfg = oldCfg;
        st.nativeMap = oldMap;
        tel = oldTel;
        std::printf("[PASS] Still map: drawn once, and again at any change\n");
    }

    {
        // Keys chosen in the settings, with real clicks and keys
        using namespace lmap;
        for (UINT vk = 1; vk < 0xFF; ++vk) CHECK(Config::parseKeyName(Config::keyName(vk), 0) == vk);
        CHECK(Config::keyLabel("F9") == L"F9" && Config::keyLabel("none") == L"\x2013" && !Config::keyLabel("0xDE").empty());
        const auto tmpDir = std::filesystem::temp_directory_path() / "leonidanativemap_keys_test";
        std::filesystem::remove_all(tmpDir);
        std::filesystem::create_directories(tmpDir);
        const auto oldIni = st.iniPath, oldBase = st.baseDir, oldProgress = st.data.progressPath;
        const Config oldCfg = st.cfg;
        const auto oldMap = st.nativeMap;
        st.baseDir = assetsDir;
        st.iniPath = tmpDir / "test.ini";
        st.data.progressPath = tmpDir / "progress.json";
        st.cfg = Config{};
        st.cfg.gamePins = false;
        st.cfg.parseKeys();
        st.cfg.source = MapSource::MapGenie;
        st.nativeMap.active = true;
        st.menuOpen = true;
        st.setupOpen = false;
        st.hoveredMarker = st.pinnedMarker = {};
        st.activeTab = MenuTab::Settings;
        SharedBridge bridge;
        InputController input;
        input.setCallbacks([&](bool open) { st.menuOpen = open; st.leavePresetEditing(); });
        auto draw = [&] { ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f); };
        auto key = [&](UINT vk) { input.onKeyDown(st, bridge, tel, vk); };
        auto clickRow = [&](int setting) {
            draw();
            for (size_t i = 0; i < st.menuRows.size(); ++i) {
                if (st.menuRows[i].settingId != setting) continue;
                st.listScroll = std::clamp(i * 31.0f, 0.0f, st.listMaxScroll);
                input.onLButtonDown(st, bridge, tel, st.listRect.left + 40.0f, st.listRect.top + i * 31.0f + 15.0f - st.listScroll);
                draw();
                return true;
            }
            return false;
        };
        st.settingsOpen.fill(true);
        const int menu = SET_KEY_0 + static_cast<int>(KeyAction::Menu), collect = SET_KEY_0 + static_cast<int>(KeyAction::Collect);

        CHECK(clickRow(collect) && st.keyCapture == static_cast<int>(KeyAction::Collect) && st.typingText());
        saveShot(d2dCtx.Get(), rt.Get(), "touches-choix");
        key('N');  // the menu's own: refused, and the menu stays
        CHECK(st.keyCapture >= 0 && st.menuOpen && st.cfg.quickCollectKey == 'C');
        for (UINT vk : {VK_SHIFT, VK_RETURN, VK_UP, VK_OEM_4}) key(vk);
        CHECK(st.keyCapture >= 0 && st.cfg.quickCollectKey == 'C');
        key(VK_F9);
        CHECK(st.keyCapture < 0 && st.cfg.quickCollectKey == VK_F9 && st.cfg.quickCollectKeyName == "F9");
        CHECK(st.typingText());  // the same press, coming through ViceHook, does nothing
        st.animTime += 0.5;
        CHECK(!st.typingText());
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
        CHECK(clickRow(collect) && clickRow(SET_SHOW_BANNER) && st.keyCapture < 0);
        CHECK(clickRow(SET_KEYS_RESET) && st.cfg.menuKey == 'N' && st.cfg.quickCollectKey == 'C' && st.cfg.quickSourceKeyName == "TAB");

        // The open menu uses the keys chosen
        st.animTime += 0.5;
        st.pinnedMarker = {MapSource::MapGenie, 5};
        const bool before = st.data.getMarker(st.pinnedMarker)->collectedCached;
        st.cfg.setKey(KeyAction::Collect, 'K');
        st.cfg.setKey(KeyAction::Source, 'J');
        key('C');
        key(VK_TAB);
        CHECK(st.data.getMarker(st.pinnedMarker)->collectedCached == before && st.cfg.source == MapSource::MapGenie);
        key('K');
        CHECK(st.data.getMarker(st.pinnedMarker)->collectedCached != before);
        draw();
        saveShot(d2dCtx.Get(), rt.Get(), "touches-reglages");
        key('K');
        key('J');
        CHECK(st.data.getMarker(st.pinnedMarker)->collectedCached == before && st.cfg.source == MapSource::Both);

        st.menuOpen = false;
        st.pinnedMarker = {};
        st.toastTimer = 0.0;
        st.iniPath = oldIni;
        st.baseDir = oldBase;
        st.data.progressPath = oldProgress;
        st.cfg = oldCfg;
        st.nativeMap = oldMap;
        std::filesystem::remove_all(tmpDir);
        std::printf("[PASS] Keys chosen in the settings: taken, refused, removed, saved, used by the open menu\n");
    }

    // The theme: one click at the top of the settings, icons and menus follow; the settings in sections
    {
        const auto oldCfg = st.cfg;
        const auto oldIni = st.iniPath;
        const auto oldBase = st.baseDir;
        st.baseDir = assetsDir;
        st.iniPath = std::filesystem::temp_directory_path() / "leonidanativemap_theme_test.ini";
        lmap::SharedBridge bridge;
        lmap::InputController input;
        st.menuOpen = true;
        st.setupOpen = false;
        st.nativeMap.active = true;
        st.cfg.source = lmap::MapSource::MapGenie;
        st.cfg.hideCollected = false;
        st.cfg.showMapBanner = st.cfg.showTracker = true;
        st.cfg.iconStyle = 2;
        st.data.mapgenie.applyPresetCoreCollectibles();
        st.activeTab = lmap::MenuTab::Settings;
        st.settingsOpen = {true, true, false, false, false};
        st.listScroll = 0.0f;
        auto draw = [&] { for (int i = 0; i < 40; ++i) ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f); };
        auto click = [&](float x, float y) {
            input.onLButtonDown(st, bridge, tel, x, y);
            st.mouseX = st.mouseY = 0.0f;
            draw();
        };
        auto theme = [&](int i) {
            for (const auto& b : st.buttons) {
                if (b.id != lmap::BTN_THEME_0 + i) continue;
                if (b.rect.right > st.menuRect.right || b.rect.bottom > st.listRect.top) return false;
                click((b.rect.left + b.rect.right) * 0.5f, (b.rect.top + b.rect.bottom) * 0.5f);
                return st.cfg.iconStyle == i;
            }
            return false;
        };
        auto settings = [&] {
            return std::count_if(st.menuRows.begin(), st.menuRows.end(), [](const auto& r) { return r.kind == lmap::MenuListRow::Kind::SettingItem; });
        };
        draw();
        const auto atFirst = settings();
        for (int s = 0; s < lmap::OverlayAppState::kSettingSections; ++s) {  // each title opens and closes its section
            const auto before = settings();
            for (int twice = 0; twice < 2; ++twice) {
                const auto row = std::find_if(st.menuRows.begin(), st.menuRows.end(),
                    [&](const auto& r) { return r.kind == lmap::MenuListRow::Kind::Section && r.groupIdx == s; });
                CHECK(row != st.menuRows.end());
                click(st.listRect.left + 60.0f, st.listRect.top + (row - st.menuRows.begin()) * 31.0f - st.listScroll + 15.0f);
                CHECK((settings() != before) == (twice == 0));
            }
        }
        CHECK(settings() == atFirst);
        st.settingsOpen.fill(true);
        draw();
        CHECK(settings() == 27);  // none lost

        // What is written can be read in every theme
        const auto light = [](uint32_t rgb) {
            const auto part = [](uint32_t v) { const double s = v / 255.0; return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4); };
            return 0.2126 * part((rgb >> 16) & 0xFF) + 0.7152 * part((rgb >> 8) & 0xFF) + 0.0722 * part(rgb & 0xFF);
        };
        const auto contrast = [&](uint32_t a, uint32_t b) {
            const double x = light(a), y = light(b);
            return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
        };
        for (int l = 0; l < lmap::kUiLooks; ++l) {
            const auto look = static_cast<lmap::UiLook>(l);
            const uint32_t panel = lmap::themed(look, 0x0B101C);
            for (uint32_t ink : {0xFFFFFFu, 0xE8F1FFu, 0xC8D6EAu, 0x8FA5C8u, 0x7C8CA8u, 0x7084A6u, 0x38E8FFu, 0x38D9A9u, 0xFFAA3Bu, 0xFFD166u, 0xFF5E7Eu}) {
                const double ratio = contrast(lmap::themed(look, ink), panel);
                if (ratio < 4.5) std::fprintf(stderr, "theme %d: %06X is hard to read (%.1f)\n", l, ink, ratio);
                CHECK(ratio >= 4.5);
            }
            for (const auto& c : st.data.mapgenie.categories) {
                const double ratio = contrast(lmap::inkOn(look, c.rgb), panel);
                if (ratio < 3.0) std::fprintf(stderr, "theme %d: family %06X is hard to read (%.1f)\n", l, c.rgb, ratio);
                CHECK(ratio >= 3.0);
            }
        }

        st.settingsOpen = {true, true, false, false, false};
        for (int style = 0; style < lmap::Config::kIconStyles; ++style) {
            st.activeTab = lmap::MenuTab::Settings;
            draw();
            CHECK(theme(style));
            CHECK(!st.visiblePins.empty());
            const std::string n = std::to_string(style);
            for (const std::string lang : {"fr", "en", "ru", "zh"}) {
                st.texts.load(assetsDir / "data" / "lang", lang);
                draw();
                saveShot(d2dCtx.Get(), rt.Get(), "theme-" + n + "-reglages-" + lang);
            }
            st.texts.load(assetsDir / "data" / "lang", "fr");
            st.pinnedMarker = {lmap::MapSource::MapGenie, 700};
            st.activeTab = lmap::MenuTab::Filters;
            st.showToast(L"Filtres appliqués : essai", 5.0);
            draw();
            saveShot(d2dCtx.Get(), rt.Get(), "theme-" + n + "-filtres");
            st.activeTab = lmap::MenuTab::Progress;
            draw();
            saveShot(d2dCtx.Get(), rt.Get(), "theme-" + n + "-100");
            st.toastTimer = 0.0;
            st.pinnedMarker = {};
            const auto filters = lmap::shownInAll(st);
            lmap::startSetup(st, false);
            for (int step : {1, 3, 8}) {
                st.setupStep = step;
                draw();
                saveShot(d2dCtx.Get(), rt.Get(), "theme-" + n + "-guide-" + std::to_string(step));
            }
            st.setupOpen = false;
            CHECK(lmap::shownInAll(st) == filters);
        }
        lmap::Config kept;
        CHECK(kept.load(st.iniPath) && kept.iconStyle == 2);
        std::filesystem::remove(st.iniPath);
        st.iniPath = oldIni;
        st.baseDir = oldBase;
        st.cfg = oldCfg;
        st.menuOpen = false;
        st.texts.load(assetsDir / "data" / "lang", "en");
        std::printf("[PASS] Themes: chosen in one click, kept, readable, icons and menus drawn in four languages; settings in sections\n");
    }

    // Test optional nearby gameplay HUD
    st.nativeMap.active = false;
    st.menuOpen = false;
    st.cfg.showNearbyHud = true;
    ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f);

    ui.shutdown();
    icons.shutdown();
    CoUninitialize();
    std::printf("[PASS] All Direct2D render passes succeeded (NativeMap + 3-Tab Menu + DetailCard + NearbyHUD)\n");
    return 0;
}
