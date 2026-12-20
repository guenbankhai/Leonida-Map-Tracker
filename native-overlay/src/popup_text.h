#pragma once
#include <algorithm>
#include <iterator>
#include <regex>
#include <string>
#include <string_view>
#include <utility>

namespace lmap {

inline std::wstring plainPopupDescription(std::wstring_view text) {
    std::wstring plain(text);
    if (plain.find(L"**") != std::wstring::npos) {
        size_t at = 0;
        while ((at = plain.find(L"**", at)) != std::wstring::npos) plain.erase(at, 2);
    }
    if (plain.find(L"](") != std::wstring::npos) {
        static const std::wregex link(LR"(\[([^\]\r\n]+)\]\((?:[^()\r\n]|\([^()\r\n]*\))*\))");
        plain = std::regex_replace(plain, link, L"$1");
    }
    if (plain.find(L"://") != std::wstring::npos || plain.find_first_of(L"wW") != std::wstring::npos) {
        static const std::wregex url(LR"(<?(?:[a-z][a-z0-9+.-]*://|www\.)[^\s<>]+>?)", std::regex_constants::icase);
        plain = std::regex_replace(plain, url, L"");
    }
    return plain;
}

inline std::pair<std::wstring_view, std::wstring_view> splitSafeHint(std::wstring_view description) {
    constexpr std::wstring_view prefixes[] = {
        L"Safe code: ", L"The safe code changes each time.", L"Apartment safe clue: ",
        L"Code du coffre : ", L"Le code du coffre varie.", L"Indice pour le coffre de l'appartement : ",
        L"M\u00e3 k\u00e9t: ", L"M\u00e3 k\u00e9t thay \u0111\u1ed5i m\u1ed7i l\u1ea7n.",
        L"Manh m\u1ed1i v\u1ec1 k\u00e9t trong c\u0103n h\u1ed9: ",
    };
    constexpr std::wstring_view separator = L"\n\n";
    size_t hintEnd = 0;
    size_t next = 0;
    while (next < description.size()) {
        const auto remaining = description.substr(next);
        if (std::none_of(std::begin(prefixes), std::end(prefixes),
                         [remaining](std::wstring_view prefix) { return remaining.starts_with(prefix); })) break;
        const auto end = remaining.find(separator);
        if (end == std::wstring_view::npos) return {description, {}};
        hintEnd = next + end;
        next = hintEnd + separator.size();
    }
    return {description.substr(0, hintEnd), description.substr(next)};
}

}  // namespace lmap
