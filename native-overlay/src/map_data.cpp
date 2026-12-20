#include "map_data.h"
#include "background_writer.h"
#include "json_mini.h"
#include "safe_file.h"
#include "vicehook_dyn.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <locale>
#include <sstream>

namespace lmap {
namespace {

constexpr int64_t kJasonHouseMeditationId = 1097659;
constexpr int64_t kPortGellhornMeditationId = 1097629;
constexpr char kJasonHouseMeditationKey[] = "mg:1097659";
constexpr char kPortGellhornMeditationKey[] = "mg:1097629";

bool isMeditationTutorial(const std::string& key) {
    return key == kJasonHouseMeditationKey || key == kPortGellhornMeditationKey;
}

bool markerCollected(const Marker& marker, const ProgressStore& progress) {
    if (isMeditationTutorial(marker.progressKey)) {
        return progress.isCollected(kJasonHouseMeditationKey) || progress.isCollected(kPortGellhornMeditationKey);
    }
    return progress.isCollected(marker.progressKey);
}

}

std::wstring MapDataStore::utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), len);
    return w;
}

std::string MapDataStore::wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string s(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), len, nullptr, nullptr);
    return s;
}

std::string MapDataStore::toLowerAscii(const std::string& s) {
    std::string r = s;
    for (char& c : r) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return r;
}

namespace {
constexpr auto kDiveTreasureCategory = "Kenton's Treasure";
constexpr auto kDiveSiteCategory = "Shipwreck";

bool containsAny(const std::string& hay, std::initializer_list<const char*> needles) {
    for (const char* n : needles) {
        if (hay.find(n) != std::string::npos) return true;
    }
    return false;
}
struct PositionOverride {
    double x = 0.0, y = 0.0;
    std::optional<double> z;
};

std::unordered_map<std::string, PositionOverride> loadExactPositions(const std::filesystem::path& path) {
    std::unordered_map<std::string, PositionOverride> positions;
    std::ifstream file(path);
    for (std::string line; std::getline(file, line); ) {
        std::istringstream words(line);
        words.imbue(std::locale::classic());
        std::string key, heightOrSource, source;
        PositionOverride point;
        if (!(words >> key >> point.x >> point.y >> heightOrSource) || !key.starts_with("mg:") ||
            !std::isfinite(point.x) || !std::isfinite(point.y)) continue;
        if (words >> source) {
            std::istringstream height(heightOrSource);
            height.imbue(std::locale::classic());
            double z = 0.0;
            std::string extra;
            if (!(height >> z) || !height.eof() || !std::isfinite(z) || (words >> extra)) continue;
            point.z = z;
        }
        positions.emplace(std::move(key), point);
    }
    return positions;
}
}  // namespace

