#include "map_data.h"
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
uint32_t parseHexRgb(const std::string& hex, uint32_t def = 0x38E8FF) {
    if (hex.empty()) return def;
    const char* p = hex.c_str();
    if (*p == '#') ++p;
    char* end = nullptr;
    unsigned long v = std::strtoul(p, &end, 16);
    if (end == p) return def;
    return static_cast<uint32_t>(v & 0xFFFFFFu);
}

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

bool Dataset::loadFromJson(const std::filesystem::path& path, MapSource src, const ProgressStore& progress) {
    source = src;
    loaded = false;
    const auto exact = src == MapSource::MapGenie
        ? loadExactPositions(path.parent_path() / "exact_positions.txt")
        : std::unordered_map<std::string, PositionOverride>{};
    groups.clear();
    categories.clear();
    catIdToIndex.clear();
    regions.clear();
    markers.clear();
    for (auto& cell : grid) cell.clear();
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
            g.source = src;
            g.name = jg.getString("name");
            g.wname = MapDataStore::utf8ToWide(g.name);
            g.rgb = parseHexRgb(jg.getString("color"), 0x38E8FF);
            g.expanded = false;
            int gIdx = static_cast<int>(groups.size());

            if (auto* jCats = jg.get("categories"); jCats && jCats->isArray()) {
                for (const auto& jc : jCats->arr) {
                    Category c;
                    c.id = static_cast<int>(jc.getInt("id"));
                    c.groupIndex = gIdx;
                    c.source = src;
                    c.name = jc.getString("name");
                    c.wname = MapDataStore::utf8ToWide(c.name);
                    c.rgb = parseHexRgb(jc.getString("color"), g.rgb);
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

    const char* prefix = (src == MapSource::Gamersky) ? "gs:" : "mg:";
    if (auto* jMarkers = root.get("markers"); jMarkers && jMarkers->isArray()) {
        markers.reserve(jMarkers->arr.size());
        for (const auto& jm : jMarkers->arr) {
            Marker m;
            m.id = jm.getInt("id");
            m.source = src;
            m.catId = static_cast<int>(jm.getInt("catId"));
            auto it = catIdToIndex.find(m.catId);
            if (it != catIdToIndex.end()) {
                m.catIndex = it->second;
            }
            m.progressKey = std::string(prefix) + std::to_string(m.id);
            m.title = jm.getString("title");
            m.wtitle = MapDataStore::utf8ToWide(m.title);
            m.titleLower = MapDataStore::toLowerAscii(m.title);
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

            int mIdx = static_cast<int>(markers.size());
            int gx = std::clamp(static_cast<int>(m.tx * kGridN), 0, kGridN - 1);
            int gy = std::clamp(static_cast<int>(m.ty * kGridN), 0, kGridN - 1);
            grid[gy * kGridN + gx].push_back(mIdx);

            m.collectedCached = progress.isCollected(m.progressKey);
            if (m.catIndex >= 0) {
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
    vh::log("Loaded %s: %zu groups, %zu categories, %zu markers, %zu regions",
            src == MapSource::Gamersky ? "Gamersky(ZH)" : "MapGenie(EN)",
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

    if (source == MapSource::Gamersky) {
        // Enable high-value groups/categories: 重要 & 收藏
        for (size_t gi = 0; gi < groups.size(); ++gi) {
            auto& g = groups[gi];
            if (g.name.find("重要") != std::string::npos ||
                g.name.find("收藏") != std::string::npos) {
                g.expanded = (gi == 0);
                for (int ci : g.categoryIndices) {
                    const auto& nm = categories[ci].name;
                    // Keep core collectibles & key spots enabled by default without flooding map
                    if (containsAny(nm, {"藏身处", "随机事件", "彩蛋", "出众载具", "改款武器",
                                         "收藏卡", "雕塑", "壁画", "火烈鸟", "达布隆", "冥想",
                                         "广告牌", "水下发现", "杂志", "Ahol", "街头艺术", "独特歌单"})) {
                        categories[ci].enabled = true;
                    }
                }
            }
        }
    } else {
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
        m.collectedCached = progress.isCollected(m.progressKey);
        if (m.catIndex >= 0 && m.collectedCached) {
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

void Dataset::queryRect(double minTx, double minTy, double maxTx, double maxTy, std::vector<int>& outIndices) const {
    outIndices.clear();
    if (!loaded) return;
    int gx0 = std::clamp(static_cast<int>(std::floor(minTx * kGridN)), 0, kGridN - 1);
    int gx1 = std::clamp(static_cast<int>(std::floor(maxTx * kGridN)), 0, kGridN - 1);
    int gy0 = std::clamp(static_cast<int>(std::floor(minTy * kGridN)), 0, kGridN - 1);
    int gy1 = std::clamp(static_cast<int>(std::floor(maxTy * kGridN)), 0, kGridN - 1);
    for (int gy = gy0; gy <= gy1; ++gy) {
        for (int gx = gx0; gx <= gx1; ++gx) {
            const auto& cell = grid[gy * kGridN + gx];
            for (int idx : cell) {
                const auto& m = markers[idx];
                if (m.tx >= minTx && m.tx <= maxTx && m.ty >= minTy && m.ty <= maxTy) {
                    outIndices.push_back(idx);
                }
            }
        }
    }
}

int MapDataStore::loadOwnIcons(const std::filesystem::path& path) {
    std::ifstream f(path);
    int served = 0;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream words(line);
        std::string source;
        int id = 0;
        IconRect r;
        if (!(words >> source >> id >> r.x >> r.y >> r.w >> r.h) || !r.valid() || r.x < 0 || r.y < 0) continue;
        if (source != "mg" && source != "gs") continue;
        Dataset& ds = source == "mg" ? mapgenie : gamersky;
        const auto it = ds.catIdToIndex.find(id);
        if (it == ds.catIdToIndex.end()) continue;
        ds.categories[it->second].ownRect = r;
        ++served;
    }
    return served;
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
    progressPath = baseDir / "progress.json";
    const ProgressLoad read = progress.load(progressPath);
    if (read == ProgressLoad::Damaged) {
        progressNotice = progress.collected.empty() ? ProgressNotice::Lost : ProgressNotice::Recovered;
        progressRecovered = static_cast<int>(progress.collected.size());
        vh::log("Progress: progress.json was damaged, a copy of it was kept beside it; %d marker(s) recovered", progressRecovered);
    } else if (read == ProgressLoad::Locked) {
        m_progressUnsaved = true;  // read, then saved, as soon as it can be
        vh::log("Progress: progress.json is held by another program, nothing is written over it");
    }
    bool ok1 = gamersky.loadFromJson(baseDir / "data" / "gamersky.json", MapSource::Gamersky, progress);
    bool ok2 = mapgenie.loadFromJson(baseDir / "data" / "mapgenie.json", MapSource::MapGenie, progress);
    vh::log("Own icons: %d categories", loadOwnIcons(baseDir / "data" / "arcade_icons.txt"));
    vh::log("Pin modes: %d categories", loadPinModes(baseDir / "data" / "pin_modes.txt"));
    filtersPath = baseDir / "filters.txt";
    if (loadFilters(filtersPath)) vh::log("Filters restored from filters.txt");
    presetsPath = baseDir / "presets.txt";
    if (loadPresets(presetsPath)) vh::log("Filter presets: %zu read from presets.txt", presets.size());
    return ok1 || ok2;
}

namespace {
const char* filterSourceName(MapSource src) {
    return src == MapSource::MapGenie ? "mapgenie" : "gamersky";
}

// "<source>\t<group>\t<category>", the name of a category in filters.txt and presets.txt
std::string filterKey(const Dataset& ds, const Category& c) {
    if (c.groupIndex < 0 || c.groupIndex >= static_cast<int>(ds.groups.size())) return {};
    return std::string(filterSourceName(ds.source)) + '\t' + ds.groups[c.groupIndex].name + '\t' + c.name;
}

std::vector<bool> shownCategories(const Dataset& ds) {
    std::vector<bool> shown;
    shown.reserve(ds.categories.size());
    for (const auto& c : ds.categories) shown.push_back(c.enabled);
    return shown;
}

// Printable characters only, no spaces around, at most kMaxPresetName
std::wstring cleanPresetName(const std::wstring& name) {
    std::wstring out;
    for (wchar_t c : name) if (c >= 32 && c != 127) out.push_back(c);
    const size_t first = out.find_first_not_of(L' ');
    if (first == std::wstring::npos) return {};
    out = out.substr(first, MapDataStore::kMaxPresetName);
    if (!out.empty() && IS_HIGH_SURROGATE(out.back())) out.pop_back();
    out.erase(out.find_last_not_of(L' ') + 1);
    return out;
}

bool sameName(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

// Written beside the file then swapped in, never left half written
template <typename Write>
bool writeTextFile(const std::filesystem::path& path, Write write) {
    std::ostringstream f;
    write(f);
    return writeWholeFile(path, f.str());
}
}  // namespace

bool MapDataStore::loadFilters(const std::filesystem::path& path) {
    std::string content;
    const FileRead read = readWholeFile(path, content, 1000);
    m_filtersLocked = read == FileRead::Locked;  // not read: never written over
    if (read != FileRead::Read) return false;
    std::istringstream f(content);
    std::map<std::string, bool> states;  // "<source>\t<group>\t<category>" -> shown
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> parts;
        size_t start = 0;
        for (size_t tab; (tab = line.find('\t', start)) != std::string::npos; start = tab + 1) {
            parts.push_back(line.substr(start, tab - start));
        }
        parts.push_back(line.substr(start));
        if (parts.size() != 4 || (parts[1] != "0" && parts[1] != "1")) continue;
        states[parts[0] + '\t' + parts[2] + '\t' + parts[3]] = parts[1] == "1";
    }
    for (Dataset* ds : {&gamersky, &mapgenie}) {
        const std::string prefix = std::string(filterSourceName(ds->source)) + '\t';
        for (auto& c : ds->categories) {
            if (c.groupIndex < 0 || c.groupIndex >= static_cast<int>(ds->groups.size())) continue;
            auto it = states.find(prefix + ds->groups[c.groupIndex].name + '\t' + c.name);
            if (it != states.end()) c.enabled = it->second;
        }
    }
    return true;
}

bool MapDataStore::saveFilters(const std::filesystem::path& path) const {
    if (m_filtersLocked) return false;
    return writeTextFile(path, [this](std::ostream& f) {
        f << "# LeonidaMap filters: <source> TAB <1 shown, 0 hidden> TAB <group> TAB <category>\n";
        for (const Dataset* ds : {&gamersky, &mapgenie}) {
            for (const auto& c : ds->categories) {
                if (c.groupIndex < 0 || c.groupIndex >= static_cast<int>(ds->groups.size())) continue;
                f << filterSourceName(ds->source) << '\t' << (c.enabled ? '1' : '0') << '\t'
                  << ds->groups[c.groupIndex].name << '\t' << c.name << '\n';
            }
        }
    });
}

bool MapDataStore::loadPresets(const std::filesystem::path& path) {
    presets.clear();
    std::string content;
    const FileRead read = readWholeFile(path, content, 1000);
    m_presetsLocked = read == FileRead::Locked;  // not read: never written over
    if (read != FileRead::Read) return false;
    std::istringstream f(content);
    std::map<std::string, std::pair<bool, size_t>> index;  // key -> (MapGenie, category index)
    for (const Dataset* ds : {&gamersky, &mapgenie}) {
        for (size_t i = 0; i < ds->categories.size(); ++i) {
            index[filterKey(*ds, ds->categories[i])] = {ds == &mapgenie, i};
        }
    }
    bool reading = false;  // false after a preset line that is not usable: its categories are skipped
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("preset\t", 0) == 0) {
            const std::wstring name = cleanPresetName(utf8ToWide(line.substr(7)));
            reading = !name.empty() && presets.size() < kMaxPresets;
            for (const auto& p : presets) reading = reading && !sameName(p.name, name);
            if (reading) {
                presets.push_back({name, std::vector<bool>(gamersky.categories.size()),
                                   std::vector<bool>(mapgenie.categories.size()), {}});
            }
        } else if (reading && std::count(line.begin(), line.end(), '\t') == 2) {
            const auto it = index.find(line);
            if (it == index.end()) presets.back().unknown.push_back(line);
            else (it->second.first ? presets.back().mapgenie : presets.back().gamersky)[it->second.second] = true;
        }
    }
    return true;
}

bool MapDataStore::savePresets(const std::filesystem::path& path) const {
    if (m_presetsLocked) return false;
    return writeTextFile(path, [this](std::ostream& f) {
        f << "# LeonidaMap filter presets: preset TAB <name>, then <source> TAB <group> TAB <category> for each one shown\n";
        for (const auto& p : presets) {
            f << "preset\t" << wideToUtf8(p.name) << '\n';
            for (const Dataset* ds : {&gamersky, &mapgenie}) {
                const auto& shown = ds == &mapgenie ? p.mapgenie : p.gamersky;
                for (size_t i = 0; i < ds->categories.size() && i < shown.size(); ++i) {
                    if (shown[i]) f << filterKey(*ds, ds->categories[i]) << '\n';
                }
            }
            for (const auto& key : p.unknown) f << key << '\n';
        }
    });
}

MapDataStore::PresetStored MapDataStore::storePreset(const std::wstring& rawName) {
    const std::wstring name = cleanPresetName(rawName);
    if (name.empty()) return PresetStored::Invalid;
    FilterPreset preset{name, shownCategories(gamersky), shownCategories(mapgenie), {}};
    for (auto& p : presets) {
        if (!sameName(p.name, name)) continue;
        p = std::move(preset);
        return PresetStored::Replaced;
    }
    if (presets.size() >= kMaxPresets) return PresetStored::Full;
    presets.push_back(std::move(preset));
    return PresetStored::Added;
}

bool MapDataStore::applyPreset(int idx) {
    if (idx < 0 || idx >= static_cast<int>(presets.size())) return false;
    const auto& p = presets[idx];
    for (size_t i = 0; i < gamersky.categories.size(); ++i) gamersky.categories[i].enabled = i < p.gamersky.size() && p.gamersky[i];
    for (size_t i = 0; i < mapgenie.categories.size(); ++i) mapgenie.categories[i].enabled = i < p.mapgenie.size() && p.mapgenie[i];
    return true;
}

bool MapDataStore::removePreset(int idx) {
    if (idx < 0 || idx >= static_cast<int>(presets.size())) return false;
    presets.erase(presets.begin() + idx);
    return true;
}

bool MapDataStore::presetShown(int idx) const {
    if (idx < 0 || idx >= static_cast<int>(presets.size())) return false;
    return presets[idx].gamersky == shownCategories(gamersky) && presets[idx].mapgenie == shownCategories(mapgenie);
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
    bool nowCollected = progress.toggle(m->progressKey);
    auto& ds = datasetFor(ref.source);
    if (ref.index >= 0 && ref.index < static_cast<int>(ds.markers.size())) {
        ds.markers[ref.index].collectedCached = nowCollected;
    }
    if (m->catIndex >= 0 && m->catIndex < static_cast<int>(ds.categories.size())) {
        ds.categories[m->catIndex].collectedCount += nowCollected ? 1 : -1;
        if (ds.categories[m->catIndex].collectedCount < 0) ds.categories[m->catIndex].collectedCount = 0;
    }
    saveProgress();
    return nowCollected;
}

bool MapDataStore::saveProgress(int tries) {
    std::lock_guard<std::mutex> lk(m_saveMtx);
    const bool saved = progress.save(progressPath, tries);
    if (progress.takeMerged()) {
        for (Dataset* ds : {&gamersky, &mapgenie}) ds->recountCollected(progress);
    }
    if (saved && m_saveFailures > 0) vh::log("Progress: saved again");
    if (!saved && m_saveFailures == 0) vh::log("Progress: progress.json could not be written, tried again every few seconds");
    m_saveFailures = saved ? 0 : m_saveFailures + 1;
    if (m_saveFailures == 3) progressNotice = ProgressNotice::NotSaved;  // not for a short hold by an antivirus
    m_progressUnsaved = !saved;
    return saved;
}

void MapDataStore::retryProgressSave() {
    if (m_progressUnsaved) saveProgress(1);  // again soon: the icons do not wait for it
}

void MapDataStore::ensureKeyIndex() {
    if (!m_keyIndex.empty()) return;
    for (const Dataset* ds : {&gamersky, &mapgenie}) {
        for (int i = 0; i < static_cast<int>(ds->markers.size()); ++i) {
            m_keyIndex.emplace(ds->markers[i].progressKey, MarkerRef{ds->source, i});
        }
    }
}

std::string MapDataStore::nearestUncollectedKey(const std::vector<std::string>& keys, double wx, double wy,
                                                double maxDist, double* outDist) {
    ensureKeyIndex();
    std::string best;
    double bestDist = maxDist;
    for (const auto& key : keys) {
        auto it = m_keyIndex.find(key);
        if (it == m_keyIndex.end() || datasetFor(it->second.source).markers[it->second.index].collectedCached) continue;
        const Marker& m = datasetFor(it->second.source).markers[it->second.index];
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
        const Marker& m = datasetFor(it->second.source).markers[it->second.index];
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

void MapDataStore::nearestUncollected(MapSource activeSource, double wx, double wy, double maxDist,
                                      size_t maxCount, std::vector<NearbyMarker>& out, bool withCollected,
                                      int pinMode, const std::unordered_set<int64_t>* gameDupes) const {
    out.clear();
    if (maxCount == 0) return;
    std::vector<int> candidates;
    for (const Dataset* ds : {&gamersky, &mapgenie}) {
        if (!ds->loaded || (activeSource != MapSource::Both && activeSource != ds->source)) continue;
        // World grid: only markers within the maxDist square can qualify.
        ds->queryWorldRect(wx - maxDist, wy - maxDist, wx + maxDist, wy + maxDist, candidates);
        for (int idx : candidates) {
            const Marker& m = ds->markers[idx];
            if (m.catIndex < 0 || m.catIndex >= static_cast<int>(ds->categories.size())) continue;
            if (!ds->categories[m.catIndex].enabled || (m.collectedCached && !withCollected)) continue;
            if (pinMode >= 0 && ds->categories[m.catIndex].pinMode != pinMode) continue;
            if (pinMode == Config::kServicesPinMode && ds->source == MapSource::MapGenie &&
                gameDupes && gameDupes->count(m.id)) continue;
            const double dist = std::hypot(m.wx - wx, m.wy - wy);
            if (dist > maxDist) continue;
            const Category& cat = ds->categories[m.catIndex];
            const CategoryGroup* group = cat.groupIndex >= 0 && cat.groupIndex < static_cast<int>(ds->groups.size())
                ? &ds->groups[cat.groupIndex] : nullptr;
            out.push_back({m.progressKey, m.wx, m.wy, dist, m.id, &cat, group, m.collectedCached, {ds->source, idx}});
        }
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

MarkerRef MapDataStore::pickWaypointTarget(MapSource activeSource, double wx, double wy, int pinMode,
                                              const std::unordered_set<int64_t>* gameDupes) const {
    std::vector<NearbyMarker> matches;
    // Include dimmed pins in the search so a waypoint on one cannot select an adjacent item.
    nearestUncollected(activeSource, wx, wy, 20.0, 1, matches, true, pinMode, gameDupes);
    return matches.empty() || matches.front().collected ? MarkerRef{} : matches.front().ref;
}

int MapDataStore::markCollectedKeys(const std::vector<std::string>& keys, bool saveToDisk) {
    if (keys.empty()) return 0;
    ensureKeyIndex();
    int added = 0;
    for (const auto& key : keys) {
        auto it = m_keyIndex.find(key);
        if (it == m_keyIndex.end() || datasetFor(it->second.source).markers[it->second.index].collectedCached) continue;
        progress.collected.insert(key);
        auto& ds = datasetFor(it->second.source);
        ds.markers[it->second.index].collectedCached = true;
        const int catIndex = ds.markers[it->second.index].catIndex;
        if (catIndex >= 0 && catIndex < static_cast<int>(ds.categories.size())) {
            ds.categories[catIndex].collectedCount++;
        }
        ++added;
    }
    if (added > 0 && saveToDisk) saveProgress();
    return added;
}

bool MapDataStore::isCollected(const MarkerRef& ref) const {
    const Marker* m = getMarker(ref);
    return m && m->collectedCached;
}

const Marker* MapDataStore::getMarker(const MarkerRef& ref) const {
    if (!ref.valid()) return nullptr;
    const auto& ds = datasetFor(ref.source);
    if (ref.index < 0 || ref.index >= static_cast<int>(ds.markers.size())) return nullptr;
    return &ds.markers[ref.index];
}

const Category* MapDataStore::getCategory(const MarkerRef& ref) const {
    const Marker* m = getMarker(ref);
    if (!m || m->catIndex < 0) return nullptr;
    const auto& ds = datasetFor(ref.source);
    if (m->catIndex >= static_cast<int>(ds.categories.size())) return nullptr;
    return &ds.categories[m->catIndex];
}

void MapDataStore::search(MapSource activeSource, const std::string& utf8Query,
                          double playerWx, double playerWy, bool hideCollected,
                          std::vector<MarkerRef>& outResults, size_t maxResults, const std::wstring& locale) const {
    outResults.clear();
    std::string q = toLowerAscii(utf8Query);
    if (q.empty()) return;
    // Texts of the interface language: accent- and case-blind, with the language's locale
    const std::wstring localQuery = locale.empty() ? std::wstring{} : utf8ToWide(q);
    auto matchLocal = [&](const std::wstring& text) {
        if (localQuery.empty() || text.empty()) return -1;
        return FindNLSStringEx(locale.c_str(), FIND_FROMSTART | NORM_IGNORECASE | NORM_IGNORENONSPACE,
                               text.c_str(), static_cast<int>(text.size()),
                               localQuery.c_str(), static_cast<int>(localQuery.size()),
                               nullptr, nullptr, nullptr, 0);
    };

    struct Scored {
        MarkerRef ref;
        int score;
        double dist;
    };
    std::vector<Scored> hits;

    auto scanDataset = [&](const Dataset& ds) {
        if (!ds.loaded) return;
        for (int i = 0; i < static_cast<int>(ds.markers.size()); ++i) {
            const auto& m = ds.markers[i];
            if (hideCollected && m.collectedCached) continue;
            int score = 0;
            const auto titleMatch = m.titleLower.find(q);
            const int localTitleMatch = matchLocal(m.wtitleLocal);
            if (titleMatch != std::string::npos || localTitleMatch >= 0) {
                score = (titleMatch == 0 || localTitleMatch == 0) ? 3 : 2;
            } else if (m.catIndex >= 0 && (toLowerAscii(ds.categories[m.catIndex].name).find(q) != std::string::npos ||
                                          matchLocal(ds.categories[m.catIndex].wnameLocal) >= 0)) {
                score = 2;
            } else if ((!m.desc.empty() && toLowerAscii(m.desc).find(q) != std::string::npos) ||
                       matchLocal(m.wdescLocal) >= 0) {
                score = 1;
            }
            if (score > 0) {
                double d = std::hypot(m.wx - playerWx, m.wy - playerWy);
                hits.push_back({{ds.source, i}, score, d});
            }
        }
    };

    if (activeSource == MapSource::Gamersky || activeSource == MapSource::Both) scanDataset(gamersky);
    if (activeSource == MapSource::MapGenie || activeSource == MapSource::Both) scanDataset(mapgenie);

    std::sort(hits.begin(), hits.end(), [](const Scored& a, const Scored& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.dist < b.dist;
    });

    if (hits.size() > maxResults) hits.resize(maxResults);
    outResults.reserve(hits.size());
    for (const auto& h : hits) outResults.push_back(h.ref);
}

void MapDataStore::totalsFor(MapSource activeSource, int& outCollected, int& outTotal) const {
    outCollected = 0;
    outTotal = 0;
    auto addDs = [&](const Dataset& ds) {
        for (const auto& c : ds.categories) {
            outTotal += c.totalCount;
            outCollected += c.collectedCount;
        }
    };
    if (activeSource == MapSource::Gamersky || activeSource == MapSource::Both) addDs(gamersky);
    if (activeSource == MapSource::MapGenie || activeSource == MapSource::Both) addDs(mapgenie);
}

void MapDataStore::trackerEntries(MapSource activeSource, std::vector<TrackerEntry>& out,
                                  int& outCollected, int& outTotal) const {
    out.clear();
    outCollected = 0;
    outTotal = 0;
    auto addDs = [&](const Dataset& ds) {
        if (!ds.loaded) return;
        for (int gi = 0; gi < static_cast<int>(ds.groups.size()); ++gi) {
            TrackerEntry e{ds.source, gi, -1, 0, 0};
            for (int ci : ds.groups[gi].categoryIndices) {
                const auto& c = ds.categories[ci];
                if (!c.enabled || c.totalCount <= 0) continue;
                if (e.catIdx < 0) e.catIdx = ci;
                e.total += c.totalCount;
                e.collected += std::min(c.collectedCount, c.totalCount);
            }
            if (e.catIdx < 0) continue;
            out.push_back(e);
            outTotal += e.total;
            outCollected += e.collected;
        }
    };
    if (activeSource == MapSource::Gamersky || activeSource == MapSource::Both) addDs(gamersky);
    if (activeSource == MapSource::MapGenie || activeSource == MapSource::Both) addDs(mapgenie);

    auto rank = [](const TrackerEntry& e) {
        if (e.collected >= e.total) return 2;
        return e.collected > 0 ? 0 : 1;
    };
    std::stable_sort(out.begin(), out.end(),
                     [&](const TrackerEntry& a, const TrackerEntry& b) { return rank(a) < rank(b); });
}

}  // namespace lmap
