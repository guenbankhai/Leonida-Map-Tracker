#include <windows.h>
#include "ui_strings.h"
#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <fstream>
#include <sstream>

namespace lmap {

#include "ui_strings_table.inc"
const size_t kUiStringCount = sizeof(kUiStrings) / sizeof(kUiStrings[0]);

namespace {

std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

// A language code as a file name may spell it: letters, digits, '-' and '_' ("pt-BR"); empty otherwise.
std::string asciiCode(const std::wstring& stem) {
    std::string code;
    for (wchar_t c : stem) {
        const bool ok = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
                        c == L'-' || c == L'_';
        if (!ok) return {};
        code.push_back(static_cast<char>(c));
    }
    return code;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

std::wstring unescape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\\' && i + 1 < s.size()) {
            if (s[i + 1] == L'n') { out.push_back(L'\n'); ++i; continue; }
            if (s[i + 1] == L'\\') { out.push_back(L'\\'); ++i; continue; }
        }
        out.push_back(s[i]);
    }
    return out;
}

}  // namespace

bool parseLanguageFile(const std::filesystem::path& path, LanguageFile& out) {
    out = LanguageFile{};
    out.code = asciiCode(path.stem().wstring());
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return false;
    std::ostringstream all;
    all << f.rdbuf();
    std::string bytes = all.str();
    if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);

    if (!bytes.empty() && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                                              static_cast<int>(bytes.size()), nullptr, 0) == 0) {
        out.problems.push_back("not UTF-8: save the file as UTF-8");  // read anyway, bad bytes replaced
    }
    std::istringstream in(bytes);
    std::string line;
    int number = 0;
    while (std::getline(in, line)) {
        ++number;
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        const size_t eq = t.find('=');
        if (eq == std::string::npos) {
            out.problems.push_back("line " + std::to_string(number) + ": no '='");
            continue;
        }
        const std::string key = trim(t.substr(0, eq));
        std::string raw = trim(t.substr(eq + 1));
        // "…" keeps the spaces at both ends of a text
        const bool quoted = raw.size() >= 2 && raw.front() == '"' && raw.back() == '"';
        if (quoted) raw = raw.substr(1, raw.size() - 2);
        if (raw.empty() && !quoted && !key.empty() && key[0] != '@') {
            // Most likely forgotten: the English stays ("" asks for an empty text on purpose)
            out.problems.push_back("line " + std::to_string(number) + ": " + key + " is empty");
            continue;
        }
        const std::wstring value = unescape(fromUtf8(raw));
        if (key.empty()) {
            out.problems.push_back("line " + std::to_string(number) + ": empty key");
            continue;
        }
        if (key == "@name") { out.name = value; continue; }
        if (key == "@locale") { out.locale = value; continue; }
        if (!out.entries.emplace(key, value).second) {
            out.problems.push_back("line " + std::to_string(number) + ": duplicate key " + key);
            out.entries[key] = value;  // the last one wins
        }
    }
    if (out.locale.empty()) out.locale = fromUtf8(out.code);
    return true;
}

std::vector<std::string> formatSpecs(const std::wstring& text) {
    std::vector<std::string> specs;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != L'%') continue;
        if (i + 1 < text.size() && text[i + 1] == L'%') { ++i; continue; }
        size_t j = i + 1;
        // flags, width, precision, length, then the conversion letter
        while (j < text.size() && std::wcschr(L"-+ #0123456789.*hlLzjt", text[j]) && text[j] != L'\0') ++j;
        if (j < text.size()) ++j;
        std::string spec;
        for (size_t k = i; k < j; ++k) spec.push_back(static_cast<char>(text[k]));
        specs.push_back(spec);
        i = j - 1;
    }
    return specs;
}

std::vector<std::string> checkLanguageFile(const LanguageFile& file, const UiStringDef* table, size_t count) {
    std::vector<std::string> errors = file.problems;
    if (file.name.empty()) errors.push_back("@name is missing");
    std::unordered_map<std::string, const wchar_t*> english;
    for (size_t i = 0; i < count; ++i) english.emplace(table[i].key, table[i].en);
    std::vector<std::string> keys;
    for (const auto& entry : file.entries) keys.push_back(entry.first);
    std::sort(keys.begin(), keys.end());
    for (const auto& key : keys) {
        auto it = english.find(key);
        if (it == english.end()) {
            errors.push_back("unknown key " + key);
        } else if (formatSpecs(file.entries.at(key)) != formatSpecs(it->second)) {
            errors.push_back(key + ": %-codes differ from the English text");
        }
    }
    return errors;
}

void Translations::load(const std::filesystem::path& langDir, const std::string& code) {
    load(langDir, code, kUiStrings, kUiStringCount);
}

void Translations::load(const std::filesystem::path& langDir, const std::string& code,
                        const UiStringDef* table, size_t count) {
    m_code = code;
    m_texts.clear();
    m_unknown.clear();
    for (size_t i = 0; i < count; ++i) m_texts[table[i].key] = table[i].en;

    LanguageFile file;
    std::error_code ec;
    m_found = !code.empty() && std::filesystem::is_regular_file(langDir / (code + ".txt"), ec) &&
              parseLanguageFile(langDir / (code + ".txt"), file);
    if (!m_found) {
        m_name = L"[" + fromUtf8(code) + L"]";
        m_locale.clear();
        return;
    }
    m_name = file.name.empty() ? L"[" + fromUtf8(code) + L"]" : file.name;
    m_locale = file.locale;
    for (auto& [key, value] : file.entries) {
        auto it = m_texts.find(key);
        if (it == m_texts.end()) continue;  // unknown key: ignored
        if (formatSpecs(value) != formatSpecs(it->second)) continue;  // broken conversions: English kept
        it->second = value;
    }
}

const wchar_t* Translations::text(const char* key) const {
    auto it = m_texts.find(key);
    if (it != m_texts.end()) return it->second.c_str();
    auto [unknown, added] = m_unknown.emplace(key, std::wstring());
    if (added) unknown->second = fromUtf8(key);
    return unknown->second.c_str();
}

std::vector<std::string> Translations::availableCodes(const std::filesystem::path& langDir) {
    std::vector<std::string> codes;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(langDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec) || it->path().extension() != L".txt") continue;
        const std::string code = asciiCode(it->path().stem().wstring());  // other names: ignored
        if (!code.empty()) codes.push_back(code);
    }
    std::sort(codes.begin(), codes.end());
    return codes;
}

std::wstring languageShortLabel(const Translations& texts) {
    if (texts.fileFound()) return texts.text("language.short");
    std::wstring code;
    for (char c : texts.code()) code.push_back(static_cast<wchar_t>(std::toupper(static_cast<unsigned char>(c))));
    return code;
}

std::string chooseLanguageFor(const std::filesystem::path& langDir, const std::wstring& windowsLanguage) {
    const std::string full = asciiCode(windowsLanguage);
    if (full.empty()) return "en";
    std::error_code ec;
    if (std::filesystem::is_regular_file(langDir / (full + ".txt"), ec)) return full;
    const std::string primary = full.substr(0, full.find('-'));
    if (std::filesystem::is_regular_file(langDir / (primary + ".txt"), ec)) return primary;
    return "en";
}

std::string chooseInitialLanguage(const std::filesystem::path& langDir) {
    // The display language of Windows (not the regional format), as version 1.4 did
    ULONG count = 0, size = 0;
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size) && size > 0) {
        std::wstring names(size, L'\0');
        if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, names.data(), &size) && count > 0) {
            return chooseLanguageFor(langDir, std::wstring(names.c_str()));  // the first one
        }
    }
    return "en";
}

}  // namespace lmap
