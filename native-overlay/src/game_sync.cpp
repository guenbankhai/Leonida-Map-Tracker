#include "game_sync.h"
#include <unordered_set>
#include "background_writer.h"
#include "vicehook_dyn.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace lmap {

bool GameItemMap::load(const std::filesystem::path& path) {
    m_items.clear();
    m_byHash.clear();
    m_sets.clear();
    m_pools.clear();
    m_poolItems.clear();
    m_companions.clear();
    m_readingGroups.clear();
    m_readingByPin.clear();
    std::ifstream f(path);
    if (!f.is_open()) return false;
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string hashHex, kind, key;
        if (!(in >> hashHex >> kind >> key)) continue;
        if (hashHex == "=") {  // "= <set name> <progress key>"
            m_sets[kind].progressKeys.push_back(key);
            continue;
        }
        if (hashHex == "@") {  // "@ <pool name> <progress key>"
            m_pools[kind].push_back(key);
            continue;
        }
        if (hashHex == "+") {  // "+ <progress key> <progress key ticked with it>"
            m_companions[kind].push_back(key);
            continue;
        }
        if (hashHex == "&") {  // "& reading:<hash> <progress key>"
            if (kind.starts_with("reading:") && key.starts_with("mg:") && m_readingByPin.emplace(key, kind).second) {
                m_readingGroups[kind].push_back(key);
            }
            continue;
        }
        if (hashHex.size() != 8 || kind.size() != 1) continue;
        char* end = nullptr;
        const unsigned long hash = std::strtoul(hashHex.c_str(), &end, 16);
        if (end == nullptr || *end != '\0') continue;
        GameItem item;
        item.hash = static_cast<uint32_t>(hash);
        item.kind = kind[0];
        item.progressKey = key;
        if (item.kind == 'd' || item.kind == 'a') {  // "<id> <kind> <key or set> <owner> <qualifier>"
            std::string owner, qualifier;
            if (!(in >> owner >> qualifier)) continue;
            item.statOwner = static_cast<uint32_t>(std::strtoul(owner.c_str(), nullptr, 16));
            item.statQualifier = static_cast<uint32_t>(std::strtoul(qualifier.c_str(), nullptr, 16));
            if (item.statOwner == 0 || item.statQualifier == 0) continue;
        }
        if (item.kind == 'v') {  // "<id> v <set> <races of the circuit>"
            if (!(in >> item.statMinimum) || item.statMinimum == 0) continue;
        }
        if (m_byHash.emplace(item.hash, m_items.size()).second) {
            if (isSetKind(item.kind)) m_sets[item.progressKey].memberCount++;
            if (isPoolKind(item.kind)) m_poolItems[item.progressKey]++;
            m_items.push_back(std::move(item));
        }
    }
    return !m_items.empty();
}

bool gameStatOf(const GameItem& item, GameStat& out) {
    GameStat stat;
    stat.qualifier = item.hash;
    stat.owner = joaat("story000");
    switch (item.kind) {
        case 't':
        case 'j':
            stat.base = joaat("completionstate");
            break;
        case 'm':
            stat.base = 0xA74BEE3Du;
            stat.isBool = true;
            break;
        case 'r':
        case 'q':
        case 'x':
            stat.base = joaat("robbed");
            break;
        case 'd':  // 1 flown, 3 flown under the par time
            stat.base = joaat("completionstate");
            stat.owner = item.statOwner;
            stat.qualifier = item.statQualifier;
            break;
        case 'h':  // 1 finished without a medal, 2 bronze, 3 silver, 4 gold
            stat.base = joaat("highestmedal");
            stat.minimum = 2;
            break;
        case 'a':
            stat.base = joaat("highestmedal");
            stat.owner = item.statOwner;
            stat.qualifier = item.statQualifier;
            stat.minimum = 2;
            break;
        case 'y':  // all optional tasks together
            stat.base = item.hash;
            stat.qualifier = 0;
            break;
        case 'v':
            stat.base = joaat("uniqueraceswon");
            stat.minimum = item.statMinimum;
            break;
        default:
            return false;
    }
    out = stat;
    return true;
}