bool Dataset::loadFromJson(const std::filesystem::path& path, const ProgressStore& progress) {
    loaded = false;
    const auto exact = loadExactPositions(path.parent_path() / "exact_positions.txt");
    groups.clear();
    categories.clear();
    catIdToIndex.clear();
    regions.clear();
    markers.clear();
    worldGrid.clear();
    worldGridW = 0;
    worldGridH = 0;

    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) {
        vh::log("Data file not found: %s", MapDataStore::wideToUtf8(path.wstring()).c_str());
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    Json root;
    if (!Json::parse(ss.str(), root) || !root.isObject()) {
        vh::log("Failed to parse JSON: %s", MapDataStore::wideToUtf8(path.wstring()).c_str());
        return false;
    }

    if (auto* jGroups = root.get("groups"); jGroups && jGroups->isArray()) {
        groups.reserve(jGroups->arr.size());
        for (const auto& jg : jGroups->arr) {
            CategoryGroup g;
            g.id = static_cast<int>(jg.getInt("id"));
            g.name = jg.getString("name");
            g.wname = MapDataStore::utf8ToWide(g.name);
            g.expanded = false;
            int gIdx = static_cast<int>(groups.size());

            if (auto* jCats = jg.get("categories"); jCats && jCats->isArray()) {
                for (const auto& jc : jCats->arr) {
                    Category c;
                    c.id = static_cast<int>(jc.getInt("id"));
                    c.groupIndex = gIdx;
                    c.name = jc.getString("name");
                    c.wname = MapDataStore::utf8ToWide(c.name);
                    if (auto* r = jc.get("iconRect"); r && r->isArray() && r->arr.size() == 4) {
                        c.iconRect.x = static_cast<int>(r->arr[0].num);
                        c.iconRect.y = static_cast<int>(r->arr[1].num);
                        c.iconRect.w = static_cast<int>(r->arr[2].num);
                        c.iconRect.h = static_cast<int>(r->arr[3].num);
                    }
                    int cIdx = static_cast<int>(categories.size());
                    catIdToIndex[c.id] = cIdx;
                    g.categoryIndices.push_back(cIdx);
                    categories.push_back(std::move(c));
                }
            }
            groups.push_back(std::move(g));
        }
    }

    if (auto* jRegs = root.get("regions"); jRegs && jRegs->isArray()) {
        regions.reserve(jRegs->arr.size());
        for (const auto& jr : jRegs->arr) {
            RegionLabel r;
            r.name = jr.getString("name");
            if (r.name.empty()) continue;
            r.wname = MapDataStore::utf8ToWide(r.name);
            r.tx = jr.getNumber("tx");
            r.ty = jr.getNumber("ty");
            regions.push_back(std::move(r));
        }
    }

    if (auto* jMarkers = root.get("markers"); jMarkers && jMarkers->isArray()) {
        const bool hasJasonHouseTutorial = std::any_of(jMarkers->arr.begin(), jMarkers->arr.end(),
            [](const Json& marker) { return marker.getInt("id") == kJasonHouseMeditationId; });
        markers.reserve(jMarkers->arr.size());
        for (const auto& jm : jMarkers->arr) {
            Marker m;
            m.id = jm.getInt("id");
            m.catId = static_cast<int>(jm.getInt("catId"));
            if (const auto it = catIdToIndex.find(m.catId); it != catIdToIndex.end()) {
                m.catIndex = it->second;
            }
            m.progressKey = "mg:" + std::to_string(m.id);
            m.title = jm.getString("title");
            m.wtitle = MapDataStore::utf8ToWide(m.title);
            m.desc = jm.getString("desc");
            m.wdesc = MapDataStore::utf8ToWide(m.desc);
            m.tx = jm.getNumber("tx");
            m.ty = jm.getNumber("ty");
            m.wx = jm.getNumber("wx");
            m.wy = jm.getNumber("wy");
            if (const auto it = exact.find(m.progressKey); it != exact.end()) {
                m.wx = it->second.x;
                m.wy = it->second.y;
                m.wz = it->second.z;
                m.positionOverridden = true;
            }

            m.countsForProgress = m.id != kPortGellhornMeditationId || !hasJasonHouseTutorial;
            m.collectedCached = markerCollected(m, progress);
            if (m.catIndex >= 0 && m.countsForProgress) {
                categories[m.catIndex].totalCount++;
                if (m.collectedCached) {
                    categories[m.catIndex].collectedCount++;
                }
            }
            markers.push_back(std::move(m));
        }
    }

    applyPresetCoreCollectibles();
    buildWorldGrid();
    loaded = true;
    vh::log("Loaded MapGenie: %zu groups, %zu categories, %zu markers, %zu regions",
            groups.size(), categories.size(), markers.size(), regions.size());
    return true;
}

const RegionLabel* Dataset::nearestRegion(double tx, double ty) const {
    const RegionLabel* closest = nullptr;
    double closestD2 = 0.0;
    for (const auto& region : regions) {
        const double dx = region.tx - tx;
        const double dy = region.ty - ty;
        const double d2 = dx * dx + dy * dy;
        if (!closest || d2 < closestD2) {
            closest = &region;
            closestD2 = d2;
        }
    }
    return closest;
}

