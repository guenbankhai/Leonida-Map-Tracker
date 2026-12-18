#pragma once
#include <cstddef>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace lmap {

// Built-in English text of each interface key: shown when no language file gives the key.
// data/lang/en.txt holds the same keys and texts, as the model translators start from.
struct UiStringDef {
    const char* key;
    const wchar_t* en;
};
extern const UiStringDef kUiStrings[];
extern const size_t kUiStringCount;

// One data/lang/<code>.txt file: UTF-8 (BOM allowed), "key = text" lines, '#' comments,
// "@name" (shown in the language menu) and "@locale" (Windows locale).
// "\n" in a text is a line break, "\\" a backslash; a text written "…" keeps its outer spaces.
struct LanguageFile {
    std::string code;
    std::wstring name;
    std::wstring locale;  // "@locale", or the code when absent
    std::unordered_map<std::string, std::wstring> entries;
    std::vector<std::string> problems;  // "line 12: no '='", "line 30: duplicate key x", "line 8: x is empty"
};

// False only when the file cannot be read; bad lines are skipped and listed in problems.
bool parseLanguageFile(const std::filesystem::path& path, LanguageFile& out);

// The printf-style conversions of a text, in order ("%%" left out): "%d of %ls" -> {"%d", "%ls"}.
std::vector<std::string> formatSpecs(const std::wstring& text);

// What a contributed file must fix: its bad lines, a missing "@name", keys the table does not
// know, %-codes that differ from the English ones. Missing keys are not errors (English shown).
// Same rules as scripts/check_translations.py.
std::vector<std::string> checkLanguageFile(const LanguageFile& file, const UiStringDef* table, size_t count);

// The interface texts of one language over the built-in English: a translated text is used only
// when its conversions match the English ones, so a broken translation never reaches swprintf.
class Translations {
public:
    void load(const std::filesystem::path& langDir, const std::string& code);
    void load(const std::filesystem::path& langDir, const std::string& code,
              const UiStringDef* table, size_t count);
    // Never null; an unknown key comes back as itself.
    const wchar_t* text(const char* key) const;
    const std::string& code() const { return m_code; }
    // "@name", or "[code]" when the language file is missing
    const std::wstring& displayName() const { return m_name; }
    const std::wstring& locale() const { return m_locale; }
    bool fileFound() const { return m_found; }
    // Codes of the *.txt files of the folder, sorted
    static std::vector<std::string> availableCodes(const std::filesystem::path& langDir);

private:
    std::string m_code;
    std::wstring m_name;
    std::wstring m_locale;
    bool m_found = false;
    std::unordered_map<std::string, std::wstring> m_texts;
    mutable std::unordered_map<std::string, std::wstring> m_unknown;
};

// The file for a Windows language name ("pt-BR", then "pt"), else "en".
std::string chooseLanguageFor(const std::filesystem::path& langDir, const std::wstring& windowsLanguage);
// Label of the language button: the file's "language.short", or the code in capitals when the
// language file is missing (so it agrees with the "[code]" shown in the settings).
std::wstring languageShortLabel(const Translations& texts);

// The teleport message, whole: the label is never cut, inside a character or elsewhere.
// format has the conversions of the English "Teleported to %s (%.0f, %.0f, Z=%.1f)".

// First run: chooseLanguageFor the Windows display language.
std::string chooseInitialLanguage(const std::filesystem::path& langDir);

}  // namespace lmap