bool PinFallbackRules::load(const std::filesystem::path& path) {
    m_rules.clear();
    std::ifstream f(path);
    if (!f.is_open()) return false;
    std::string line;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::istringstream in(line);
        if (line.starts_with("label ")) continue;  // legacy rule files
        PinFallbackRule rule;
        if (!(in >> rule.style >> rule.sprite)) continue;
        std::getline(in >> std::ws, rule.name);
        if (rule.name.empty()) continue;
        if (rule.sprite == "-") rule.sprite.clear();
        rule.styleHash = joaat(rule.style);
        rule.spriteHash = rule.sprite.empty() ? 0u : joaat(rule.sprite);
        m_rules.push_back(std::move(rule));
    }
    return !m_rules.empty();
}

void PinFallbackRules::loadDefaults() {
    m_rules.clear();
    PinFallbackRule weapon;
    weapon.name = "Unique Weapon Variant";
    weapon.style = "blip_style_pickup_weapon";
    weapon.sprite = "blip_weapon_pistol";
    weapon.styleHash = joaat(weapon.style);
    weapon.spriteHash = joaat(weapon.sprite);
    m_rules.push_back(weapon);
}

const PinFallbackRule* PinFallbackRules::match(const std::string& category, const std::string& group) const {
    for (const auto& rule : m_rules) {
        if (rule.name == category) return &rule;
    }
    for (const auto& rule : m_rules) {
        if (rule.name == group) return &rule;
    }
    return nullptr;
}

bool parseStatProbeLine(const std::string& line, StatProbeEntry& out) {
    std::istringstream in(line);
    std::string label, type, base, qual;
    if (!(in >> label >> type >> base >> qual) || label.empty() || label[0] == '#') return false;
    if (type != "int" && type != "bool") return false;
    auto hex = [](const std::string& text, uint32_t& value) {
        if (text.size() < 3 || text.rfind("0x", 0) != 0) return false;
        char* end = nullptr;
        const unsigned long v = std::strtoul(text.c_str() + 2, &end, 16);
        if (end == nullptr || *end != '\0') return false;
        value = static_cast<uint32_t>(v);
        return true;
    };
    StatProbeEntry e;
    e.label = label;
    e.isBool = type == "bool";
    if (!hex(base, e.base) || !hex(qual, e.qualifier)) return false;
    if (std::string owner; in >> owner) {
        if (!hex(owner, e.owner)) return false;
        e.hasOwner = true;
    }
    out = e;
    return true;
}

bool StatWatch::changed(size_t index, int value, int& before) {
    const auto [it, first] = m_last.emplace(index, value);
    if (first || it->second == value) return false;
    before = it->second;
    it->second = value;
    return true;
}

std::string statProbeGroup(const std::string& label) {
    if (StatWatch::watched(label)) return label.substr(0, label.find('.', 4));
    const size_t dot = label.rfind('.');
    if (dot == std::string::npos || label.size() - dot - 1 != 8) return label;
    for (size_t i = dot + 1; i < label.size(); ++i) {
        if (!std::isxdigit(static_cast<unsigned char>(label[i]))) return label;
    }
    return label.substr(0, dot);
}