void Dataset::applyPresetCoreCollectibles() {
    for (auto& c : categories) c.enabled = false;
    for (auto& g : groups) g.expanded = false;

    // MapGenie core collectibles + safehouses + standout vehicles
    for (size_t gi = 0; gi < groups.size(); ++gi) {
        auto& g = groups[gi];
        std::string gl = MapDataStore::toLowerAscii(g.name);
        if (containsAny(gl, {"collectible", "treasure", "waink", "ahol", "stunt", "exploration"})) {
            if (gi < 2) g.expanded = true;
            for (int ci : g.categoryIndices) {
                categories[ci].enabled = true;
            }
        } else if (gl.find("points of interest") != std::string::npos) {
            g.expanded = true;
            for (int ci : g.categoryIndices) {
                std::string cl = MapDataStore::toLowerAscii(categories[ci].name);
                if (containsAny(cl, {"safehouse", "ammu", "bank"})) {
                    categories[ci].enabled = true;
                }
            }
        }
    }

    // Fallback: if nothing matched, turn on first group
    bool anyOn = false;
    for (const auto& c : categories) if (c.enabled) { anyOn = true; break; }
    if (!anyOn && !groups.empty()) {
        groups[0].expanded = true;
        for (int ci : groups[0].categoryIndices) categories[ci].enabled = true;
    }
}

void Dataset::setAllCategories(bool enabled) {
    for (auto& c : categories) c.enabled = enabled;
}

Dataset::CategoryCount Dataset::countPinCategories(int pinMode) const {
    CategoryCount count;
    for (const auto& category : categories) {
        if (category.pinMode != pinMode) continue;
        ++count.total;
        if (category.enabled) ++count.enabled;
    }
    return count;
}

void Dataset::toggleGroup(int groupIdx, int pinMode) {
    if (groupIdx < 0 || groupIdx >= static_cast<int>(groups.size())) return;
    const auto inMode = [&](int ci) { return pinMode < 0 || categories[ci].pinMode == pinMode; };
    bool anyOn = false;
    for (int ci : groups[groupIdx].categoryIndices) {
        if (inMode(ci) && categories[ci].enabled) { anyOn = true; break; }
    }
    bool next = !anyOn;
    for (int ci : groups[groupIdx].categoryIndices) {
        if (inMode(ci)) categories[ci].enabled = next;
    }
}

void Dataset::recountCollected(const ProgressStore& progress) {
    for (auto& c : categories) c.collectedCount = 0;
    for (auto& m : markers) {
        m.collectedCached = markerCollected(m, progress);
        if (m.catIndex >= 0 && m.countsForProgress && m.collectedCached) {
            categories[m.catIndex].collectedCount++;
        }
    }
}

void Dataset::buildWorldGrid() {
    worldGrid.clear();
    worldGridW = 0;
    worldGridH = 0;
    if (markers.empty()) return;

    double minX = markers.front().wx, maxX = markers.front().wx;
    double minY = markers.front().wy, maxY = markers.front().wy;
    for (const auto& m : markers) {
        minX = std::min(minX, m.wx);
        maxX = std::max(maxX, m.wx);
        minY = std::min(minY, m.wy);
        maxY = std::max(maxY, m.wy);
    }
    worldGridMinX = minX;
    worldGridMinY = minY;
    worldGridW = static_cast<int>((maxX - minX) / kWorldCellMeters) + 1;
    worldGridH = static_cast<int>((maxY - minY) / kWorldCellMeters) + 1;
    worldGrid.assign(static_cast<size_t>(worldGridW) * static_cast<size_t>(worldGridH), {});

    for (int i = 0; i < static_cast<int>(markers.size()); ++i) {
        const auto& m = markers[i];
        int gx = std::clamp(static_cast<int>((m.wx - worldGridMinX) / kWorldCellMeters), 0, worldGridW - 1);
        int gy = std::clamp(static_cast<int>((m.wy - worldGridMinY) / kWorldCellMeters), 0, worldGridH - 1);
        worldGrid[static_cast<size_t>(gy) * static_cast<size_t>(worldGridW) + static_cast<size_t>(gx)].push_back(i);
    }
}

