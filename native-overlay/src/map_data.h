#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "config.h"
#include "coords.h"
#include "game_sync.h"

namespace lmap {

struct IconRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool valid() const { return w > 0 && h > 0; }
};

struct Category {
    int id = 0;
    int groupIndex = 0;
    std::string name;
    std::wstring wname;
    std::wstring wnameLocal;  // name in the interface language (markers.<code>.json), empty: wname
    const std::wstring& displayName() const { return wnameLocal.empty() ? wname : wnameLocal; }
    IconRect iconRect;
    bool enabled = false;
    int pinMode = -1;  // game pins: the one mode it is shown in (data/pin_modes.txt), -1: none
    int totalCount = 0;
    int collectedCount = 0;
};

struct CategoryGroup {
    int id = 0;
    std::string name;
    std::wstring wname;
    std::wstring wnameLocal;  // name in the interface language (markers.<code>.json), empty: wname
    const std::wstring& displayName() const { return wnameLocal.empty() ? wname : wnameLocal; }
    bool expanded = false;
    std::vector<int> categoryIndices;  // indices into Dataset::categories
};

struct RegionLabel {
    std::string name;
    std::wstring wname;
    double tx = 0.0;
    double ty = 0.0;
};

struct Marker {
    int64_t id = 0;
    int catId = 0;
    int catIndex = -1;     // index into Dataset::categories
    std::string progressKey;
    std::string title;
    std::wstring wtitle;
    std::wstring wtitleLocal;  // texts in the interface language (markers.<code>.json), empty: the data's
    std::string desc;
    std::wstring wdesc;
    std::wstring wdescLocal;
    double tx = 0.0;       // normalized [0,1] in z=8 tile (127,127)
    double ty = 0.0;
    double wx = 0.0;       // calibrated game world coords
    double wy = 0.0;
    std::optional<double> wz;
    bool positionOverridden = false;
    // Mirror of ProgressStore::isCollected(progressKey), kept in sync at every
    // progress mutation (load, toggleCollected, markCollectedKeys,
    // recountCollected) so per-frame render paths never hash the key string.
    bool collectedCached = false;

    const std::wstring& displayTitle() const { return wtitleLocal.empty() ? wtitle : wtitleLocal; }
    const std::wstring& displayDescription() const { return wdescLocal.empty() ? wdesc : wdescLocal; }
};

struct Dataset {
    bool loaded = false;
    std::vector<CategoryGroup> groups;
    std::vector<Category> categories;
    std::unordered_map<int, int> catIdToIndex;
    std::vector<RegionLabel> regions;
    std::vector<Marker> markers;

    // World-space grid for pin selection and culling.
    static constexpr double kWorldCellMeters = 512.0;
    double worldGridMinX = 0.0;
    double worldGridMinY = 0.0;
    int worldGridW = 0;
    int worldGridH = 0;
    std::vector<std::vector<int>> worldGrid;

    bool loadFromJson(const std::filesystem::path& path, const ProgressStore& progress);
    const RegionLabel* nearestRegion(double tx, double ty) const;
    void applyPresetCoreCollectibles();
    void setAllCategories(bool enabled);
    struct CategoryCount { size_t enabled = 0, total = 0; };
    CategoryCount countPinCategories(int pinMode) const;
    // Shows or hides the whole group, or only its categories of this pin mode (>= 0)
    void toggleGroup(int groupIdx, int pinMode = -1);
    void recountCollected(const ProgressStore& progress);
    void buildWorldGrid();
    void queryWorldRect(double minWx, double minWy, double maxWx, double maxWy, std::vector<int>& outIndices) const;
};

struct MarkerRef {
    int index = -1;
    bool valid() const { return index >= 0; }
    bool operator==(const MarkerRef& o) const { return index == o.index; }
    bool operator!=(const MarkerRef& o) const { return !(*this == o); }
};

class MapDataStore {
public:
    Dataset mapgenie;
    ProgressStore progress;
    BackgroundWriter* writer = nullptr;
    uint64_t collectedRevision = 0;
    mutable uint64_t filtersRevision = 0;
    std::filesystem::path progressPath;
    std::filesystem::path filtersPath;  // baseDir/filters.txt, the categories shown on the map

    bool loadAll(const std::filesystem::path& baseDir);
    const auto& gameItems() const { return m_gameItems; }
    // Game pins: "<MapGenie category id> <mode 0..2>" per line. Returns the categories given a mode.
    int loadPinModes(const std::filesystem::path& path);
    // Category filters of both sources, one line "<source>\t<0|1>\t<group>\t<category>" (UTF-8,
    // English/original names). Loading applies only the categories found in the file: the others
    // keep their current state (the default preset). false when the file is missing or unreadable.
    bool loadFilters(const std::filesystem::path& path);
    bool saveFilters(const std::filesystem::path& path) const;