void LearnedItems::load(const std::filesystem::path& path, BackgroundWriter* writer, const GameItemMap* verified) {
    m_path = path;
    m_writer = writer;
    m_keys.clear();
    m_writable = readWholeFile(path, m_fileText) != FileRead::Locked;
    std::istringstream f(m_fileText);
    std::string line, kept;
    size_t conflicts = 0;
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string hashHex, key;
        if (in >> hashHex >> key && hashHex.size() == 8) {
            char* end = nullptr;
            const auto hash = static_cast<uint32_t>(std::strtoul(hashHex.c_str(), &end, 16));
            if (*end == '\0') {
                const auto* item = verified ? verified->find(hash) : nullptr;
                if (item && item->kind == 'c' && item->progressKey.starts_with("reading:") &&
                    verified->readingKey(key) != item->progressKey) {
                    ++conflicts;
                    continue;
                }
                m_keys.emplace(hash, key);
            }
        }
        kept += line;
        if (!f.eof()) kept += '\n';
    }
    if (conflicts) {
        vh::log("Game sync: dropped %zu learned reading mapping(s) that conflict with verified game IDs", conflicts);
        m_fileText = std::move(kept);
        if (m_writable) {
            if (m_writer) m_writer->submit(m_path, m_fileText);
            else writeWholeFile(m_path, m_fileText);
        }
    }
}

const std::string* LearnedItems::find(uint32_t hash) const {
    auto it = m_keys.find(hash);
    return it == m_keys.end() ? nullptr : &it->second;
}

bool LearnedItems::add(uint32_t hash, const std::string& key) {
    if (key.empty() || !m_keys.emplace(hash, key).second) return false;
    if (m_path.empty() || !m_writable) return true;
    if (m_fileText.empty()) {
        m_fileText =
            "# Learnt by BlipMap: game id of a collectible matched by position -> its map marker.\r\n"
            "# A wrong line can be deleted; the pair is learnt again at the next pickup of that item.\r\n";
    } else if (m_fileText.back() != '\n') {
        m_fileText += "\r\n";
    }
    char hex[9];
    std::snprintf(hex, sizeof(hex), "%08X", hash);
    m_fileText += std::string(hex) + ' ' + key + "\r\n";
    if (m_writer) m_writer->submit(m_path, m_fileText);
    else writeWholeFile(m_path, m_fileText);
    return true;
}

void GameSyncResolver::completePool(const GameItemMap& map, const std::string& pool,
                                    std::vector<std::string>& outKeys) {
    if (std::find(m_completedPools.begin(), m_completedPools.end(), pool) != m_completedPools.end()) return;
    const auto* keys = map.pool(pool);
    if (!keys) return;
    m_completedPools.push_back(pool);
    outKeys.insert(outKeys.end(), keys->begin(), keys->end());
}

void GameSyncResolver::resolve(const GameItemMap& map, const std::vector<uint32_t>& foundHashes,
                               std::vector<std::string>& outKeys, const LearnedItems* learned) {
    for (uint32_t hash : foundHashes) {
        const GameItem* item = map.find(hash);
        if (!item) continue;
        if (item->kind == 'n') {  // only ever reported once the whole category is found
            completePool(map, item->progressKey, outKeys);
            continue;
        }
        if (isCounterKind(item->kind)) continue;  // a count says nothing about the place
        if (isPoolKind(item->kind)) {
            const auto* pool = map.pool(item->progressKey);
            const std::string* key = learned ? learned->find(hash) : nullptr;
            if (key && pool && std::find(pool->begin(), pool->end(), *key) != pool->end()) {
                outKeys.push_back(*key);
            }
            auto& seen = m_seenPoolItems[item->progressKey];
            if (std::find(seen.begin(), seen.end(), hash) != seen.end()) continue;
            seen.push_back(hash);
            const size_t count = map.poolItemCount(item->progressKey);
            if (pool && count == pool->size() && seen.size() == count) completePool(map, item->progressKey, outKeys);
            continue;
        }
        if (!isSetKind(item->kind)) {
            outKeys.push_back(item->progressKey);
            if (const auto* with = map.companions(item->progressKey)) {
                outKeys.insert(outKeys.end(), with->begin(), with->end());
            }
            continue;
        }
        auto setIt = map.sets().find(item->progressKey);
        if (setIt == map.sets().end() || setIt->second.memberCount == 0) continue;
        auto& seen = m_seenMembers[item->progressKey];
        if (std::find(seen.begin(), seen.end(), hash) != seen.end()) continue;
        seen.push_back(hash);
        if (seen.size() == setIt->second.memberCount) {
            outKeys.insert(outKeys.end(), setIt->second.progressKeys.begin(), setIt->second.progressKeys.end());
        }
    }
}