void Dataset::queryWorldRect(double minWx, double minWy, double maxWx, double maxWy, std::vector<int>& outIndices) const {
    outIndices.clear();
    if (!loaded || worldGridW <= 0 || worldGridH <= 0) return;
    if (maxWx < worldGridMinX || maxWy < worldGridMinY) return;
    int gx0 = std::clamp(static_cast<int>(std::floor((minWx - worldGridMinX) / kWorldCellMeters)), 0, worldGridW - 1);
    int gx1 = std::clamp(static_cast<int>(std::floor((maxWx - worldGridMinX) / kWorldCellMeters)), 0, worldGridW - 1);
    int gy0 = std::clamp(static_cast<int>(std::floor((minWy - worldGridMinY) / kWorldCellMeters)), 0, worldGridH - 1);
    int gy1 = std::clamp(static_cast<int>(std::floor((maxWy - worldGridMinY) / kWorldCellMeters)), 0, worldGridH - 1);
    for (int gy = gy0; gy <= gy1; ++gy) {
        for (int gx = gx0; gx <= gx1; ++gx) {
            const auto& cell = worldGrid[static_cast<size_t>(gy) * static_cast<size_t>(worldGridW) + static_cast<size_t>(gx)];
            // Interior cells lie fully inside the rect (gx0/gx1/gy0/gy1 come from
            // floor() of the rect bounds, and only edge cells can hold clamped
            // out-of-grid markers), so their markers need no bounds test.
            if (gx > gx0 && gx < gx1 && gy > gy0 && gy < gy1) {
                outIndices.insert(outIndices.end(), cell.begin(), cell.end());
                continue;
            }
            for (int idx : cell) {
                const auto& m = markers[idx];
                if (m.wx >= minWx && m.wx <= maxWx && m.wy >= minWy && m.wy <= maxWy) {
                    outIndices.push_back(idx);
                }
            }
        }
    }
}

int MapDataStore::loadPinModes(const std::filesystem::path& path) {
    std::ifstream f(path);
    int served = 0;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream words(line);
        int id = 0, mode = -1;
        if (!(words >> id >> mode) || mode < 0 || mode > 2) continue;
        const auto it = mapgenie.catIdToIndex.find(id);
        if (it == mapgenie.catIdToIndex.end()) continue;
        mapgenie.categories[it->second].pinMode = mode;
        ++served;
    }
    return served;
}

bool MapDataStore::loadAll(const std::filesystem::path& baseDir) {
    auto items = std::make_shared<GameItemMap>();
    items->load(baseDir / "data" / "game_items.txt");
    m_gameItems = std::move(items);
    progressPath = baseDir / "progress.json";
    const ProgressLoad read = progress.load(progressPath, 3000, writer, false);
    if (read == ProgressLoad::Damaged) {
        progressNotice = progress.collected.empty() ? ProgressNotice::Lost : ProgressNotice::Recovered;
        progressRecovered = static_cast<int>(progress.collected.size());
        vh::log("Progress: progress.json was damaged, a copy of it was kept beside it; %d marker(s) recovered", progressRecovered);
    } else if (read == ProgressLoad::Locked) {
        m_progressUnsaved = true;  // read, then saved, as soon as it can be
        vh::log("Progress: progress.json is held by another program, nothing is written over it");
    }
    const int migrated = migrateReadingProgress();
    if (read == ProgressLoad::Damaged && !writer && !progress.collected.empty()) {
        writeWholeFile(progressPath, progress.text());  // keep the good backup
    } else if (migrated || (read == ProgressLoad::Damaged && !progress.collected.empty())) {
        saveProgress();
    }
    const bool loaded = mapgenie.loadFromJson(baseDir / "data" / "mapgenie.json", progress);
    m_keyIndex.clear();
    loadDiveTreasures(baseDir / "data" / "dive_treasures.txt");
    vh::log("Pin modes: %d categories", loadPinModes(baseDir / "data" / "pin_modes.txt"));
    filtersPath = baseDir / "filters.txt";
    if (loadFilters(filtersPath)) vh::log("Filters restored from filters.txt");
    return loaded;
}

int MapDataStore::migrateReadingProgress() {
    if (!m_gameItems) return 0;
    int added = 0;
    for (const auto& [title, keys] : m_gameItems->readingGroups()) {
        if (std::none_of(keys.begin(), keys.end(), [&](const auto& key) { return progress.isCollected(key); })) continue;
        for (const auto& key : keys) added += progress.setTick(key, true);
    }
    return added;
}