    // Texts of MapGenie in another language, from dataDir/markers.<code>.json.
    // Clears the previous language first; false when the file is missing or unreadable.
    bool applyMarkerLanguage(const std::filesystem::path& dataDir, const std::string& code);
    bool toggleCollected(const MarkerRef& ref);
    // Something to tell the player about progress.json, once
    enum class ProgressNotice { None, Recovered, Lost, NotSaved };
    ProgressNotice progressNotice = ProgressNotice::None;
    int progressRecovered = 0;
    bool saveProgress(int tries = 6);
    // Called every few seconds: writes what an earlier save could not
    void retryProgressSave();
    bool isCollected(const MarkerRef& ref) const;
    // Among these progress keys, the uncollected marker nearest to (wx, wy) within maxDist metres;
    // empty if none. outDist receives its distance.
    std::string nearestUncollectedKey(const std::vector<std::string>& keys, double wx, double wy,
                                      double maxDist, double* outDist = nullptr);
    // The same along a path: the uncollected marker nearest to any of its points (a base jump is
    // reported at the landing, its marker is the take-off). Empty path or nothing in range: empty.
    std::string nearestUncollectedKeyAlong(const std::vector<std::string>& keys,
                                           const std::vector<std::pair<double, double>>& path,
                                           double maxDist, double* outDist = nullptr);
    // Collected or not, the marker nearest to any point of the path, among those within maxFromPlayer
    // metres of where the player is now (a towed ATM can be towed again: its neighbour must not be taken).
    std::string nearestKeyAlong(const std::vector<std::string>& keys, const std::vector<std::pair<double, double>>& path,
                                double wx, double wy, double maxFromPlayer, double maxDist, double* outDist = nullptr);
    // Uncollected markers of the enabled categories within maxDist metres
    // of (wx, wy), nearest first, at most maxCount.
    struct NearbyMarker {
        std::string progressKey;
        double wx = 0.0;
        double wy = 0.0;
        double dist = 0.0;
        int64_t markerId = 0;
        const Category* category = nullptr;
        const CategoryGroup* group = nullptr;
        bool collected = false;
        MarkerRef ref;
    };
    struct PinExclusions { size_t dupes = 0, filtered = 0; };
    // pinMode >= 0: only the categories of that pin mode (game pins)
    void nearestUncollected(double wx, double wy, double maxDist,
                            size_t maxCount, std::vector<NearbyMarker>& out, bool withCollected = false,
                            int pinMode = -1, const std::unordered_set<int64_t>* gameDupes = nullptr,
                            double offsetWx = 0.0, double offsetWy = 0.0,
                            PinExclusions* exclusions = nullptr) const;
    MarkerRef pickWaypointTarget(double wx, double wy, int pinMode,
                                 const std::unordered_set<int64_t>* gameDupes = nullptr,
                                 double offsetWx = 0.0, double offsetWy = 0.0) const;
    void uncollectedDiveTreasures(MarkerRef site, std::vector<WorldPoint>& out) const;
    void applyGameSnapshot(const MarkerAnswers& answers, bool confirmedSwitch);
    // Add-only: marks the markers owning these progress keys, never unmarks. Returns how many were new.
    int markCollectedKeys(const std::vector<std::string>& keys, bool saveToDisk = true, bool gameDerived = false);

    const Marker* getMarker(const MarkerRef& ref) const;
    const Category* getCategory(const MarkerRef& ref) const;

    static std::wstring utf8ToWide(const std::string& s);
    static std::string wideToUtf8(const std::wstring& w);
    static std::string toLowerAscii(const std::string& s);

private:
    mutable std::mutex m_saveMtx;
    bool m_progressUnsaved = false;
    int m_saveFailures = 0;
    bool m_filtersLocked = false;
    std::vector<std::string> m_otherFilterRows;
    std::shared_ptr<const GameItemMap> m_gameItems;
    std::unordered_map<std::string, MarkerRef> m_keyIndex;  // built on first use
    struct DiveTreasure {
        MarkerRef child;
        std::optional<WorldPoint> position;
    };
    std::unordered_map<int, std::vector<DiveTreasure>> m_diveTreasures;
    void loadDiveTreasures(const std::filesystem::path& path);
    int migrateReadingProgress();
    int setCollectedKey(const std::string& key, bool value, bool gameDerived = false);
    bool setCollectedPin(const std::string& key, bool value, bool gameDerived);
    void ensureKeyIndex();
};

}  // namespace lmap