MarkerAnswers GameSyncResolver::snapshot(const GameItemMap& map, const GameAnswers& answers,
                                         const LearnedItems& learned) {
    *this = {};
    struct SetReads {
        size_t answered = 0;
        bool incomplete = false;
    };
    std::unordered_map<std::string, SetReads> sets;
    std::unordered_set<std::string> unanswered;
    MarkerAnswers markers;
    std::vector<uint32_t> found;
    for (const auto& item : map.items()) {
        const auto read = answers.find(item.hash);
        const bool answered = read != answers.end();
        if (answered && read->second) found.push_back(item.hash);
        if (isSetKind(item.kind)) {
            if (answered) {
                auto& set = sets[item.progressKey];
                ++set.answered;
                set.incomplete |= !read->second;
            }
        } else if (isPoolKind(item.kind)) {
            const auto* key = learned.find(item.hash);
            const auto* pool = map.pool(item.progressKey);
            if (!key || !pool || std::find(pool->begin(), pool->end(), *key) == pool->end()) continue;
            // A second ID may have been learnt for the same marker. A failed
            // read of either ID prevents clearing it on the other's negative.
            const auto& target = map.readingKey(*key);
            if (answered) markers.try_emplace(target, false);
            else unanswered.insert(target);
        } else if (item.kind != 'n' && !isCounterKind(item.kind)) {
            if (answered) markers.try_emplace(item.progressKey, false);
            else unanswered.insert(item.progressKey);
            if (const auto* with = map.companions(item.progressKey)) {
                for (const auto& key : *with) {
                    if (answered) markers.try_emplace(key, false);
                    else unanswered.insert(key);
                }
            }
        }
    }
    for (const auto& [name, set] : map.sets()) {
        const auto it = sets.find(name);
        if (it == sets.end() || it->second.answered != set.memberCount || !it->second.incomplete) continue;
        for (const auto& key : set.progressKeys) markers.try_emplace(key, false);
    }

    for (const auto& key : unanswered) markers.erase(key);

    std::vector<std::string> foundKeys;
    resolve(map, found, foundKeys, &learned);
    // A confirmed ID or complete pool takes precedence over a negative.
    for (const auto& key : foundKeys) markers[key] = true;
    return markers;
}

void GameReadPass::keepStableNegatives(const GameReadPass& first, GameAnswers& answers) const {
    for (const auto& [id, group] : groups) {
        const auto previous = first.groups.find(id);
        bool failed = group.failed || previous == first.groups.end() || previous->second.failed;
        if (!failed && id <= UINT32_MAX) {
            const size_t known = std::count_if(group.values.begin(), group.values.end(),
                                               [](const auto& read) { return read.second > 0; });
            const uint64_t total = group.source[0], found = group.source[1];
            failed = known > found || (group.values.size() == total && known != found);
        }
        if (!failed && group.source == previous->second.source && group.values == previous->second.values) continue;
        if (id <= UINT32_MAX) {
            vh::log("Game sync: keeping ticks for collectible category %08X (%s)",
                    static_cast<unsigned>(id), failed ? "read unavailable" : "reads changed");
        } else {
            vh::log("Game sync: keeping ticks for rule kind %c (%s)",
                    static_cast<int>(id - (uint64_t{1} << 32)), failed ? "read unavailable" : "reads changed");
        }
        for (const auto& [hash, value] : group.values) {
            const auto answer = answers.find(hash);
            if (answer != answers.end() && !answer->second) answers.erase(answer);
        }
    }
}

const GameItem* GameItemMap::find(uint32_t hash) const {
    auto it = m_byHash.find(hash);
    return it == m_byHash.end() ? nullptr : &m_items[it->second];
}

}  // namespace lmap