void MapDataStore::loadDiveTreasures(const std::filesystem::path& path) {
    m_diveTreasures.clear();
    std::ifstream file(path);
    if (!file) return;
    ensureKeyIndex();
    std::unordered_set<int> assigned;
    for (std::string line; std::getline(file, line); ) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream words(line);
        words.imbue(std::locale::classic());
        std::string siteKey, childKey, xToken;
        if (!(words >> siteKey >> childKey)) continue;
        const auto site = m_keyIndex.find(siteKey);
        const auto child = m_keyIndex.find(childKey);
        if (site == m_keyIndex.end() || child == m_keyIndex.end()) continue;
        const auto* siteCategory = getCategory(site->second);
        const auto* childCategory = getCategory(child->second);
        if (!siteCategory || siteCategory->name != kDiveSiteCategory ||
            !childCategory || childCategory->name != kDiveTreasureCategory) continue;

        std::optional<WorldPoint> position;
        if (words >> xToken) {
            std::istringstream xWord(xToken);
            xWord.imbue(std::locale::classic());
            WorldPoint point;
            std::string source;
            if (!(xWord >> point.x) || !xWord.eof() || !(words >> point.y >> point.z >> source) ||
                !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) continue;
            position = point;
        }
        if (assigned.insert(child->second.index).second)
            m_diveTreasures[site->second.index].push_back({child->second, position});
    }
}

void MapDataStore::uncollectedDiveTreasures(MarkerRef site, std::vector<WorldPoint>& out) const {
    out.clear();
    const auto found = m_diveTreasures.find(site.index);
    if (found == m_diveTreasures.end()) return;
    for (const auto& treasure : found->second) {
        if (treasure.position && !isCollected(treasure.child)) out.push_back(*treasure.position);
    }
}

bool MapDataStore::loadFilters(const std::filesystem::path& path) {
    std::string content;
    const FileRead read = readWholeFile(path, content, 1000);
    m_filtersLocked = read == FileRead::Locked;  // not read: never written over
    if (read != FileRead::Read) return false;
    std::istringstream f(content);
    std::map<std::pair<std::string, std::string>, bool> states;
    std::vector<std::string> otherRows;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::istringstream row(line);
        std::string source, shown, group, category;
        if (!std::getline(row, source, '\t') || !std::getline(row, shown, '\t') ||
            !std::getline(row, group, '\t') || !std::getline(row, category) ||
            category.find('\t') != std::string::npos || (shown != "0" && shown != "1")) continue;
        if (source == "mapgenie") {
            states[{group, category}] = shown == "1";
        } else {
            otherRows.push_back(line);
        }
    }
    for (auto& category : mapgenie.categories) {
        const auto& group = mapgenie.groups[category.groupIndex];
        const auto it = states.find({group.name, category.name});
        if (it != states.end()) {
            category.enabled = it->second;
            states.erase(it);
        }
    }
    for (const auto& [names, shown] : states) {
        otherRows.push_back("mapgenie\t" + std::string(shown ? "1\t" : "0\t") + names.first + '\t' + names.second);
    }
    m_otherFilterRows = std::move(otherRows);
    return true;
}

bool MapDataStore::saveFilters(const std::filesystem::path& path) const {
    ++filtersRevision;
    if (m_filtersLocked) return false;
    std::ostringstream f;
    f << "# BlipMap filters: <source> TAB <1 shown, 0 hidden> TAB <group> TAB <category>\n";
    for (const auto& category : mapgenie.categories) {
        const auto& group = mapgenie.groups[category.groupIndex];
        f << "mapgenie\t" << (category.enabled ? '1' : '0') << '\t' << group.name << '\t' << category.name << '\n';
    }
    for (const auto& row : m_otherFilterRows) f << row << '\n';
    return writer ? writer->submit(path, f.str()) : writeWholeFile(path, f.str());
}

