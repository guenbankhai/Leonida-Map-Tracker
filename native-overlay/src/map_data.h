#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "config.h"

namespace lmap {

struct IconRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool valid() const { return w > 0 && h > 0; }
};

struct Category {
    int id = 0;
    int groupIndex = 0;
    MapSource source = MapSource::Gamersky;
    std::string name;
    std::wstring wname;
    std::wstring wnameLocal;  // name in the interface language (markers.<code>.json), empty: wname
    const std::wstring& displayName() const { return wnameLocal.empty() ? wname : wnameLocal; }
    uint32_t rgb = 0x38E8FF;
    IconRect iconRect;
    IconRect ownRect;  // in the mod's own atlas (data/arcade_icons.txt), not valid: the source's icon
    bool enabled = false;
    int pinMode = -1;  // game pins: the one mode it is shown in (data/pin_modes.txt), -1: none
    int totalCount = 0;
    int collectedCount = 0;
};

struct CategoryGroup {
    int id = 0;
    MapSource source = MapSource::Gamersky;
    std::string name;
    std::wstring wname;
    std::wstring wnameLocal;  // name in the interface language (markers.<code>.json), empty: wname
    const std::wstring& displayName() const { return wnameLocal.empty() ? wname : wnameLocal; }
    uint32_t rgb = 0x38E8FF;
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
    MapSource source = MapSource::Gamersky;
    int catId = 0;
    int catIndex = -1;     // index into Dataset::categories
    std::string progressKey;
    std::string title;
    std::wstring wtitle;
    std::wstring wtitleLocal;  // texts in the interface language (markers.<code>.json), empty: the data's
    std::string titleLower;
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
    static constexpr int kGridN = 64;
    MapSource source = MapSource::Gamersky;
    bool loaded = false;
    std::vector<CategoryGroup> groups;
    std::vector<Category> categories;
    std::unordered_map<int, int> catIdToIndex;
    std::vector<RegionLabel> regions;
    std::vector<Marker> markers;
    std::vector<int> grid[kGridN * kGridN];

    // World-space grid over marker wx/wy, built once at load. The native map
    // renders in world coordinates, so its per-frame culling queries this
    // grid instead of scanning every marker (the tx/ty grid above serves
    // tile-space queries).
    static constexpr double kWorldCellMeters = 512.0;
    double worldGridMinX = 0.0;
    double worldGridMinY = 0.0;
    int worldGridW = 0;
    int worldGridH = 0;
    std::vector<std::vector<int>> worldGrid;

    bool loadFromJson(const std::filesystem::path& path, MapSource src, const ProgressStore& progress);
    const RegionLabel* nearestRegion(double tx, double ty) const;
    void applyPresetCoreCollectibles();
    void setAllCategories(bool enabled);
    // Shows or hides the whole group, or only its categories of this pin mode (>= 0)
    void toggleGroup(int groupIdx, int pinMode = -1);
    void recountCollected(const ProgressStore& progress);
    void queryRect(double minTx, double minTy, double maxTx, double maxTy, std::vector<int>& outIndices) const;
    void buildWorldGrid();
    void queryWorldRect(double minWx, double minWy, double maxWx, double maxWy, std::vector<int>& outIndices) const;
};

struct MarkerRef {
    MapSource source = MapSource::Gamersky;
    int index = -1;
    bool valid() const { return index >= 0; }
    bool operator==(const MarkerRef& o) const { return source == o.source && index == o.index; }
    bool operator!=(const MarkerRef& o) const { return !(*this == o); }
};

class MapDataStore {
public:
    Dataset gamersky;
    Dataset mapgenie;
    ProgressStore progress;
    std::filesystem::path progressPath;
    std::filesystem::path filtersPath;  // baseDir/filters.txt, the categories shown on the map

