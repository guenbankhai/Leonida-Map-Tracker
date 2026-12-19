#pragma once
#include <regex>
#include <string>
#include <string_view>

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

}  // namespace lmap