bool MapDataStore::applyMarkerLanguage(const std::filesystem::path& dataDir, const std::string& code) {
    for (auto& g : mapgenie.groups) g.wnameLocal.clear();
    for (auto& c : mapgenie.categories) c.wnameLocal.clear();
    for (auto& m : mapgenie.markers) {
        m.wtitleLocal.clear();
        m.wdescLocal.clear();
    }
    if (code.empty()) return false;
    std::ifstream f(dataDir / ("markers." + code + ".json"), std::ios::binary);
    if (!f.is_open()) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    Json root;
    if (!Json::parse(ss.str(), root) || !root.isObject()) {
        vh::log("Failed to parse JSON: markers.%s.json", code.c_str());
        return false;
    }
    if (const Json* names = root.get("groups"); names && names->isObject()) {
        for (auto& g : mapgenie.groups) {
            if (const Json* t = names->get(g.name); t && t->isString()) g.wnameLocal = utf8ToWide(t->str);
        }
    }
    if (const Json* names = root.get("categories"); names && names->isObject()) {
        for (auto& c : mapgenie.categories) {
            if (const Json* t = names->get(c.name); t && t->isString()) c.wnameLocal = utf8ToWide(t->str);
        }
    }
    if (const Json* texts = root.get("markers"); texts && texts->isObject()) {
        for (auto& m : mapgenie.markers) {
            const Json* entry = texts->get(std::to_string(m.id));
            if (!entry || !entry->isObject()) continue;
            m.wtitleLocal = utf8ToWide(entry->getString("title"));
            m.wdescLocal = utf8ToWide(entry->getString("desc"));
        }
    }
    return true;
}

bool MapDataStore::toggleCollected(const MarkerRef& ref) {
    const Marker* m = getMarker(ref);
    if (!m) return false;
    const bool nowCollected = !m->collectedCached;
    ensureKeyIndex();
    if (setCollectedKey(m->progressKey, nowCollected)) ++collectedRevision;
    saveProgress();
    return nowCollected;
}

bool MapDataStore::saveProgress(int tries) {
    std::lock_guard<std::mutex> lk(m_saveMtx);
    const bool ready = progress.mergeBeforeSave(progressPath, writer);
    if (progress.takeMerged()) {
        migrateReadingProgress();
        ++collectedRevision;
        mapgenie.recountCollected(progress);
    }
    const bool saved = ready && (writer ?
        writer->submit(progressPath, progress.text(), true, [](const std::string& disk) {
            std::unordered_set<std::string> keys;
            return ProgressStore::parse(disk, keys);
        }) : progress.save(progressPath, tries));
    if (saved && m_saveFailures > 0) vh::log("Progress: saved again");
    if (!saved && m_saveFailures == 0) vh::log("Progress: progress.json could not be written, tried again every few seconds");
    m_saveFailures = saved ? 0 : m_saveFailures + 1;
    if (m_saveFailures == 3) progressNotice = ProgressNotice::NotSaved;  // not for a short hold by an antivirus
    m_progressUnsaved = !saved;
    return saved;
}

bool MapDataStore::resetProgress() {
    if (progressPath.empty()) return false;
    std::lock_guard lock(m_saveMtx);
    ProgressStore current = progress;
    if (!current.mergeBeforeSave(progressPath, writer)) return false;

    const auto writeReset = [&] {
        std::string disk;
        const auto read = readWholeFile(progressPath, disk);
        if (read == FileRead::Locked) return false;
        std::unordered_set<std::string> diskKeys;
        const bool validDisk = read == FileRead::Read && ProgressStore::parse(disk, diskKeys);
        // Include recent ticks even if the background write is still pending.
        const std::string backupText = validDisk && diskKeys == current.collected ? disk : current.text();
        SYSTEMTIME time{};
        GetLocalTime(&time);
        wchar_t stamp[64];
        std::swprintf(stamp, std::size(stamp), L".reset-%04u%02u%02u-%02u%02u%02u-%03u",
                      time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond,
                      time.wMilliseconds);
        const auto backupBase = withSuffix(progressPath, stamp);
        auto backup = withSuffix(backupBase, L".bak");
        std::error_code error;
        for (unsigned copy = 1; std::filesystem::exists(backup, error); ++copy) {
            backup = backupBase;
            backup += L"-" + std::to_wstring(copy) + L".bak";
        }
        if (error || !writeWholeFile(backup, backupText)) return false;
        if (!writeWholeFile(progressPath, ProgressStore{}.text(), validDisk)) return false;
        vh::log("Progress: reset, previous ticks saved to %ls", backup.c_str());
        return true;
    };
    if (!(writer ? writer->updateNow(progressPath, writeReset) : writeReset())) return false;

    progress = {};
    mapgenie.recountCollected(progress);
    ++collectedRevision;
    m_progressUnsaved = false;
    m_saveFailures = 0;
    progressNotice = ProgressNotice::None;
    return true;
}