    bool loadAll(const std::filesystem::path& baseDir);
    // The mod's own icons: "<mg|gs> <category id> <x> <y> <w> <h>" per line, places in
    // icons/arcade_atlas.png. Lines that make no sense are skipped. Returns the categories served.
    int loadOwnIcons(const std::filesystem::path& path);
    // Game pins: "<MapGenie category id> <mode 0..2>" per line. Returns the categories given a mode.
    int loadPinModes(const std::filesystem::path& path);
    // Category filters of both sources, one line "<source>\t<0|1>\t<group>\t<category>" (UTF-8,
    // English/original names). Loading applies only the categories found in the file: the others
    // keep their current state (the default preset). false when the file is missing or unreadable.
    bool loadFilters(const std::filesystem::path& path);
    bool saveFilters(const std::filesystem::path& path) const;

    // The user's own filter presets: the shown categories of both sources under a name
    // (presets.txt: a "preset\t<name>" line, then one "<source>\t<group>\t<category>" per shown one).
    // Applying one hides every category it does not name.
    struct FilterPreset {
        std::wstring name;
        std::vector<bool> gamersky;         // shown, by category index
        std::vector<bool> mapgenie;
        std::vector<std::string> unknown;   // categories this version does not have, written back
    };
    enum class PresetStored { Added, Replaced, Full, Invalid };
    static constexpr size_t kMaxPresets = 8;
    static constexpr size_t kMaxPresetName = 20;
    std::vector<FilterPreset> presets;
    std::filesystem::path presetsPath;  // baseDir/presets.txt

    bool loadPresets(const std::filesystem::path& path);
    bool savePresets(const std::filesystem::path& path) const;
    // Keeps the current filters under this name; the same name (whatever its case) is replaced.
    PresetStored storePreset(const std::wstring& name);
    bool applyPreset(int idx);
    bool removePreset(int idx);
    bool presetShown(int idx) const;  // the current filters are exactly this preset
    // Texts of MapGenie in another language, from dataDir/markers.<code>.json (Gamersky untouched).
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
    // Uncollected markers of the enabled categories of the active source within maxDist metres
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
    // pinMode >= 0: only the categories of that pin mode (game pins)
    void nearestUncollected(MapSource activeSource, double wx, double wy, double maxDist,
                            size_t maxCount, std::vector<NearbyMarker>& out, bool withCollected = false,
                            int pinMode = -1, const std::unordered_set<int64_t>* gameDupes = nullptr) const;
    MarkerRef pickWaypointTarget(MapSource activeSource, double wx, double wy, int pinMode,
                                 const std::unordered_set<int64_t>* gameDupes = nullptr) const;
    // Add-only: marks the markers owning these progress keys, never unmarks. Returns how many were new.
    int markCollectedKeys(const std::vector<std::string>& keys, bool saveToDisk = true);

    const Dataset& datasetFor(MapSource src) const {
        return src == MapSource::MapGenie ? mapgenie : gamersky;
    }
    Dataset& datasetFor(MapSource src) {
        return src == MapSource::MapGenie ? mapgenie : gamersky;
    }

    const Marker* getMarker(const MarkerRef& ref) const;
    const Category* getCategory(const MarkerRef& ref) const;

    void search(MapSource activeSource, const std::string& utf8Query,
                double playerWx, double playerWy, bool hideCollected,
                std::vector<MarkerRef>& outResults, size_t maxResults = 120,
                const std::wstring& locale = L"") const;

    void totalsFor(MapSource activeSource, int& outCollected, int& outTotal) const;

    // One row per category group of the active source for the on-map collection tracker,
    // counting only its enabled categories: started groups first, then untouched, completed last.
    struct TrackerEntry {
        MapSource source = MapSource::Gamersky;
        int groupIdx = -1;
        int catIdx = -1;      // first enabled category of the group, used for the row icon
        int collected = 0;
        int total = 0;
    };
    void trackerEntries(MapSource activeSource, std::vector<TrackerEntry>& out,
                        int& outCollected, int& outTotal) const;

    static std::wstring utf8ToWide(const std::string& s);
    static std::string wideToUtf8(const std::wstring& w);
    static std::string toLowerAscii(const std::string& s);

private:
    mutable std::mutex m_saveMtx;
    bool m_progressUnsaved = false;
    int m_saveFailures = 0;
    bool m_presetsLocked = false;
    bool m_filtersLocked = false;
    std::unordered_map<std::string, MarkerRef> m_keyIndex;  // built on first use
    void ensureKeyIndex();
};

}  // namespace lmap
