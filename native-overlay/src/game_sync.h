#pragma once
#include <array>
#include <cmath>
#include <utility>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace lmap {

class BackgroundWriter;

// An absent answer leaves the existing tick alone, including when the read failed.
inline bool mergeProgressValue(bool collected, std::optional<bool> answer) {
    return answer.value_or(collected);
}

using GameAnswers = std::unordered_map<uint32_t, bool>;
using MarkerAnswers = std::unordered_map<std::string, bool>;

struct GameSnapshot {
    GameAnswers answers;
    bool confirmedSwitch = false;
};

inline bool saveGenerationChanged(uint64_t settled, uint64_t current) {
    return settled != 0 && current > settled;
}

// Each family must give two complete, matching reads before it can clear a tick.
class GameReadPass {
public:
    static constexpr uint64_t kSettleMs = 3000;
    static constexpr uint64_t statGroup(char kind) { return (uint64_t{1} << 32) + kind; }

    struct Group {
        std::array<uint64_t, 4> source{};  // category counts or the inventory IDs
        std::unordered_map<uint32_t, uint32_t> values;
        bool failed = false;
    };
    std::unordered_map<uint64_t, Group> groups;
    void keepStableNegatives(const GameReadPass& first, GameAnswers& answers) const;
};

// Game collectible hash -> progress key of the matching map marker (data/game_items.txt,
// built by scripts/build_game_item_map.py).
struct GameItem {
    uint32_t hash = 0;
    // 'c' collectible (the game can be asked),
    // 'g' gang location (the game can be asked through its "cleared" stat),
    // 'k' weapon kit (the game can be asked through the characters' inventories),
    // 's' member of a set (the game can be asked; progressKey holds the set name),
    // 'p' item matched by position (the game can be asked; progressKey holds the pool name),
    // 'n' game category counter (progressKey holds the pool name; reported without a position
    //     only once the whole category is found),
    // 't' stunt (the game can be asked through its "completionstate" stat; exact marker),
    // 'j' stunt matched by position (same stat; progressKey holds the pool name),
    // 'm' meditation spot matched by position (bool stat 0xA74BEE3D; progressKey holds the pool name),
    // 'r' robbery location (int stat "robbed", robbed at least once; exact marker),
    // 'q' robbery location whose name the map uses twice (same stat; progressKey holds the pool name),
    // 'd' drone route (int stat "completionstate" of its venue, flown at least once; exact marker),
    // 'h' race challenge (int stat "highestmedal", bronze at least; exact marker),
    // 'a' shooting range course (same stat, of its range; progressKey holds the set name: the range's
    //     marker is ticked once every course has a medal),
    // 'v' race circuit (int stat "uniqueraceswon"; progressKey holds the set name: its races are ticked
    //     together once as many different races are won as the circuit has),
    // 'x' counter without places (int stat "robbed", towed ATMs; progressKey holds the pool name): each
    //     rise during play ticks the marker of the pool the player was at; nothing is known at load,
    // 'y' the same with the count of all optional tasks ("sidetaskscompleted"), for the labs: only right at one
    char kind = 'c';
    std::string progressKey;
    // Kinds 'd' and 'a' only: their statistic; hash is then the hash of "<owner>.<qualifier>".
    uint32_t statOwner = 0;
    uint32_t statQualifier = 0;
    uint32_t statMinimum = 1;  // kind 'v' only: races of the circuit
};

// Kinds whose markers are ticked together once every member of the set is found.
inline bool isSetKind(char kind) { return kind == 's' || kind == 'a' || kind == 'v'; }

// Items the game only numbers, or the courses of a shooting range: their markers are ticked together once every member is found.
struct GameItemSet {
    size_t memberCount = 0;
    std::vector<std::string> progressKeys;
};