void MapDataStore::retryProgressSave() {
    if (writer && writer->failures(progressPath) >= 3 && m_saveFailures < 3) {
        progressNotice = ProgressNotice::NotSaved;
        m_saveFailures = 3;
    }
    if (m_progressUnsaved) saveProgress(1);  // again soon: the icons do not wait for it
}

void MapDataStore::ensureKeyIndex() {
    if (!m_keyIndex.empty()) return;
    for (int i = 0; i < static_cast<int>(mapgenie.markers.size()); ++i) {
        m_keyIndex.emplace(mapgenie.markers[i].progressKey, MarkerRef{i});
    }
}

std::string MapDataStore::nearestUncollectedKey(const std::vector<std::string>& keys, double wx, double wy,
                                                double maxDist, double* outDist) {
    ensureKeyIndex();
    std::string best;
    double bestDist = maxDist;
    for (const auto& key : keys) {
        auto it = m_keyIndex.find(key);
        if (it == m_keyIndex.end() || mapgenie.markers[it->second.index].collectedCached) continue;
        const Marker& m = mapgenie.markers[it->second.index];
        const double dist = std::hypot(m.wx - wx, m.wy - wy);
        if (dist <= bestDist) {
            bestDist = dist;
            best = key;
        }
    }
    if (outDist && !best.empty()) *outDist = bestDist;
    return best;
}

std::string MapDataStore::nearestUncollectedKeyAlong(const std::vector<std::string>& keys,
                                                     const std::vector<std::pair<double, double>>& path,
                                                     double maxDist, double* outDist) {
    std::string best;
    double bestDist = maxDist;
    for (const auto& [wx, wy] : path) {
        double dist = 0.0;
        const std::string key = nearestUncollectedKey(keys, wx, wy, bestDist, &dist);
        if (!key.empty() && dist <= bestDist) {
            bestDist = dist;
            best = key;
        }
    }
    if (outDist && !best.empty()) *outDist = bestDist;
    return best;
}

std::string MapDataStore::nearestKeyAlong(const std::vector<std::string>& keys,
                                          const std::vector<std::pair<double, double>>& path, double wx, double wy,
                                          double maxFromPlayer, double maxDist, double* outDist) {
    ensureKeyIndex();
    std::string best;
    double bestDist = maxDist;
    for (const auto& key : keys) {
        auto it = m_keyIndex.find(key);
        if (it == m_keyIndex.end()) continue;
        const Marker& m = mapgenie.markers[it->second.index];
        if (std::hypot(m.wx - wx, m.wy - wy) > maxFromPlayer) continue;
        for (const auto& [px, py] : path) {
            const double dist = std::hypot(m.wx - px, m.wy - py);
            if (dist <= bestDist) {
                bestDist = dist;
                best = key;
            }
        }
    }
    if (outDist && !best.empty()) *outDist = bestDist;
    return best;
}

void MapDataStore::nearestUncollected(double wx, double wy, double maxDist,
                                      size_t maxCount, std::vector<NearbyMarker>& out, bool withCollected,
                                      int pinMode, const std::unordered_set<int64_t>* gameDupes,
                                      double offsetWx, double offsetWy, PinExclusions* exclusions) const {
    out.clear();
    if (exclusions) *exclusions = {};
    if (maxCount == 0 && !exclusions) return;
    std::vector<int> candidates;
    // World grid: only markers within the maxDist square can qualify.
    mapgenie.queryWorldRect(wx - maxDist - std::max(0.0, offsetWx), wy - maxDist - std::max(0.0, offsetWy),
                           wx + maxDist - std::min(0.0, offsetWx), wy + maxDist - std::min(0.0, offsetWy), candidates);
    for (int idx : candidates) {
        const Marker& m = mapgenie.markers[idx];
        if (m.catIndex < 0 || m.catIndex >= static_cast<int>(mapgenie.categories.size())) continue;
        const Category& cat = mapgenie.categories[m.catIndex];
        if (cat.name == kDiveTreasureCategory) continue;
        if (pinMode >= 0 && cat.pinMode != pinMode) continue;
        const bool filtered = !cat.enabled || (m.collectedCached && !withCollected);
        const bool duplicate = !filtered && Config::usesStockBlipDupes(pinMode) && gameDupes && gameDupes->contains(m.id);
        if (!exclusions && (filtered || duplicate)) continue;
        const double pinX = m.wx + (m.positionOverridden ? 0.0 : offsetWx);
        const double pinY = m.wy + (m.positionOverridden ? 0.0 : offsetWy);
        const double dist = std::hypot(pinX - wx, pinY - wy);
        if (dist > maxDist) continue;
        if (filtered) {
            if (exclusions) ++exclusions->filtered;
            continue;
        }
        if (duplicate) {
            if (exclusions) ++exclusions->dupes;
            continue;
        }
        if (maxCount == 0) continue;
        const CategoryGroup* group = cat.groupIndex >= 0 && cat.groupIndex < static_cast<int>(mapgenie.groups.size())
            ? &mapgenie.groups[cat.groupIndex] : nullptr;
        out.push_back({m.progressKey, pinX, pinY, dist, m.id, &cat, group, m.collectedCached, {idx}});
    }
    const auto nearer = [](const NearbyMarker& a, const NearbyMarker& b) {
        return a.dist != b.dist ? a.dist < b.dist : a.progressKey < b.progressKey;
    };
    if (out.size() > maxCount) {
        std::nth_element(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(maxCount), out.end(), nearer);
        out.resize(maxCount);
    }
    std::sort(out.begin(), out.end(), nearer);
}