class GameItemMap {
public:
    bool load(const std::filesystem::path& path);
    const GameItem* find(uint32_t hash) const;
    const std::vector<GameItem>& items() const { return m_items; }
    const std::unordered_map<std::string, GameItemSet>& sets() const { return m_sets; }
    const auto& readingGroups() const { return m_readingGroups; }
    const std::string& readingKey(const std::string& key) const {
        const auto it = m_readingByPin.find(key);
        return it == m_readingByPin.end() ? key : it->second;
    }
    const std::vector<std::string>* readingCopies(const std::string& key) const {
        const auto it = m_readingGroups.find(readingKey(key));
        return it == m_readingGroups.end() ? nullptr : &it->second;
    }
    // Markers ticked with that one: the safes of an illegal operation, cleared only once they are looted.
    const std::vector<std::string>* companions(const std::string& progressKey) const {
        auto it = m_companions.find(progressKey);
        return it == m_companions.end() ? nullptr : &it->second;
    }
    // Markers a 'p' item of that pool can be: the nearest uncollected one around the player is ticked.
    const std::vector<std::string>* pool(const std::string& name) const {
        auto it = m_pools.find(name);
        return it == m_pools.end() ? nullptr : &it->second;
    }
    // Number of position items ('p', 'j', 'm', 'q') of a pool.
    size_t poolItemCount(const std::string& name) const {
        auto it = m_poolItems.find(name);
        return it == m_poolItems.end() ? 0 : it->second;
    }

private:
    std::vector<GameItem> m_items;
    std::unordered_map<std::string, GameItemSet> m_sets;
    std::unordered_map<std::string, std::vector<std::string>> m_pools;
    std::unordered_map<std::string, size_t> m_poolItems;
    std::unordered_map<std::string, std::vector<std::string>> m_companions;
    std::unordered_map<std::string, std::vector<std::string>> m_readingGroups;
    std::unordered_map<std::string, std::string> m_readingByPin;
    std::unordered_map<uint32_t, size_t> m_byHash;
};

// Kinds whose markers come from a position pool: the nearest uncollected marker, learnt markers,
// and the whole pool once every id is found.
inline bool isPoolKind(char kind) { return kind == 'p' || kind == 'j' || kind == 'm' || kind == 'q'; }

// Statistic id as the game's STAT_ID_* functions read it: 32-bit fields {base, qualifier, owner}.
// A gang location is the owner of its stats, with no qualifier; stunts and meditation spots are
// qualifiers of the owner story000 (research probe of 1.7, Save Garage's stat tables).
inline void makeStatId(uint32_t base, uint32_t qualifier, uint32_t owner, uint64_t out[4]) {
    out[0] = static_cast<uint64_t>(base) | (static_cast<uint64_t>(qualifier) << 32);
    out[1] = owner;
    out[2] = 0;
    out[3] = 0;
}

// Jenkins one-at-a-time hash of the lower-case text, as the game hashes its names.
inline uint32_t joaat(const std::string& text) {
    uint32_t h = 0;
    for (unsigned char c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// Statistic that tells whether an item is done, and from which value on.
struct GameStat {
    uint32_t base = 0;
    uint32_t qualifier = 0;
    uint32_t owner = 0;
    bool isBool = false;
    uint32_t minimum = 1;
    bool done(uint32_t value) const { return value >= minimum; }
};
// Counters without places: each rise during play is matched with where the player was.
inline bool isCounterKind(char kind) { return kind == 'x' || kind == 'y'; }

// How far a rise may be matched: seconds of path looked at, metres from the player and from that path.
struct CounterReach {
    int seconds;
    double fromPlayer;
    double fromPath;
};
// A towed ATM moves with the player; an optional task counts for a lab only when it ends right there
// (7 and 26 m from the marker in game, up to 42 m during the job; two labs are 66 m apart at least).
inline CounterReach counterReach(char kind) {
    return kind == 'y' ? CounterReach{10, 60.0, 45.0} : CounterReach{60, 150.0, 30.0};
}

// Tells the finds from a counter's successive values: a rise of exactly one. The first value, and any
// other change (another save was loaded), is only remembered.
class CounterRise {
public:
    bool next(uint32_t value) {
        const bool rose = m_known && value == m_last + 1;
        m_known = true;
        m_last = value;
        return rose;
    }

private:
    bool m_known = false;
    uint32_t m_last = 0;
};

// Finds that are ticked by the player's position, gathered over one pass of questions to the game. A player
// makes one or two in that time; a crowd at once means another save was loaded: where the player stands
// then says nothing about where they were found.
struct PositionFind {
    uint32_t hash = 0;
    double wx = 0.0;
    double wy = 0.0;
    std::vector<std::pair<double, double>> trail;
};
class PassFinds {
public:
    static constexpr size_t kMostAtOnce = 4;
    void add(PositionFind find) { m_finds.push_back(std::move(find)); }
    bool tooMany() const { return m_finds.size() > kMostAtOnce; }
    std::vector<PositionFind> take() { return std::exchange(m_finds, {}); }

private:
    std::vector<PositionFind> m_finds;
};

// Notices that another save is being played: what it holds must not be taken for finds made just now.
class SaveWatch {
public:
    enum class Sign { None, Gap, Progress };  // Progress: seen after the fact, the finds since are doubtful

    // Every tick. The player is missing while a save loads; a mere jump (fast travel) is the same save.
    Sign player(bool valid) {
        const bool gap = m_hadPlayer && !valid;
        m_hadPlayer = valid;
        return gap ? Sign::Gap : Sign::None;
    }
    // The game's completion figure: it never goes down in a save, nor up by leaps.
    Sign completion(float total) {
        if (total < 0.0f) return Sign::None;
        const bool other = m_total >= 0.0f && (total < m_total - 0.001f || total > m_total + 3.0f);
        m_total = total;
        return other ? Sign::Progress : Sign::None;
    }

private:
    bool m_hadPlayer = false;
    float m_total = -1.0f;
};

// False for the kinds the game is asked about in another way.
bool gameStatOf(const GameItem& item, GameStat& out);

// Fallback game blip look per map category or group (data/minimap_icons.txt), one rule per line:
//   <style name> <sprite name or -> <MapGenie category or group name>
// A category rule wins over a group rule; anything else gets the default style and no sprite.
struct PinFallbackRule {
    std::string name;
    std::string style;
    std::string sprite;  // empty: the style's own icon
    uint32_t styleHash = 0;
    uint32_t spriteHash = 0;
};

class PinFallbackRules {
public:
    bool load(const std::filesystem::path& path);
    void loadDefaults();  // the weapon rule only, when the file is missing
    const PinFallbackRule* match(const std::string& category, const std::string& group) const;
    const std::vector<PinFallbackRule>& rules() const { return m_rules; }

private:
    std::vector<PinFallbackRule> m_rules;
};

// Marker of each 'p' item, learnt in play when a pickup was matched by position: lets later
// sessions tick the right marker from the game's answer alone, even after progress was lost.
// File learned_items.txt beside progress.json, one "<8 hex digits> <progress key>" line each.
class LearnedItems {
public:
    // Reads the file if there is one and remembers its path for add().
    void load(const std::filesystem::path& path, BackgroundWriter* writer = nullptr,
              const GameItemMap* verified = nullptr);
    const std::string* find(uint32_t hash) const;
    // Keeps the pair and appends it to the file; false if the id was already known.
    bool add(uint32_t hash, const std::string& key);
    size_t size() const { return m_keys.size(); }

private:
    std::filesystem::path m_path;
    BackgroundWriter* m_writer = nullptr;
    std::string m_fileText;
    bool m_writable = true;
    std::unordered_map<uint32_t, std::string> m_keys;
};

// One line of data/stat_probe.txt (research, stat_probe=1): "<label> <int|bool> <base 0xHEX> <qualifier 0xHEX>
// [<owner 0xHEX>]", written by scripts/make_stat_probe.py. Without an owner, 0 and story000 are both tried.
// False for comments, blank or malformed lines.
struct StatProbeEntry {
    std::string label;
    bool isBool = false;
    uint32_t base = 0;
    uint32_t qualifier = 0;
    uint32_t owner = 0;
    bool hasOwner = false;
};
bool parseStatProbeLine(const std::string& line, StatProbeEntry& out);
// The label without its last ".<8 hex digits>" part, to sum results per family ("stunt.jump");
// the first two parts of an activity's label ("act.drone_route").
std::string statProbeGroup(const std::string& label);

// Research: the activities ("act.…") are read again while playing, to see what a race or a round changes.
class StatWatch {
public:
    static bool watched(const std::string& label) { return label.rfind("act.", 0) == 0; }
    // True when this statistic was read before with another value, given in before.
    bool changed(size_t index, int value, int& before);

private:
    std::unordered_map<size_t, int> m_last;
};

// Turns hashes the game reports as found into progress keys: one key per plain item, the keys
// of a set once all its members have been seen, the learnt marker of a 'p' item, every marker of
// a pool once the game reports all of it ('p' pools with as many ids as markers, or an 'n'
// category reported as complete). Remembers set and pool members across calls.
class GameSyncResolver {
public:
    void resolve(const GameItemMap& map, const std::vector<uint32_t>& foundHashes,
                 std::vector<std::string>& outKeys, const LearnedItems* learned = nullptr);

    // Seeds the incremental resolver from the same full pass used to replace progress.
    MarkerAnswers snapshot(const GameItemMap& map, const GameAnswers& answers,
                           const LearnedItems& learned);

private:
    void completePool(const GameItemMap& map, const std::string& pool, std::vector<std::string>& outKeys);
    std::unordered_map<std::string, std::vector<uint32_t>> m_seenMembers;
    std::unordered_map<std::string, std::vector<uint32_t>> m_seenPoolItems;
    std::vector<std::string> m_completedPools;
};

}  // namespace lmap