MarkerRef MapDataStore::pickWaypointTarget(double wx, double wy, int pinMode,
                                              const std::unordered_set<int64_t>* gameDupes,
                                              double offsetWx, double offsetWy) const {
    std::vector<NearbyMarker> matches;
    // Include dimmed pins in the search so a waypoint on one cannot select an adjacent item.
    nearestUncollected(wx, wy, 20.0, 1, matches, true, pinMode, gameDupes, offsetWx, offsetWy);
    return matches.empty() || matches.front().collected ? MarkerRef{} : matches.front().ref;
}

int MapDataStore::markCollectedKeys(const std::vector<std::string>& keys, bool saveToDisk) {
    if (keys.empty()) return 0;
    ensureKeyIndex();
    int added = 0;
    for (const auto& key : keys) added += setCollectedKey(key, true);
    if (added > 0) {
        ++collectedRevision;
        if (saveToDisk) saveProgress();
    }
    return added;
}

int MapDataStore::setCollectedKey(const std::string& key, bool value) {
    if (isMeditationTutorial(key)) {
        const bool houseChanged = setCollectedPin(kJasonHouseMeditationKey, value);
        const bool portChanged = setCollectedPin(kPortGellhornMeditationKey, value);
        return houseChanged || portChanged;
    }
    const auto* copies = m_gameItems ? m_gameItems->readingCopies(key) : nullptr;
    if (!copies) return setCollectedPin(key, value);
    int changed = 0;
    for (const auto& copy : *copies) changed += setCollectedPin(copy, value);
    return changed;
}

bool MapDataStore::setCollectedPin(const std::string& key, bool value) {
    const auto it = m_keyIndex.find(key);
    if (it == m_keyIndex.end()) return false;
    progress.setTick(key, value);
    auto& marker = mapgenie.markers[it->second.index];
    if (marker.collectedCached == value) return false;
    marker.collectedCached = value;
    if (marker.countsForProgress && marker.catIndex >= 0 &&
        marker.catIndex < static_cast<int>(mapgenie.categories.size())) {
        auto& count = mapgenie.categories[marker.catIndex].collectedCount;
        count = std::max(0, count + (value ? 1 : -1));
    }
    return true;
}

bool MapDataStore::isCollected(const MarkerRef& ref) const {
    const Marker* m = getMarker(ref);
    return m && m->collectedCached;
}

const Marker* MapDataStore::getMarker(const MarkerRef& ref) const {
    if (!ref.valid()) return nullptr;
    const auto& ds = mapgenie;
    if (ref.index < 0 || ref.index >= static_cast<int>(ds.markers.size())) return nullptr;
    return &ds.markers[ref.index];
}

const Category* MapDataStore::getCategory(const MarkerRef& ref) const {
    const Marker* m = getMarker(ref);
    if (!m || m->catIndex < 0) return nullptr;
    const auto& ds = mapgenie;
    if (m->catIndex >= static_cast<int>(ds.categories.size())) return nullptr;
    return &ds.categories[m->catIndex];
}

}  // namespace lmap
