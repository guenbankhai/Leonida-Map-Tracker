#include <windows.h>
#include <vise/game_ui.hpp>
#include <algorithm>
#include <cstddef>
#include <bit>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "blip_pool_win.h"
#include "game_build.h"
#include "game_sync.h"
#include "overlay_window.h"
#include "shared_state.h"
#include "teleport_plan.h"
#include "update_check.h"
#include "vicehook_dyn.h"

namespace {

HMODULE g_module = nullptr;
lmap::SharedBridge g_bridge;
lmap::OverlayWindow g_overlay;
std::atomic<bool> g_registered{false};

std::filesystem::path resolvePluginDataDir(HMODULE mod) {
    wchar_t pathBuf[MAX_PATH * 2] = {};
    DWORD len = GetModuleFileNameW(mod, pathBuf, static_cast<DWORD>(std::size(pathBuf)));
    std::filesystem::path modPath = (len > 0) ? std::filesystem::path(pathBuf) : std::filesystem::current_path();
    // Share the LeonidaMap data/icons/progress folder beside the .asi!
    return modPath.parent_path() / "LeonidaMap";
}

void onViceHookKey(DWORD key, WORD /*repeats*/, BYTE /*scanCode*/, BOOL /*isExtended*/,
                   BOOL /*isWithAlt*/, BOOL wasDownBefore, BOOL isUpNow) {
    if (isUpNow || wasDownBefore || g_bridge.shutdownRequested.load(std::memory_order_relaxed)) return;
    if (g_bridge.typingText.load(std::memory_order_acquire)) return;
    const auto& cfg = g_overlay.config();
    if (cfg.menuKey != 0 && key == cfg.menuKey) {
        g_bridge.toggleMenuRequested.store(true, std::memory_order_release);
    } else if (cfg.overlayToggleKey != 0 && key == cfg.overlayToggleKey) {
        g_bridge.toggleOverlayRequested.store(true, std::memory_order_release);
    } else if (g_bridge.nativeMapOpen.load(std::memory_order_relaxed) &&
               !g_bridge.menuOpen.load(std::memory_order_relaxed)) {
        if (cfg.quickCollectKey != 0 && key == cfg.quickCollectKey) {
            g_bridge.quickCollectRequested.store(true, std::memory_order_release);
        } else if (cfg.quickTeleportKey != 0 && key == cfg.quickTeleportKey) {
            g_bridge.quickTeleportRequested.store(key, std::memory_order_release);
        } else if (cfg.quickSourceKey != 0 && key == cfg.quickSourceKey) {
            g_bridge.quickSourceRequested.store(true, std::memory_order_release);
        } else if (key == VK_OEM_4) {
            g_bridge.syncDelayNudge.fetch_sub(1, std::memory_order_relaxed);
        } else if (key == VK_OEM_6) {
            g_bridge.syncDelayNudge.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

// Teleport spread over several ticks: the player is held in the air, frozen, until the ground of the
// destination is loaded. No ground found: back to where they were, never dropped or left under the map.
// Invincibility is left alone on purpose: switching it off at the end would undo a trainer's god mode.
struct ActiveTeleport {
    enum class Phase { None, Going, Returning };
    Phase phase = Phase::None;
    lmap::TeleportRequest req{};
    lmap::TeleportWait wait;
    vh::Entity target{};
    vh::Vector3 origin{};
    vh::Vector3 hold{};
    bool hasVelocity = false;
    bool hasWater = false;
    bool groundWorks = false;    // the ground function answered where the player stood
    lmap::TeleportFloor floor{};
    uint64_t watchNextMs = 0;
    uint64_t watchUntilMs = 0;

    bool active() const { return phase != Phase::None; }
};

constexpr float kTeleportHoldZ = 150.0f;  // clears the roofs; from much higher the ground does not load

constexpr uint64_t kWaterCheckIntervalMs = 1500;
constexpr uint64_t kWaterCheckTimeoutMs = 5000;

void moveTeleportTarget(const ActiveTeleport& tp, const vh::Vector3& pos) {
    using namespace vh::natives;
    setEntityCoordsNoOffset(tp.target, pos, FALSE, FALSE, FALSE, 0.0f);
    if (tp.hasVelocity) vh::invoke<void>(vh::natives::ID_SET_ENTITY_VELOCITY, tp.target, vh::Vector3{});
}

void releaseTeleport(ActiveTeleport& tp) {
    using namespace vh::natives;
    if (tp.target.valid() && doesEntityExist(tp.target)) freezeEntityPosition(tp.target, FALSE);
    tp.phase = ActiveTeleport::Phase::None;
}

lmap::TeleportFloor probeFloor(const vh::Vector3& where, bool askWater) {
    using namespace vh::natives;
    lmap::TeleportFloor floor;
    if (askWater) {
        for (float hz : {kTeleportHoldZ, 2.0f}) {
            alignas(16) uint64_t out[2] = {};  // the native writes a float through the pointer
            const vh::Vector3 at{where.x, where.y, hz, 0.0f};
            if (vh::invoke<BOOL>(ID_GET_WATER_HEIGHT_NO_WAVES, at, reinterpret_cast<uint64_t>(out)) == FALSE) continue;
            std::memcpy(&floor.waterZ, out, sizeof(float));
            floor.hasWater = std::isfinite(floor.waterZ) && std::fabs(floor.waterZ) < 500.0f;
            if (floor.hasWater) break;
        }
    }
    for (float hz : {600.0f, 350.0f, 180.0f, 90.0f, 45.0f, 20.0f, 5.0f}) {
        float gz = 0.0f;
        vh::Vector3 normal{};
        const vh::Vector3 probe{where.x, where.y, hz, 0.0f};
        if (getGroundZAndNormal(probe, &gz, &normal) && std::isfinite(gz)) {
            floor.hasGround = true;
            floor.groundZ = gz;
            break;
        }
    }
    return floor;
}

void startTeleport(ActiveTeleport& tp, const lmap::TeleportRequest& req) {
    using namespace vh::natives;
    vh::Ped ped = playerPedId();
    if (!ped.valid() || !doesEntityExist(ped) || !vh::nativeAvailable(ID_GET_GROUND_Z_AND_NORMAL)) {
        vh::notify(req.notReadyText.c_str());
        return;
    }

    vh::Entity target = ped;
    if (isPedSittingInAnyVehicle(ped)) {
        vh::Vehicle veh = getVehiclePedIsUsing(ped, FALSE);
        if (veh.valid() && doesEntityExist(veh)) {
            target = veh;
        }
    }

    const vh::Vector3 origin = getEntityCoords(target, FALSE);
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z)) {
        vh::notify(req.notReadyText.c_str());
        return;
    }
    // Asked where the player stands, which is loaded. No answer there and no water either: the function is
    // out of order, and water alone at the destination would prove nothing. At sea the last answer holds.
    const bool hasWater = vh::nativeAvailable(ID_GET_WATER_HEIGHT_NO_WAVES);
    const lmap::TeleportFloor here = probeFloor(origin, hasWater);
    const bool atSea = here.hasWater && std::fabs(origin.z - here.waterZ) < 3.0f;
    const bool groundWorks = here.hasGround || (atSea && tp.groundWorks);

    tp = ActiveTeleport{};
    tp.groundWorks = groundWorks;
    tp.phase = ActiveTeleport::Phase::Going;
    tp.req = req;
    tp.target = target;
    tp.origin = origin;
    tp.hold = vh::Vector3{static_cast<float>(req.wx), static_cast<float>(req.wy), kTeleportHoldZ, 0.0f};
    tp.hasVelocity = vh::nativeAvailable(ID_SET_ENTITY_VELOCITY);
    tp.hasWater = hasWater;
    tp.wait.start(GetTickCount64());
    freezeEntityPosition(target, TRUE);
    requestCollisionAtCoord(tp.hold);
    moveTeleportTarget(tp, tp.hold);
}

void tickTeleport(ActiveTeleport& tp) {
    using namespace vh::natives;
    if (!tp.target.valid() || !doesEntityExist(tp.target)) {
        tp.phase = ActiveTeleport::Phase::None;
        return;
    }

    const bool going = tp.phase == ActiveTeleport::Phase::Going;
    const uint64_t nowMs = GetTickCount64();
    const auto action = tp.wait.tick(nowMs, hasCollisionLoadedAroundEntity(tp.target) != FALSE);
    if (action == lmap::TeleportWait::Action::Wait) return;

    if (!going) {  // back at the start: its ground is there again, or will not come
        releaseTeleport(tp);
        vh::notify(tp.req.failedText.c_str());
        return;
    }

    const bool finalProbe = action == lmap::TeleportWait::Action::FinalProbe;
    const lmap::TeleportFloor sample = probeFloor(tp.hold, tp.hasWater);
    auto& floor = tp.floor;
    if (sample.hasGround) {
        floor.hasGround = true;
        floor.groundZ = sample.groundZ;
    }
    if (sample.hasWater) {
        floor.hasWater = true;
        floor.waterZ = sample.waterZ;
    }
    float finalZ = 0.0f;
    const bool arrived = lmap::teleportArrivalZ(floor, tp.groundWorks && finalProbe, finalZ);
    if (!arrived && !finalProbe) return;
    vh::log("Teleport to (%.0f, %.0f): %s after %llu ms, collision %d ticks, ground %s %.1f, water %s %.1f, ground function %s",
            tp.hold.x, tp.hold.y, arrived ? "arrived" : "given up",
            static_cast<unsigned long long>(tp.wait.elapsedMs(nowMs)), tp.wait.loadedTicks(),
            floor.hasGround ? "yes" : "no", floor.groundZ, floor.hasWater ? "yes" : "no", floor.waterZ,
            tp.groundWorks ? "ok" : "silent");
    if (arrived) {
        moveTeleportTarget(tp, vh::Vector3{tp.hold.x, tp.hold.y, finalZ, 0.0f});
        releaseTeleport(tp);
        if (!floor.hasGround) {
            tp.watchNextMs = nowMs + kWaterCheckIntervalMs;
            tp.watchUntilMs = nowMs + kWaterCheckTimeoutMs;
        }
        if (!g_overlay.config().gamePins) {
            vh::notify(lmap::formatTeleportDone(tp.req.doneFormat, tp.req.label, tp.hold.x, tp.hold.y, finalZ).c_str());
        }
        return;
    }

    tp.phase = ActiveTeleport::Phase::Returning;
    tp.wait.start(nowMs);
    requestCollisionAtCoord(tp.origin);
    moveTeleportTarget(tp, tp.origin);
}

// Lifts the player back up if the land they were put under at last loads.
void watchLanding(ActiveTeleport& tp) {
    using namespace vh::natives;
    const uint64_t nowMs = GetTickCount64();
    if (nowMs < tp.watchNextMs) return;
    if (nowMs > tp.watchUntilMs || !tp.target.valid() || !doesEntityExist(tp.target)) {
        tp.watchUntilMs = 0;
        return;
    }
    const vh::Vector3 at = getEntityCoords(tp.target, FALSE);
    if (std::hypot(at.x - tp.hold.x, at.y - tp.hold.y) > 25.0f) {  // gone on their way
        tp.watchUntilMs = 0;
        return;
    }
    tp.watchNextMs = nowMs + kWaterCheckIntervalMs;
    const lmap::TeleportFloor floor = probeFloor(at, false);
    if (!lmap::teleportSankUnderGround(floor, at.z)) return;
    moveTeleportTarget(tp, vh::Vector3{at.x, at.y, floor.groundZ + 1.2f, 0.0f});
    tp.watchUntilMs = 0;
    vh::log("Teleport: ground %.1f found above the player (%.1f), lifted onto it", floor.groundZ, at.z);
}

// Game pins: the icons the overlay thread cut, made map sprites of the game through VISE's game UI table
// (vise_core.dll), a few per tick on this script thread. Re-adding a slot's name with another picture
// gives it a new version under the same hash; the same picture again takes its old version back.
class PinIconMaker {
public:
    void tick(uint64_t ticks) {
        if (g_bridge.takePinIconsAsked(m_asked, m_icons)) {
            m_next = 0;
            m_sprites.clear();
            m_askedTick = ticks;
        }
        if (m_asked == 0 || m_next > m_icons.size()) return;
        if (!m_ui.available && !m_gaveUp && ticks % 30 == 0) fetchTable();
        if (!m_ui.map_sprite_add && !m_icons.empty()) {
            if (!m_gaveUp && ticks - m_askedTick <= 600) return;
            if (!m_gaveUp) vh::log("Game pins: VISE's game UI table is not available, pins without MapGenie icons");
            m_gaveUp = true;  // no VISE here: the pins keep the game's icon
            m_next = m_icons.size();
        }
        for (int made = 0; made < 8 && m_next < m_icons.size(); ++made) {
            const auto& icon = m_icons[m_next++];
            if (m_full) continue;
            const std::string name = "lmt_pin_" + std::to_string(icon.slot);
            vise_gameui_map_sprite_v1 sprite{};
            sprite.size = sizeof(sprite);
            sprite.name = name.c_str();
            sprite.rgba = icon.rgba.data();
            sprite.width = static_cast<uint32_t>(icon.width);
            sprite.height = static_cast<uint32_t>(icon.height);
            sprite.shape = VISE_GAMEUI_MAP_SPRITE_FRAME_NONE;
            uint32_t hash = 0;
            const vise_status_t status = m_ui.map_sprite_add(m_ui.ctx, &sprite, &hash);
            if (status != VISE_OK || hash == 0) {
                vh::log("Game pins: sprite %s refused (%d)", name.c_str(), static_cast<int>(status));
                m_full = status == VISE_ERR_OUT_OF_MEMORY;
                continue;
            }
            for (int id : icon.catIds) m_sprites[id] = hash;
        }
        if (m_next == m_icons.size()) finish();
    }

    bool hasStyleApi() {
        if (!m_ui.available) fetchTable();
        return m_ui.size >= offsetof(vise_gameui_api_v1, map_style_remove) + sizeof(m_ui.map_style_remove) &&
               m_ui.map_style_add && m_ui.map_style_remove;
    }

    uint32_t dimStyle(uint32_t parent, uint32_t sprite) {
        // Categories using the same sprite slot and parent share a look, even across modes.
        const auto [it, added] = m_dimStyles.try_emplace({parent, sprite}, 0u);
        if (!added) return it->second;
        const std::string name = "lmt_dim_" + std::to_string(parent) + "_" + std::to_string(sprite);
        vise_gameui_map_style_v1 style{};
        style.size = sizeof(style);
        style.flags = VISE_GAMEUI_MAP_STYLE_SPRITE_COLOR;
        style.name = name.c_str();
        style.parent_style = parent;
        style.sprite = sprite;
        style.sprite_color = 0x666666;  // VISE only accepts 24-bit RGB
        const auto status = m_ui.map_style_add(m_ui.ctx, &style, &it->second);
        if (status != VISE_OK || it->second == 0) {
            it->second = 0;
            vh::log("Game pins: hiding collected pins for %s, VISE refused the style (%d)",
                    name.c_str(), static_cast<int>(status));
        }
        return it->second;
    }

    void releaseDimStyles() {
        for (const auto& entry : m_dimStyles) {
            if (entry.second) m_ui.map_style_remove(m_ui.ctx, entry.second);
        }
        m_dimStyles.clear();
    }

private:
    void fetchTable() {
        using GetGameUi = int(VISE_CALL*)(void*, uint32_t);
        const HMODULE core = GetModuleHandleW(L"vise_core.dll");
        const auto get = core ? reinterpret_cast<GetGameUi>(GetProcAddress(core, "vise_core_get_gameui_api")) : nullptr;
        vise_gameui_api_v1 ui{};
        if (!get || !get(&ui, sizeof(ui)) || !ui.available) return;
        if (ui.size < offsetof(vise_gameui_api_v1, map_sprite_add) + sizeof(ui.map_sprite_add)) {
            ui.map_sprite_add = nullptr;
        }
        m_ui = ui;
        vh::log("Game pins: VISE game UI table found (%u bytes)", ui.size);
    }
    void finish() {
        vh::log("Game pins: %zu of %zu icons made, for %zu categories", m_next, m_icons.size(), m_sprites.size());
        g_bridge.setPinIconsMade(m_asked, std::move(m_sprites));
        m_sprites.clear();
        m_next = m_icons.size() + 1;
    }

    vise_gameui_api_v1 m_ui{};
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> m_dimStyles;
    bool m_gaveUp = false;
    bool m_full = false;
    uint64_t m_asked = 0;
    uint64_t m_askedTick = 0;
    std::vector<lmap::SharedBridge::PinIcon> m_icons;
    size_t m_next = 0;
    std::unordered_map<int, uint32_t> m_sprites;
};
PinIconMaker g_pinIcons;

uint32_t joaat(const std::string& text) {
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

// Minimap blips: a game blip follows each wanted marker, with its current collected look.
struct LiveBlip {
    int handle = 0;
    uint64_t targetId = 0;
    bool dimmed = false;
    int64_t mapGenieId = 0;
};

void removeBlip(int handle) {
    // REMOVE_BLIP takes the address of the handle and zeroes it
    alignas(16) uint64_t handleSlot[2] = {static_cast<uint32_t>(handle), 0};
    vh::invoke<void>(vh::natives::ID_REMOVE_BLIP, reinterpret_cast<uint64_t>(handleSlot));
}

bool blipExists(int handle) {
    return handle != 0 && vh::invoke<int>(vh::natives::ID_DOES_BLIP_EXIST, static_cast<uint64_t>(static_cast<uint32_t>(handle))) != 0;
}

// VISE's 1.0.2.1 ABI audit confirms a packed Vector3 plus an area hash, returning a bool.
// rage.tools found 0x36548962 in the game's calls to the FOW query.
constexpr uint64_t kIsLocationRevealedInFowArea = 0x7F9AA9034D23A7FBull;
constexpr uint32_t kFowArea = 0x36548962u;

class TargetMarkerTracker {
public:
    void update(lmap::SharedBridge& bridge, lmap::PlayerTelemetry& tel, uint64_t mapCloses) {
        using namespace vh::natives;
        if (!m_available || !bridge.targetMarkerEnabled.load(std::memory_order_relaxed) ||
            bridge.nativeMapOpen.load(std::memory_order_relaxed) || !tel.valid || tel.screenFadedOut) {
            m_waypoint = {};
            m_waypointDue = m_groundDue = 0;
            m_ground.reset();
            return;
        }

        const auto now = GetTickCount64();
        if (now >= m_waypointDue || m_mapCloses != mapCloses) {
            m_mapCloses = mapCloses;
            m_waypointDue = now + 1000;
            m_waypoint = {};
            if (isWaypointActive()) {
                const auto pos = getWaypointCoords();
                if (std::isfinite(pos.x) && std::isfinite(pos.y)) m_waypoint = {pos.x, pos.y, true};
            }
        }
        tel.waypoint = m_waypoint;
        if (!m_waypoint.active) return;

        uint64_t revision = 0;
        const auto target = bridge.readTargetMarker(revision);
        if (!target || target->waypoint != m_waypoint) return;
        if (m_revision != revision) {
            m_revision = revision;
            m_groundDue = 0;
            m_ground.reset();
        }

        constexpr double range = 150.0;
        const double horizontal = std::hypot(target->x - tel.wx, target->y - tel.wy);
        if (horizontal > range) return;

        vh::Vector3 world{static_cast<float>(target->x), static_cast<float>(target->y), 0.0f};
        if (target->z) {
            world.z = static_cast<float>(*target->z);
        } else {
            if (now >= m_groundDue) {
                m_groundDue = now + 1000;
                m_ground.reset();
                if (m_hasGround && std::isfinite(tel.wz)) {
                    for (float lift : {2.0f, 15.0f, 45.0f}) {
                        world.z = static_cast<float>(tel.wz) + lift;
                        float z = 0.0f;
                        if (getGroundZAndNormal(world, &z, nullptr) && std::isfinite(z)) {
                            m_ground = z;
                            break;
                        }
                    }
                }
            }
            if (!m_ground) return;
            world.z = *m_ground;
        }

        const double distance = std::hypot(horizontal, world.z - tel.wz);
        if (!std::isfinite(distance) || distance > range) return;
        float x = -1.0f, y = -1.0f;
        if (getScreenCoordFromWorldCoord(world, &x, &y) && x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f) {
            tel.targetMarker = {revision, x, y, static_cast<float>(distance), true};
        }
    }

private:
    const bool m_available = vh::nativeAvailable(vh::natives::ID_IS_WAYPOINT_ACTIVE) &&
                             vh::nativeAvailable(vh::natives::ID_GET_WAYPOINT_COORDS) &&
                             vh::nativeAvailable(vh::natives::ID_GET_SCREEN_COORD_FROM_WORLD_COORD);
    const bool m_hasGround = vh::nativeAvailable(vh::natives::ID_GET_GROUND_Z_AND_NORMAL);
    ULONGLONG m_waypointDue = 0, m_groundDue = 0;
    uint64_t m_mapCloses = 0, m_revision = 0;
    lmap::TargetWaypoint m_waypoint;
    std::optional<float> m_ground;
};

void logFowProbe(std::ostream& out, const lmap::PlayerTelemetry& tel) {
    struct Point {
        const char* name;
        float dx, dy;
    };
    constexpr Point points[] = {{"player", 0, 0}, {"+X", 3000, 0}, {"-X", -3000, 0},
                                {"+Y", 0, 3000}, {"-Y", 0, -3000}};
    for (const auto& point : points) {
        const vh::Vector3 at{static_cast<float>(tel.wx) + point.dx, static_cast<float>(tel.wy) + point.dy,
                             static_cast<float>(tel.wz), 0.0f};
        const bool revealed = vh::invoke<bool>(kIsLocationRevealedInFowArea, at, kFowArea);
        out << "# FOW " << point.name << " (" << at.x << ", " << at.y << ", " << at.z << "): "
            << (revealed ? "revealed" : "unrevealed") << '\n';
    }
}

// What the mod changed in the game. Not inside the script: ViceHook ends it where it waits.
ActiveTeleport g_teleport;
std::vector<LiveBlip> g_blips;
std::vector<int> g_catalogBlips;

// On the script thread, waits for nothing: before ViceHook unloads the plugin, or when another copy takes over.
void leaveGame() {
    g_bridge.shutdownRequested.store(true, std::memory_order_release);  // the overlay thread ends by itself
    if (g_teleport.active()) {  // not left frozen, nor dropped from the sky
        moveTeleportTarget(g_teleport, g_teleport.origin);
        releaseTeleport(g_teleport);
    }
    for (const auto& b : g_blips) if (blipExists(b.handle)) removeBlip(b.handle);
    for (const int handle : g_catalogBlips) if (blipExists(handle)) removeBlip(handle);
    g_blips.clear();
    g_catalogBlips.clear();
    g_pinIcons.releaseDimStyles();
}

void scriptMain() {
    using namespace vh::natives;
    uint64_t ticks = 0;

    // After a plugin reload the old copy may need a moment to finish its last save
    for (int waited = 0; !g_overlay.claimInstance(); ++waited) {
        if (waited == 0) vh::log("Another copy of the map mod is running: it is asked to stop, this one starts after it");
        if (waited == 100) vh::log("The other copy of the map mod is still running: this one stays off meanwhile");
        lmap::SingleInstance::askOtherToStop();
        vh::wait(waited < 100 ? 50 : 1000);
    }
    // This code stays in memory until the game ends: its overlay thread may outlive an unload
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&scriptMain), &pinned);

    g_bridge.gameBase = vh::api().getGameBase ? vh::api().getGameBase() : nullptr;
    g_bridge.gameVersion = vh::api().getGameVersion ? vh::api().getGameVersion() : 0u;

    auto dataDir = resolvePluginDataDir(g_module);
    vh::log("Initializing LeonidaNativeMap v%s (base=0x%llX build=%u data=%s)",
            lmap::kVersion,
            reinterpret_cast<unsigned long long>(g_bridge.gameBase),
            g_bridge.gameVersion,
            lmap::MapDataStore::wideToUtf8(dataDir.wstring()).c_str());
    g_overlay.start(g_module, dataDir, &g_bridge);

    bool hasCamRot = vh::nativeAvailable(ID_GET_GAMEPLAY_CAM_ROT);
    bool hasFade   = vh::nativeAvailable(ID_IS_SCREEN_FADED_OUT);
    bool hasSpeed  = vh::nativeAvailable(ID_GET_ENTITY_SPEED);
    bool hasInVeh  = vh::nativeAvailable(ID_IS_PED_SITTING_IN_ANY_VEHICLE);

    // Collectibles the game can be asked about directly (cards, flamingos, book swaps).
    // Only on the build whose native table was checked, a few items per tick, repeated
    // so that pickups made during play get ticked too.
    constexpr uint32_t kSyncBuild = lmap::kKnownGameBuild;
    std::vector<uint32_t> scanHashes;
    std::vector<bool> scanByPosition;  // 'p' items: reported with the player position, never from the first pass
    std::vector<bool> scanReported;
    // Category counters (kind 'n'): the game counts finds per category, so a find whose id is
    // not in the table still shows there. When a counter rises by more than the known ids of
    // its category explain, the overlay ticks the nearest uncollected marker of the pool.
    struct CategoryCounter {
        uint32_t category = 0;
        std::string pool;
        int unexplained = 0;      // found in the category minus known ids found, as last settled
        bool pending = false;     // a rise seen at the end of the previous pass, to be confirmed
        double pendingWx = 0.0;
        double pendingWy = 0.0;
        int poolSize = 0;         // markers of the pool
        bool completeSent = false;  // whole category found: every marker of the pool reported once
    };
    const bool hasCategoryTotal = vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES);
    std::vector<CategoryCounter> counters;
    std::vector<uint32_t> scanCategory;
    {
        lmap::GameItemMap gameItems;
        if (g_bridge.gameVersion == kSyncBuild && vh::nativeAvailable(ID_COLLECTABLE_GET_NUM_FOUND) &&
            gameItems.load(dataDir / "data" / "game_items.txt")) {
            for (const auto& item : gameItems.items()) {
                if (item.kind == 'c' || item.kind == 's' || item.kind == 'p') {
                    scanHashes.push_back(item.hash);
                    scanByPosition.push_back(item.kind == 'p');
                }
            }
            scanReported.assign(scanHashes.size(), false);
            scanCategory.assign(scanHashes.size(), 0u);
            if (vh::nativeAvailable(ID_COLLECTABLE_GET_CATEGORY) && vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND)) {
                for (const auto& item : gameItems.items()) {
                    if (item.kind == 'n') {
                        CategoryCounter counter;
                        counter.category = item.hash;
                        counter.pool = item.progressKey;
                        const auto* pool = gameItems.pool(item.progressKey);
                        counter.poolSize = pool ? static_cast<int>(pool->size()) : 0;
                        counters.push_back(counter);
                    }
                }
            }
        }
        vh::log("Game sync: scanning %zu collectibles through the game", scanHashes.size());
    }

    // Gang locations (stat "ganglocationcleared" of the location) and weapon kits (held in a
    // story character's inventory): asked on the same build only, a few per tick, once the
    // collectibles pass has run. Same natives and arguments as public tracker plugins use.
    constexpr uint32_t kStatGangLocationCleared = 0x7B9F9321u;  // joaat("ganglocationcleared")
    std::vector<uint32_t> opHashes, kitHashes;
    std::vector<bool> opReported, kitReported;
    {
        lmap::GameItemMap gameItems;
        if (g_bridge.gameVersion == kSyncBuild && gameItems.load(dataDir / "data" / "game_items.txt")) {
            const bool statsOk = vh::nativeAvailable(ID_STAT_ID_GET_BOOL) && vh::nativeAvailable(ID_STAT_ID_IS_VALID);
            const bool inventoryOk = vh::nativeAvailable(ID_INVENTORY_GET_ITEM_COUNT) &&
                                     vh::nativeAvailable(ID_INVENTORY_GET_ID_FROM_PED);
            for (const auto& item : gameItems.items()) {
                if (item.kind == 'g' && statsOk) opHashes.push_back(item.hash);
                if (item.kind == 'k' && inventoryOk) kitHashes.push_back(item.hash);
            }
        }
        opReported.assign(opHashes.size(), false);
        kitReported.assign(kitHashes.size(), false);
        vh::log("Game sync: scanning %zu gang locations and %zu weapon kits through the game",
                opHashes.size(), kitHashes.size());
    }
    // Stunts (kinds t, j: stat completionstate, non-zero when done) and meditation spots (kind m: bool
    // stat 0xA74BEE3D), qualifiers of the owner story000. Found at load: reported without a position
    // (t: its marker; j, m: learnt marker or complete pool); found later: with the player's position
    // and recent path (a base jump is reported at the landing, its marker is the take-off).
    // Activities (kinds d, h, a, v) have exact markers and are reported without a position too.
    struct StatItem {
        uint32_t hash = 0;
        char kind = 't';
        lmap::GameStat stat;
        bool reported = false;
        lmap::CounterRise counter;  // kinds x and y only
    };
    std::vector<StatItem> statItems;
    {
        lmap::GameItemMap gameItems;
        const bool statsOk = vh::nativeAvailable(ID_STAT_ID_GET_BOOL) && vh::nativeAvailable(ID_STAT_ID_GET_INT);
        if (g_bridge.gameVersion == kSyncBuild && statsOk && gameItems.load(dataDir / "data" / "game_items.txt")) {
            for (const auto& item : gameItems.items()) {
                lmap::GameStat stat;
                if (lmap::gameStatOf(item, stat)) statItems.push_back({item.hash, item.kind, stat});
            }
        }
        vh::log("Game sync: scanning %zu stunts, meditation spots, robbery locations and activities through the game's stats",
                statItems.size());
    }
    // The 100% checklist, all its lines every five seconds: shown in the menu, nothing is ticked from it
    const bool progressOk = g_bridge.gameVersion == kSyncBuild && vh::nativeAvailable(ID_STAT_ID_GET_FLOAT);
    if (!progressOk) vh::log("100%% checklist: not available with this version of the game");
    size_t progressCursor = 0;
    uint64_t progressResumeTick = 0;
    lmap::GameProgress progressRead;
    float progressLogged = -1.0f;
    size_t statCursor = 0;
    bool statBaselineDone = false;
    uint64_t statResumeTick = 0;
    size_t statLastLogged = static_cast<size_t>(-1);
    std::vector<std::pair<double, double>> recentPath;  // one point a second, about two minutes
    uint64_t pathNextTick = 0;
    const bool hasCharacterInventory = vh::nativeAvailable(ID_INVENTORY_GET_CHARACTER_ID);
    size_t opCursor = 0, kitCursor = 0;
    uint64_t extraResumeTick = 0;
    bool extraSummaryLogged = false;
    size_t extraLastTotal = 0;
    uint32_t inventoryIds[4] = {0, 0, 0, 0};
    int inventoryCount = 0;
    bool inventoryLogged = false;
    uint64_t lastPedInventoryRaw = 0;
    // Research aid: if data/../probe_names.txt exists, ask the game about each candidate
    // collectible name once per session and write what it answers to probe_results.txt.
    std::vector<std::string> probeNames;
    std::vector<std::string> probeValues;
    if (!scanHashes.empty()) {
        std::ifstream probeFile(dataDir / "probe_names.txt");
        std::string line;
        while (probeFile.is_open() && std::getline(probeFile, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty() && line[0] != '#') probeNames.push_back(line);
        }
        if (!probeNames.empty()) vh::log("Game probe: %zu candidate names to try", probeNames.size());
    }
    size_t probeCursor = 0;
    // Research (stat_probe=1): read once the statistics of data/stat_probe.txt, with the owners 0 and
    // story000, and write what the game answers to stat_probe_results.txt. Nothing is ticked.
    std::vector<lmap::StatProbeEntry> statProbes;
    if (g_overlay.config().statProbe && g_bridge.gameVersion == kSyncBuild) {
        std::ifstream statFile(dataDir / "data" / "stat_probe.txt");
        std::string line;
        lmap::StatProbeEntry entry;
        while (statFile.is_open() && std::getline(statFile, line)) {
            if (lmap::parseStatProbeLine(line, entry)) statProbes.push_back(entry);
        }
        vh::log("Stat probe: %zu statistics to read", statProbes.size());
    }
    const bool statNativesOk = vh::nativeAvailable(ID_STAT_ID_IS_VALID) && vh::nativeAvailable(ID_STAT_ID_GET_BOOL) &&
                               vh::nativeAvailable(ID_STAT_ID_GET_INT);
    std::vector<std::string> statProbeResults;
    size_t statProbeCursor = 0;
    // Then, every five seconds, the activities again: each change goes to stat_watch.txt with where
    // the player is and went (a race starts far from its end).
    lmap::StatWatch statWatch;
    size_t watchCursor = 0;
    uint64_t watchResumeTick = 0;
    bool watchStarted = false;
    std::vector<std::string> watchChanges;
    std::vector<std::pair<double, double>> watchPath;
    auto readProbeStat = [](const lmap::StatProbeEntry& e, uint32_t owner, int& valid, int& ok) {
        alignas(16) uint64_t statId[4];
        lmap::makeStatId(e.base, e.qualifier, owner, statId);
        valid = vh::invoke<int>(ID_STAT_ID_IS_VALID, reinterpret_cast<uint64_t>(statId)) != 0 ? 1 : 0;
        alignas(16) uint64_t value = 0;
        ok = vh::invoke<int>(e.isBool ? ID_STAT_ID_GET_BOOL : ID_STAT_ID_GET_INT,
                             reinterpret_cast<uint64_t>(statId), reinterpret_cast<uint64_t>(&value)) != 0 ? 1 : 0;
        return static_cast<int>(static_cast<int32_t>(value & 0xFFFFFFFFull));
    };
    const bool probeExtra = vh::nativeAvailable(ID_COLLECTABLE_GET_NUM_TURNED_IN) && vh::nativeAvailable(ID_COLLECTABLE_GET_CATEGORY) &&
                            vh::nativeAvailable(ID_COLLECTABLE_GET_SUBCATEGORY) && vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND) &&
                            vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES);
    std::vector<LiveBlip>& blips = g_blips;
    std::vector<lmap::SharedBridge::MinimapTarget> blipTargets;
    std::vector<size_t> blipPending;  // indexes into blipTargets still to be made, a batch per tick
    size_t blipNext = 0;
    int blipDoneLogs = 0;
    int modifierLogs = 0;
    constexpr uint64_t kBlipAddModifier = 0x40E921D099D2C9B5ull;  // MAP::BLIP_ADD_MODIFIER
    const bool hasModifier = vh::nativeAvailable(kBlipAddModifier);
    const uint32_t mapOnlyModifier = joaat("blip_modifier_pause_map_only");
    constexpr uint64_t kBlipSetStyle = 0x67B53D6E12269B48ull;  // MAP::_BLIP_SET_STYLE
    const bool hasBlipSetStyle = vh::nativeAvailable(kBlipSetStyle);
    bool dimCollected = false;
    bool loggedMissingDim = false;
    bool loggedRestoreFailure = false;
    size_t lastDimCount = static_cast<size_t>(-1);
    std::unordered_set<uint32_t> refusedDimStyles;
    uint64_t blipSeenVersion = 0;
    bool blipFailed = false;
    std::unordered_map<int, int> blipLogged;  // icon rule -> blips written to the log
    // Research catalog (minimap_blip_catalog=1): the names of data/minimap_catalog.txt shown once
    // around the player, 12 per ring clockwise from north, for three minutes.
    std::vector<std::string> catalogNames;
    if (g_overlay.config().minimapBlipCatalog) {
        std::ifstream catalogFile(dataDir / "data" / "minimap_catalog.txt");
        std::string line;
        while (catalogFile.is_open() && std::getline(catalogFile, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty() && line[0] != '#') catalogNames.push_back(line);
        }
        vh::log("Minimap catalog: %zu names to show", catalogNames.size());
    }
    std::vector<int>& catalogHandles = g_catalogBlips;
    bool catalogShown = false;
    bool catalogActive = false;
    ULONGLONG catalogEndMs = 0;
    const bool hasBlipSprite = vh::nativeAvailable(ID_SET_BLIP_SPRITE);
    const bool hasBlipLabel = vh::nativeAvailable(ID_SET_BLIP_LABEL_KEY);
    const auto setBlipDetails = [&](int handle, const lmap::SharedBridge::MinimapTarget& target) {
        const uint64_t blip = static_cast<uint32_t>(handle);
        if (target.sprite != 0 && hasBlipSprite) {
            vh::invoke<void>(ID_SET_BLIP_SPRITE, blip, static_cast<uint64_t>(target.sprite), 1ull);
        }
        if (target.label != 0 && hasBlipLabel) {
            vh::invoke<void>(ID_SET_BLIP_LABEL_KEY, blip, static_cast<uint64_t>(target.label));
        }
        if (target.mapOnly && hasModifier) {
            const int mapOnly = vh::invoke<int>(kBlipAddModifier, blip, static_cast<uint64_t>(mapOnlyModifier));
            if (modifierLogs++ < 3) vh::log("Game pins: map-only modifier -> %d", mapOnly);
        }
    };
    const auto setCollectedLook = [&](int handle, uint32_t style, const lmap::SharedBridge::MinimapTarget& target) {
        if (!vh::invoke<bool>(kBlipSetStyle, static_cast<uint64_t>(static_cast<uint32_t>(handle)),
                             static_cast<uint64_t>(style))) {
            if (target.dimmed) {
                if (refusedDimStyles.insert(style).second) {
                    vh::log("Game pins: hiding collected pins for style %08X, MAP::_BLIP_SET_STYLE refused it", style);
                }
            } else if (!loggedRestoreFailure) {
                loggedRestoreFailure = true;
                vh::log("Game pins: MAP::_BLIP_SET_STYLE could not restore the normal look, recreating the pin");
            }
            return false;
        }
        // Applying the style can set a sprite through its parent. Restore our sprite and label after it.
        setBlipDetails(handle, target);
        return true;
    };
    const bool hasBlips = g_bridge.gameVersion == kSyncBuild && vh::nativeAvailable(ID_BLIP_ADD_FOR_COORDS) &&
                          vh::nativeAvailable(ID_REMOVE_BLIP) && vh::nativeAvailable(ID_DOES_BLIP_EXIST);
    vh::log("Minimap blips: game natives %s", hasBlips ? "available" : "not available on this build");
    size_t scanCursor = 0;
    bool scanBaselineDone = false;  // first full pass: what was already found before this session
    uint64_t scanResumeTick = 0;
    uint64_t pedValidTicks = 0;
    ActiveTeleport& teleport = g_teleport;
    lmap::SaveWatch saveWatch;
    lmap::PassFinds scanFinds, statFinds;
    // Told once per session, whatever is read again: a marker the player unticked since stays so
    std::unordered_set<uint32_t> told;
    auto pushFoundOnce = [&told](uint32_t hash) {
        if (told.insert(hash).second) g_bridge.pushFound(hash);
    };
    auto settleFinds = [&](lmap::PassFinds& finds, bool whereKnown) {
        const bool trusted = whereKnown && !finds.tooMany();
        auto list = finds.take();
        if (!trusted && !list.empty()) vh::log("Game sync: %zu finds at once, taken as made before (another save)", list.size());
        for (auto& find : list) {
            if (!trusted) pushFoundOnce(find.hash);
            else if (told.insert(find.hash).second) g_bridge.pushFoundAt(find.hash, find.wx, find.wy, std::move(find.trail));
        }
    };

    // Game blips: one scan after load, then after each pause-map close.
    const bool canReadBlips = g_bridge.gameVersion == kSyncBuild && g_bridge.gameBase &&
                              vh::nativeAvailable(ID_GET_BLIP_COORDS);
    const bool blipProbeOn = g_overlay.config().blipProbe && canReadBlips;
    const bool canQueryFow = blipProbeOn && vh::nativeAvailable(kIsLocationRevealedInFowArea);
    if (g_overlay.config().blipProbe) vh::log("Blip probe: %s", blipProbeOn ? "on" : "not on this build");
    std::unique_ptr<lmap::Dataset> probeData;  // its grids are too big for the script stack
    std::unordered_set<uint32_t> probeKnownSprites;
    std::vector<lmap::ProbeBlip> probeBlips;
    lmap::BlipPoolHeader probeHeader;
    size_t blipProbeCursor = 0;
    size_t probeOwn = 0;
    uint32_t probeUnreadable = 0;
    int probeRuns = 0;
    bool probeReading = false;
    bool scanForServices = false;
    ULONGLONG initialScanMs = 0;
    bool initialScanDone = false;
    ULONGLONG mapCloseScanMs = 0;
    uint64_t seenMapCloses = 0;
    std::string probeFow;
    bool probeFileWritten = false;
    TargetMarkerTracker targetMarker;

    while (!g_bridge.shutdownRequested.load(std::memory_order_relaxed)) {
        ++ticks;
        const bool services = g_bridge.scanServiceBlips.load(std::memory_order_relaxed);
        const uint64_t mapCloses = g_bridge.nativeMapCloses.load(std::memory_order_relaxed);
        if (mapCloses != seenMapCloses) {
            seenMapCloses = mapCloses;
            if (canReadBlips && (services || blipProbeOn)) mapCloseScanMs = GetTickCount64() + 2000;
        }

        // The focused overlay takes mouse messages. Keep polled keys and mouse buttons from the game too.
        if (g_bridge.menuOpen.load(std::memory_order_acquire)) {
            if (vh::api().blockGameInput) {
                vh::api().blockGameInput(vh::BLOCK_KEYBOARD);
            }
            if (vh::api().blockGameKey) {
                for (int button : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2}) {
                    vh::api().blockGameKey(button);
                }
            }
        }

        // 2. Pending or running teleport. The rest waits meanwhile: the player is not really there yet
        lmap::TeleportRequest tp{};
        if (teleport.active()) {
            tickTeleport(teleport);
            if (!teleport.active()) g_bridge.finishTeleport();
        } else if (g_bridge.takeTeleport(tp)) {
            startTeleport(teleport, tp);
            if (!teleport.active()) g_bridge.finishTeleport();
        }
        if (teleport.active()) {
            if (g_bridge.targetMarkerEnabled.load(std::memory_order_relaxed)) g_bridge.clearTargetTelemetry();
            vh::wait(0);
            continue;
        }
        if (teleport.watchUntilMs != 0) watchLanding(teleport);

        // 3. Read player telemetry
        lmap::PlayerTelemetry tel{};
        tel.tickCount = ticks;
        tel.screenFadedOut = hasFade ? (isScreenFadedOut() != FALSE) : false;

        vh::Ped ped = playerPedId();
        if (ped.valid() && doesEntityExist(ped)) {
            vh::Vector3 pos = getEntityCoords(ped, FALSE);
            if (std::isfinite(pos.x) && std::isfinite(pos.y)) {
                tel.valid = true;
                tel.wx = pos.x;
                tel.wy = pos.y;
                tel.wz = pos.z;
                tel.pedHeadingRad = getEntityHeading(ped);
                tel.camHeadingRad = hasCamRot ? getGameplayCamRot(2).z : tel.pedHeadingRad;
                tel.speedMs = hasSpeed ? getEntitySpeed(ped) : 0.0f;
                tel.inVehicle = hasInVeh ? (isPedSittingInAnyVehicle(ped) != FALSE) : false;
            }
        }

        targetMarker.update(g_bridge, tel, mapCloses);
        g_bridge.updateTelemetry(tel);

        // Another save may have been loaded: what it holds is asked again from the start, as at the first load
        auto restartSync = [&](bool whereKnown) {
            settleFinds(scanFinds, whereKnown);
            settleFinds(statFinds, whereKnown);
            if (scanBaselineDone) vh::log("Game sync: a save is loading, the finds are read again");
            scanBaselineDone = statBaselineDone = false;
            scanCursor = statCursor = 0;
            scanReported.assign(scanReported.size(), false);
            for (auto& counter : counters) counter.pending = counter.completeSent = false;
            for (auto& item : statItems) {
                item.reported = false;
                item.counter = lmap::CounterRise{};
            }
            recentPath.clear();
        };
        if (saveWatch.player(tel.valid) == lmap::SaveWatch::Sign::Gap) restartSync(true);

        // 4. Ask the game which collectibles are found (once a save is running)
        pedValidTicks = tel.valid ? pedValidTicks + 1 : 0;
        if (!scanHashes.empty() && pedValidTicks > 120 && ticks >= scanResumeTick &&
            g_bridge.gameSyncEnabled.load(std::memory_order_relaxed)) {
            for (int n = 0; n < 12 && scanCursor < scanHashes.size(); ++n, ++scanCursor) {
                if (!counters.empty() && !scanBaselineDone) {
                    scanCategory[scanCursor] = vh::invoke<uint32_t>(ID_COLLECTABLE_GET_CATEGORY, scanHashes[scanCursor]);
                }
                if (scanReported[scanCursor]) continue;
                if (vh::invoke<int>(ID_COLLECTABLE_GET_NUM_FOUND, scanHashes[scanCursor]) > 0) {
                    scanReported[scanCursor] = true;
                    if (!scanByPosition[scanCursor] || !scanBaselineDone) {
                        // 'p' items found before this session: no position, only a learnt marker
                        // or a complete pool can tick them (overlay thread)
                        pushFoundOnce(scanHashes[scanCursor]);
                    } else if (tel.valid) {
                        scanFinds.add({scanHashes[scanCursor], tel.wx, tel.wy, {}});
                    }
                }
            }
            if (scanCursor >= scanHashes.size()) {
                settleFinds(scanFinds, true);
                for (auto& counter : counters) {
                    int known = 0;
                    for (size_t i = 0; i < scanHashes.size(); ++i) {
                        if (scanReported[i] && scanCategory[i] == counter.category) ++known;
                    }
                    const int found = vh::invoke<int>(ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND,
                                                      static_cast<uint64_t>(counter.category), static_cast<uint64_t>(0));
                    const int unexplained = found - known;
                    // The whole category found and as many markers as the game has items: all of them
                    if (!counter.completeSent && hasCategoryTotal && counter.poolSize > 0 && found == counter.poolSize &&
                        vh::invoke<int>(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES,
                                        static_cast<uint64_t>(counter.category), static_cast<uint64_t>(0)) == counter.poolSize) {
                        counter.completeSent = true;
                        pushFoundOnce(counter.category);
                        vh::log("Game sync: category %08X (%s) complete, its %d markers ticked",
                                counter.category, counter.pool.c_str(), counter.poolSize);
                    }
                    if (!scanBaselineDone) {
                        counter.unexplained = unexplained;
                        vh::log("Game sync: category %08X (%s): %d found, %d by known ids",
                                counter.category, counter.pool.c_str(), found, known);
                    } else if (unexplained > counter.unexplained + static_cast<int>(lmap::PassFinds::kMostAtOnce)) {
                        vh::log("Game sync: category %08X (%s): %d finds at once, taken as made before (another save)",
                                counter.category, counter.pool.c_str(), unexplained - counter.unexplained);
                        counter.unexplained = unexplained;
                        counter.pending = false;
                    } else if (unexplained > counter.unexplained && tel.valid) {
                        // Confirmed over two passes: a known id that flips a little after the
                        // counter must not be taken for an unknown find
                        if (!counter.pending) {
                            counter.pending = true;
                            counter.pendingWx = tel.wx;
                            counter.pendingWy = tel.wy;
                        } else {
                            for (int n = counter.unexplained; n < unexplained; ++n) {
                                g_bridge.pushFoundAt(counter.category, counter.pendingWx, counter.pendingWy);
                            }
                            vh::log("Game sync: category %08X (%s): %d find(s) without a known id",
                                    counter.category, counter.pool.c_str(), unexplained - counter.unexplained);
                            counter.unexplained = unexplained;
                            counter.pending = false;
                        }
                    } else {
                        counter.pending = false;
                        if (unexplained < counter.unexplained) counter.unexplained = unexplained;
                    }
                }
                scanCursor = 0;
                scanBaselineDone = true;
                scanResumeTick = ticks + 90;  // short pause: a pickup must be seen while the player is still there
            }
        }

        // 4b. Gang locations cleared and weapon kits owned
        if ((!opHashes.empty() || !kitHashes.empty()) && scanBaselineDone && pedValidTicks > 120 &&
            ticks >= extraResumeTick && g_bridge.gameSyncEnabled.load(std::memory_order_relaxed)) {
            if (opCursor == 0 && kitCursor == 0) {
                // Inventories to look into, refreshed at the start of every pass
                inventoryCount = 0;
                uint64_t rawIds[4] = {0, 0, 0, 0};
                auto addInventory = [&](uint64_t raw) {
                    const uint32_t id = static_cast<uint32_t>(raw & 0xFFFFFFFFull);
                    if (id == 0 || id == 0xFFFFFFFFu || inventoryCount >= 4) return;
                    for (int i = 0; i < inventoryCount; ++i) if (inventoryIds[i] == id) return;
                    inventoryIds[inventoryCount++] = id;
                };
                if (!kitHashes.empty() && ped.valid()) {
                    rawIds[0] = vh::invoke<uint64_t>(ID_INVENTORY_GET_ID_FROM_PED, ped);
                    addInventory(rawIds[0]);
                    for (uint64_t character = 0; hasCharacterInventory && character <= 2; ++character) {
                        rawIds[character + 1] = vh::invoke<uint64_t>(ID_INVENTORY_GET_CHARACTER_ID, character);
                        addInventory(rawIds[character + 1]);
                    }
                    if (!inventoryLogged || rawIds[0] != lastPedInventoryRaw) {
                        inventoryLogged = true;
                        lastPedInventoryRaw = rawIds[0];
                        vh::log("Game sync: inventory ids raw: ped=0x%llX character0=0x%llX character1=0x%llX character2=0x%llX (%d usable)",
                                static_cast<unsigned long long>(rawIds[0]), static_cast<unsigned long long>(rawIds[1]),
                                static_cast<unsigned long long>(rawIds[2]), static_cast<unsigned long long>(rawIds[3]),
                                inventoryCount);
                    }
                }
            }
            int budget = 8;
            for (; budget > 0 && opCursor < opHashes.size(); --budget, ++opCursor) {
                if (opReported[opCursor]) continue;
                alignas(16) uint64_t statId[4] = {kStatGangLocationCleared, opHashes[opCursor], 0, 0};
                alignas(16) uint64_t value = 0;
                if (vh::invoke<int>(ID_STAT_ID_IS_VALID, reinterpret_cast<uint64_t>(statId)) != 0 &&
                    vh::invoke<int>(ID_STAT_ID_GET_BOOL, reinterpret_cast<uint64_t>(statId),
                                    reinterpret_cast<uint64_t>(&value)) != 0 &&
                    (value & 0xFFFFFFFFull) != 0) {
                    opReported[opCursor] = true;
                    g_bridge.pushFound(opHashes[opCursor]);
                }
            }
            for (; budget > 0 && opCursor >= opHashes.size() && kitCursor < kitHashes.size(); --budget, ++kitCursor) {
                if (kitReported[kitCursor]) continue;
                for (int i = 0; i < inventoryCount; ++i) {
                    if (vh::invoke<int>(ID_INVENTORY_GET_ITEM_COUNT, static_cast<uint64_t>(inventoryIds[i]),
                                        static_cast<uint64_t>(kitHashes[kitCursor]), static_cast<uint64_t>(0)) > 0) {
                        kitReported[kitCursor] = true;
                        g_bridge.pushFound(kitHashes[kitCursor]);
                        break;
                    }
                }
            }
            if (opCursor >= opHashes.size() && kitCursor >= kitHashes.size()) {
                size_t ops = 0, kits = 0;
                for (bool b : opReported) ops += b ? 1 : 0;
                for (bool b : kitReported) kits += b ? 1 : 0;
                // First pass, then whenever something new shows up (another character's
                // inventory after a switch, a purchase, a location cleared)
                if (!extraSummaryLogged || ops + kits != extraLastTotal) {
                    extraSummaryLogged = true;
                    extraLastTotal = ops + kits;
                    vh::log("Game sync: %zu of %zu gang locations cleared, %zu of %zu weapon kits owned (%d inventories)",
                            ops, opHashes.size(), kits, kitHashes.size(), inventoryCount);
                    // What the game answered, for support: one id per line
                    std::ofstream state(dataDir / "sync_state.txt");
                    for (size_t i = 0; i < opHashes.size(); ++i) {
                        if (opReported[i]) state << "g " << std::hex << std::uppercase << opHashes[i] << '\n';
                    }
                    for (size_t i = 0; i < kitHashes.size(); ++i) {
                        if (kitReported[i]) state << "k " << std::hex << std::uppercase << kitHashes[i] << '\n';
                    }
                }
                opCursor = kitCursor = 0;
                extraResumeTick = ticks + 300;
            }
        }

        // 4c. Stunts and meditation spots (game stats)
        if (tel.valid && ticks >= pathNextTick) {
            pathNextTick = ticks + 30;
            recentPath.emplace_back(tel.wx, tel.wy);
            if (recentPath.size() > 120) recentPath.erase(recentPath.begin());
        }
        if (!statItems.empty() && scanBaselineDone && pedValidTicks > 120 && ticks >= statResumeTick &&
            g_bridge.gameSyncEnabled.load(std::memory_order_relaxed)) {
            for (int n = 0; n < 24 && statCursor < statItems.size(); ++n, ++statCursor) {
                StatItem& item = statItems[statCursor];
                if (item.reported) continue;
                alignas(16) uint64_t statId[4];
                alignas(16) uint64_t value = 0;
                lmap::makeStatId(item.stat.base, item.stat.qualifier, item.stat.owner, statId);
                const bool answered = vh::invoke<int>(item.stat.isBool ? ID_STAT_ID_GET_BOOL : ID_STAT_ID_GET_INT,
                                                      reinterpret_cast<uint64_t>(statId),
                                                      reinterpret_cast<uint64_t>(&value)) != 0;
                if (lmap::isCounterKind(item.kind)) {  // never settled: every rise is a find, where the player was just before
                    if (answered && item.counter.next(static_cast<uint32_t>(value & 0xFFFFFFFFull)) && tel.valid) {
                        const size_t keep = std::min<size_t>(recentPath.size(), lmap::counterReach(item.kind).seconds);
                        std::vector<std::pair<double, double>> lastPoints(recentPath.end() - keep, recentPath.end());
                        lastPoints.emplace_back(tel.wx, tel.wy);
                        g_bridge.pushFoundAt(item.hash, tel.wx, tel.wy, std::move(lastPoints));
                    }
                    continue;
                }
                if (!answered || !item.stat.done(static_cast<uint32_t>(value & 0xFFFFFFFFull))) continue;
                item.reported = true;
                if (!lmap::isPoolKind(item.kind) || !statBaselineDone || !tel.valid) {
                    pushFoundOnce(item.hash);
                } else {
                    statFinds.add({item.hash, tel.wx, tel.wy, recentPath});
                }
            }
            if (statCursor >= statItems.size()) {
                settleFinds(statFinds, true);
                size_t stunts = 0, baseJumps = 0, spots = 0, robbed = 0, drones = 0, challenges = 0, courses = 0, circuits = 0;
                for (const auto& item : statItems) {
                    if (!item.reported) continue;
                    stunts += item.kind == 't' ? 1 : 0;
                    baseJumps += item.kind == 'j' ? 1 : 0;
                    spots += item.kind == 'm' ? 1 : 0;
                    robbed += (item.kind == 'r' || item.kind == 'q') ? 1 : 0;
                    drones += item.kind == 'd' ? 1 : 0;
                    challenges += item.kind == 'h' ? 1 : 0;
                    courses += item.kind == 'a' ? 1 : 0;
                    circuits += item.kind == 'v' ? 1 : 0;
                }
                const size_t total = stunts + baseJumps + spots + robbed + drones + challenges + courses + circuits;
                if (total != statLastLogged) {
                    statLastLogged = total;
                    vh::log("Game sync: %zu stunts, %zu base jumps, %zu meditation spots, %zu robbery locations done (game stats)",
                            stunts, baseJumps, spots, robbed);
                    vh::log("Game sync: %zu drone routes flown, %zu race challenges and %zu shooting range courses with a medal, %zu race circuits won",
                            drones, challenges, courses, circuits);
                }
                statCursor = 0;
                statBaselineDone = true;
                statResumeTick = ticks + 90;  // a stunt must be seen while the player is still near
            }
        }

        // 5. Optional research probe (see probe_names.txt above)
        if (probeCursor < probeNames.size() && pedValidTicks > 240) {
            for (int n = 0; n < 40 && probeCursor < probeNames.size(); ++n, ++probeCursor) {
                // A line is a name, or a raw id written 0x1234ABCD
                const std::string& name = probeNames[probeCursor];
                const uint64_t id = name.rfind("0x", 0) == 0 ? std::strtoul(name.c_str(), nullptr, 16) : joaat(name);
                const int found = vh::invoke<int>(ID_COLLECTABLE_GET_NUM_FOUND, id);
                int turnedIn = -1;
                uint32_t category = 0, subcategory = 0;
                int catFound = -1, catTotal = -1;
                if (probeExtra) {
                    turnedIn = vh::invoke<int>(ID_COLLECTABLE_GET_NUM_TURNED_IN, id);
                    category = vh::invoke<uint32_t>(ID_COLLECTABLE_GET_CATEGORY, id);
                    subcategory = vh::invoke<uint32_t>(ID_COLLECTABLE_GET_SUBCATEGORY, id);
                    catFound = vh::invoke<int>(ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND, static_cast<uint64_t>(category), static_cast<uint64_t>(subcategory));
                    catTotal = vh::invoke<int>(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES, static_cast<uint64_t>(category), static_cast<uint64_t>(subcategory));
                }
                char line[160];
                std::snprintf(line, sizeof(line), "%d turned_in=%d category=%08X sub=%08X category_found=%d/%d",
                              found, turnedIn, category, subcategory, catFound, catTotal);
                probeValues.push_back(line);
            }
            if (probeCursor >= probeNames.size()) {
                size_t found = 0;
                std::ofstream out(dataDir / "probe_results.txt");
                for (size_t i = 0; i < probeNames.size(); ++i) {
                    if (probeValues[i].rfind("0 ", 0) != 0) ++found;
                    out << probeValues[i] << ' ' << probeNames[i] << '\n';
                }
                vh::log("Game probe: done, %zu of %zu names answered non-zero (probe_results.txt)",
                        found, probeNames.size());
            }
        }

        // 4d. The 100% checklist
        if (progressOk && pedValidTicks > 120 && ticks >= progressResumeTick) {
            const auto& lines = lmap::progressLines();
            for (int n = 0; n < 6 && progressCursor <= lines.size(); ++n, ++progressCursor) {
                const bool whole = progressCursor == lines.size();
                alignas(16) uint64_t statId[4];
                alignas(16) uint64_t value[2] = {0, 0};
                lmap::makeStatId(lmap::kStatTotalProgress, whole ? 0u : lines[progressCursor].qualifier, joaat("story000"), statId);
                const bool answered = vh::invoke<int>(ID_STAT_ID_GET_FLOAT, reinterpret_cast<uint64_t>(statId),
                                                      reinterpret_cast<uint64_t>(value)) != 0;
                const float share = lmap::checkedShare(answered, std::bit_cast<float>(static_cast<uint32_t>(value[0] & 0xFFFFFFFFull)));
                (whole ? progressRead.total : progressRead.share[progressCursor]) = share;
            }
            if (progressCursor > lines.size()) {
                progressCursor = 0;
                progressResumeTick = ticks + 300;
                g_bridge.setGameProgress(progressRead);
                if (saveWatch.completion(progressRead.total) == lmap::SaveWatch::Sign::Progress) restartSync(false);
                if (progressRead.total != progressLogged) {
                    progressLogged = progressRead.total;
                    size_t known = 0;
                    for (float s : progressRead.share) known += s >= 0.0f ? 1 : 0;
                    vh::log("100%% checklist: %.2f%% done, %zu of %zu lines answered", progressRead.total, known, lines.size());
                }
            }
        }

        // 5b. Research: statistics of data/stat_probe.txt
        if (statProbeCursor < statProbes.size() && scanBaselineDone && pedValidTicks > 240) {
            if (!statNativesOk) {
                vh::log("Stat probe: statistics natives not available, nothing read");
                statProbeCursor = statProbes.size();
            }
            const uint32_t story000 = joaat("story000");
            for (int n = 0; n < 24 && statProbeCursor < statProbes.size(); ++n, ++statProbeCursor) {
                const auto& e = statProbes[statProbeCursor];
                std::string line = e.label;
                for (int o = e.hasOwner ? 1 : 0; o < 2; ++o) {
                    const uint32_t owner = e.hasOwner ? e.owner : (o == 0 ? 0u : story000);
                    // The game reads 32-bit fields {base, qualifier, owner}: probe 2 showed the owner in the second
                    // 64-bit slot (story000 counters answer) and a qualifier in the third ignored. For the gang
                    // locations the location is the owner (Save Garage gangs.py), which is why {base, location} works.
                    int valid = 0, ok = 0;
                    const int value = readProbeStat(e, owner, valid, ok);
                    char part[96];
                    std::snprintf(part, sizeof(part), " | owner %s: valid=%d ok=%d value=%d",
                                  e.hasOwner ? "given" : (o == 0 ? "0" : "story000"), valid, ok, value);
                    line += part;
                }
                statProbeResults.push_back(line);
            }
            if (statProbeCursor >= statProbes.size() && !statProbeResults.empty()) {
                std::ofstream out(dataDir / "stat_probe_results.txt");
                // Per family and owner: how many answered (ok) and how many are non-zero
                struct Sum { int lines = 0; int ok[2] = {0, 0}; int set[2] = {0, 0}; };
                std::vector<std::pair<std::string, Sum>> sums;
                for (size_t i = 0; i < statProbeResults.size(); ++i) {
                    out << statProbeResults[i] << '\n';
                    if (statProbes[i].label.rfind("count.", 0) == 0) vh::log("Stat probe: %s", statProbeResults[i].c_str());
                    const std::string group = lmap::statProbeGroup(statProbes[i].label);
                    auto it = std::find_if(sums.begin(), sums.end(), [&](const auto& s) { return s.first == group; });
                    if (it == sums.end()) { sums.push_back({group, Sum{}}); it = sums.end() - 1; }
                    it->second.lines++;
                    for (int o = 0; o < 2; ++o) {
                        const std::string tag = o == 0 ? "owner 0: " : statProbes[i].hasOwner ? "owner given: " : "owner story000: ";
                        const size_t at = statProbeResults[i].find(tag);
                        if (at == std::string::npos) continue;
                        int valid = 0, ok = 0, value = 0;
                        std::sscanf(statProbeResults[i].c_str() + at + tag.size(), "valid=%d ok=%d value=%d", &valid, &ok, &value);
                        it->second.ok[o] += ok;
                        it->second.set[o] += (ok && value != 0) ? 1 : 0;
                    }
                }
                for (const auto& [group, sum] : sums) {
                    vh::log("Stat probe: %s: %d line(s); owner 0: %d answered, %d non-zero; owner story000 or given: %d answered, %d non-zero",
                            group.c_str(), sum.lines, sum.ok[0], sum.set[0], sum.ok[1], sum.set[1]);
                }
                vh::log("Stat probe: done (stat_probe_results.txt)");
            }
        }
        if (!statProbeResults.empty() && statProbeCursor >= statProbes.size() && tel.valid && ticks >= watchResumeTick) {
            const uint32_t story000 = joaat("story000");
            for (int n = 0; n < 24 && watchCursor < statProbes.size(); ++watchCursor) {
                const auto& e = statProbes[watchCursor];
                if (!lmap::StatWatch::watched(e.label)) continue;
                ++n;
                int valid = 0, ok = 0, before = 0;
                const int value = readProbeStat(e, e.hasOwner ? e.owner : story000, valid, ok);
                if (ok && statWatch.changed(watchCursor, value, before)) {
                    watchChanges.push_back(e.label + " " + std::to_string(before) + " -> " + std::to_string(value));
                }
            }
            if (watchCursor >= statProbes.size()) {
                watchCursor = 0;
                watchResumeTick = ticks + 200;
                watchPath.emplace_back(tel.wx, tel.wy);
                if (watchPath.size() > 240) watchPath.erase(watchPath.begin());
                if (!watchStarted || !watchChanges.empty()) {
                    std::ofstream out(dataDir / "stat_watch.txt", std::ios::app);
                    SYSTEMTIME now{};
                    GetLocalTime(&now);
                    char head[96];
                    std::snprintf(head, sizeof(head), "[%02u/%02u %02u:%02u:%02u] (%.0f, %.0f) ", now.wDay, now.wMonth,
                                  now.wHour, now.wMinute, now.wSecond, tel.wx, tel.wy);
                    if (!watchStarted) {
                        out << head << "watching the activities\n";
                        vh::log("Stat watch: watching the activities (stat_watch.txt)");
                    }
                    for (const auto& change : watchChanges) {
                        out << head << change << '\n';
                        vh::log("Stat watch: %s", change.c_str());
                    }
                    if (!watchChanges.empty()) {
                        out << "  path";
                        for (const auto& [x, y] : watchPath) out << ' ' << std::llround(x) << ',' << std::llround(y);
                        out << '\n';
                    }
                    watchStarted = true;
                    watchChanges.clear();
                }
            }
        }

        // 6. Minimap blips
        if (pedValidTicks > 120) g_pinIcons.tick(ticks);
        const uint32_t defaultStyle = joaat(g_overlay.config().minimapBlipStyle);

        bool mapPinsChanged = false;
        // 6a. Research catalog
        if (hasBlips && !catalogNames.empty() && !catalogShown && pedValidTicks > 240 && tel.valid && !tel.screenFadedOut) {
            catalogShown = true;
            catalogActive = true;
            catalogEndMs = GetTickCount64() + 300000;
            for (auto& b : blips) {
                if (blipExists(b.handle)) removeBlip(b.handle);
            }
            blips.clear();
            mapPinsChanged = true;
            blipPending.clear();
            blipNext = 0;
            const float z = static_cast<float>(tel.wz);
            for (size_t i = 0; i < catalogNames.size() && i < 48; ++i) {
                const int ring = static_cast<int>(i / 12);
                const int clock = static_cast<int>(i % 12);
                const double radius = 40.0 * (ring + 1);
                const double angle = clock * 3.14159265358979 / 6.0;  // clockwise from north (+y)
                const vh::Vector3 pos{static_cast<float>(tel.wx + radius * std::sin(angle)),
                                      static_cast<float>(tel.wy + radius * std::cos(angle)), z, 0.0f};
                // A line: <name> [sprite flag 0|1, default 1] [label key 0x...]
                std::istringstream fields(catalogNames[i]);
                std::string name, flagText, labelText;
                fields >> name >> flagText >> labelText;
                const uint64_t spriteFlag = flagText == "0" ? 0u : 1u;
                const uint32_t label = labelText.rfind("0x", 0) == 0
                    ? static_cast<uint32_t>(std::strtoul(labelText.c_str(), nullptr, 16)) : 0u;
                const bool isStyle = name.rfind("blip_style_", 0) == 0;
                const int handle = vh::invoke<int>(ID_BLIP_ADD_FOR_COORDS,
                                                   static_cast<uint64_t>(isStyle ? joaat(name) : defaultStyle), pos);
                const bool exists = blipExists(handle);
                if (exists && !isStyle && hasBlipSprite) {
                    vh::invoke<void>(ID_SET_BLIP_SPRITE, static_cast<uint64_t>(static_cast<uint32_t>(handle)),
                                     static_cast<uint64_t>(joaat(name)), spriteFlag);
                }
                if (exists && label != 0 && hasBlipLabel) {
                    vh::invoke<void>(ID_SET_BLIP_LABEL_KEY, static_cast<uint64_t>(static_cast<uint32_t>(handle)),
                                     static_cast<uint64_t>(label));
                }
                if (exists) catalogHandles.push_back(handle);
                vh::log("Minimap catalog: ring %d (%.0f m), %d o'clock: %s flag=%llu label=%08X -> handle=%d exists=%d",
                        ring + 1, radius, clock == 0 ? 12 : clock, name.c_str(),
                        static_cast<unsigned long long>(spriteFlag), label, handle, exists ? 1 : 0);
            }
        }
        if (catalogActive && GetTickCount64() >= catalogEndMs) {
            for (int handle : catalogHandles) {
                if (blipExists(handle)) removeBlip(handle);
            }
            catalogHandles.clear();
            catalogActive = false;
            blipSeenVersion = ~0ull;  // redraw the usual blips at once
            vh::log("Minimap catalog: removed");
        }

        // 6b. Keep the current marker blips, changing collected looks on the same handles.
        if (hasBlips && !blipFailed && !catalogActive && pedValidTicks > 120 && !tel.screenFadedOut) {
          const bool targetsChanged = g_bridge.takeMinimapTargets(blipSeenVersion, blipTargets, &dimCollected);
          if (targetsChanged) {
            mapPinsChanged = true;
            if (dimCollected) {
                const bool canDim = hasBlipSetStyle && g_pinIcons.hasStyleApi();
                if (!canDim && !loggedMissingDim) {
                    loggedMissingDim = true;
                    vh::log("Game pins: hiding collected pins, %s unavailable",
                            hasBlipSetStyle ? "VISE map style API" : "MAP::_BLIP_SET_STYLE");
                }
                const size_t cap = static_cast<size_t>(std::max(0, g_bridge.blipCap.load()));
                size_t count = 0;
                for (auto& target : blipTargets) {
                    if (count == cap) break;
                    if (target.dimmed) {
                        if (!canDim) continue;
                        const uint32_t parent = target.style != 0 ? target.style : defaultStyle;
                        target.dimStyle = g_pinIcons.dimStyle(parent, target.sprite);
                        if (!target.dimStyle || refusedDimStyles.count(target.dimStyle)) continue;
                    }
                    blipTargets[count++] = target;
                }
                blipTargets.resize(count);
            }
            std::unordered_map<uint64_t, const lmap::SharedBridge::MinimapTarget*> wanted;
            wanted.reserve(blipTargets.size());
            for (const auto& t : blipTargets) wanted.emplace(t.id, &t);
            std::unordered_set<uint64_t> keptIds;
            for (auto& b : blips) {
                // A blip the game dropped by itself (another save loaded) is simply forgotten
                if (!blipExists(b.handle)) {
                    b.handle = 0;
                    continue;
                }
                const auto it = wanted.find(b.targetId);
                if (it == wanted.end()) {
                    removeBlip(b.handle);
                    b.handle = 0;
                    continue;
                }
                const auto& target = *it->second;
                if (b.dimmed != target.dimmed) {
                    const uint32_t style = target.dimmed ? target.dimStyle :
                                           (target.style != 0 ? target.style : defaultStyle);
                    if (!setCollectedLook(b.handle, style, target)) {
                        removeBlip(b.handle);
                        b.handle = 0;
                        if (target.dimmed) keptIds.insert(b.targetId);
                        continue;
                    }
                    b.dimmed = target.dimmed;
                }
                keptIds.insert(b.targetId);
            }
            blips.erase(std::remove_if(blips.begin(), blips.end(), [](const LiveBlip& b) { return b.handle == 0; }),
                        blips.end());
            blipPending.clear();
            blipNext = 0;
            for (size_t i = 0; i < blipTargets.size(); ++i) {
                if (keptIds.insert(blipTargets[i].id).second) blipPending.push_back(i);
            }
          }
            const float z = static_cast<float>(tel.wz);
            for (int made = 0; blipNext < blipPending.size() && made < 300; ++made) {
                const auto& target = blipTargets[blipPending[blipNext++]];
                if (target.dimmed && refusedDimStyles.count(target.dimStyle)) continue;
                const vh::Vector3 pos{static_cast<float>(target.wx), static_cast<float>(target.wy), z, 0.0f};
                const uint32_t style = target.style != 0 ? target.style : defaultStyle;
                int handle = vh::invoke<int>(ID_BLIP_ADD_FOR_COORDS, static_cast<uint64_t>(style), pos);
                bool exists = blipExists(handle);
                if (!exists && style != defaultStyle) {
                    // A style this build does not know: fall back to the default one
                    handle = vh::invoke<int>(ID_BLIP_ADD_FOR_COORDS, static_cast<uint64_t>(defaultStyle), pos);
                    exists = blipExists(handle);
                }
                const bool setSprite = exists && target.sprite != 0 && hasBlipSprite;
                if (blipLogged[target.rule]++ < 2) {
                    vh::log("Minimap blips: rule %d blip at (%.0f, %.0f, %.0f) -> handle=%d exists=%d style=%08X sprite=%08X label=%08X",
                            target.rule, pos.x, pos.y, pos.z, handle, exists ? 1 : 0, style, setSprite ? target.sprite : 0u,
                            target.label);
                }
                if (!exists) {
                    blipPending.clear();
                    blipNext = 0;
                    const int took = static_cast<int>(blips.size());
                    if (!g_overlay.config().gamePins || took < 300) {
                        blipFailed = true;
                        vh::log("Minimap blips: the game refused the blip after %d, feature stopped for this session", took);
                    } else {
                        // Room is left for the game's own blips; the farthest ones go at the next list
                        g_bridge.blipCap.store(took - 200);
                        vh::log("Game pins: the game refused a blip after %d, kept at most %d, nearest first", took, took - 200);
                    }
                    break;
                }
                if (target.dimmed) {
                    if (!setCollectedLook(handle, target.dimStyle, target)) {
                        removeBlip(handle);
                        continue;
                    }
                } else {
                    setBlipDetails(handle, target);
                }
                blips.push_back({handle, target.id, target.dimmed, target.mapGenieId});
                if (target.mapGenieId != 0) mapPinsChanged = true;
            }
            const bool batchDone = !blipPending.empty() && blipNext == blipPending.size();
            if (batchDone) {
                if (blipDoneLogs++ < 5) vh::log("Game pins: %zu blips on the map", blips.size());
                blipPending.clear();
                blipNext = 0;
            }
            if (!dimCollected) {
                lastDimCount = static_cast<size_t>(-1);
            } else if (blipPending.empty() && (targetsChanged || batchDone)) {
                const size_t count = std::count_if(blips.begin(), blips.end(), [](const LiveBlip& b) { return b.dimmed; });
                if (count != lastDimCount) {
                    vh::log("Game pins: %zu collected shown dimmed", count);
                    lastDimCount = count;
                }
            }
        }

        if (mapPinsChanged) {
            std::unordered_set<int64_t> ids;
            for (const auto& b : blips) {
                if (b.mapGenieId != 0) ids.insert(b.mapGenieId);
            }
            g_bridge.setLiveMapGenieIds(std::move(ids));
        }

        // 7. Read the pool once per scan, then ask for coordinates in batches on the script thread.
        const bool canScanNow = canReadBlips && tel.valid && !tel.screenFadedOut &&
                                !g_bridge.nativeMapOpen.load(std::memory_order_relaxed);
        if (canScanNow && initialScanMs == 0) initialScanMs = GetTickCount64() + 30000;
        if (canScanNow && (services || blipProbeOn) && !probeReading) {
            const ULONGLONG nowMs = GetTickCount64();
            const bool initialDue = !initialScanDone && nowMs >= initialScanMs;
            const bool closeDue = mapCloseScanMs != 0 && nowMs >= mapCloseScanMs;
            if (initialDue || closeDue) {
                if (initialDue) initialScanDone = true;
                if (closeDue) mapCloseScanMs = 0;
                ++probeRuns;
                if (blipProbeOn && !probeData) {
                    probeData = std::make_unique<lmap::Dataset>();
                    probeData->loadFromJson(dataDir / "data" / "mapgenie.json", lmap::MapSource::MapGenie, lmap::ProgressStore{});
                    std::ifstream spriteFile(dataDir.parent_path().parent_path() / "scripts" / "lib" / "game_ui_sprites.luau");
                    std::string text((std::istreambuf_iterator<char>(spriteFile)), std::istreambuf_iterator<char>());
                    for (size_t at = text.find("0x"); at != std::string::npos; at = text.find("0x", at + 2)) {
                        probeKnownSprites.insert(static_cast<uint32_t>(std::strtoul(text.c_str() + at + 2, nullptr, 16)));
                    }
                }
                probeBlips.assign(lmap::kBlipPoolMaxCount, lmap::ProbeBlip{});
                size_t read = 0;
                const auto result = lmap::readBlipPool(reinterpret_cast<uintptr_t>(g_bridge.gameBase) + lmap::kBlipPoolRva,
                                                       &probeHeader, probeBlips.data(), probeBlips.size(), &read, &probeUnreadable);
                scanForServices = services;
                if (result != lmap::PoolRead::Ok) {
                    probeBlips.clear();
                    if (services) g_bridge.pushServiceBlips({});
                    vh::log("Blip pool: %s", lmap::blipPoolError(result));
                } else {
                    probeBlips.resize(read);
                    std::unordered_set<uint32_t> own;
                    for (const auto& b : blips) own.insert(static_cast<uint32_t>(b.handle));
                    for (int handle : catalogHandles) own.insert(static_cast<uint32_t>(handle));
                    const size_t before = probeBlips.size();
                    probeBlips.erase(std::remove_if(probeBlips.begin(), probeBlips.end(),
                                                    [&own](const lmap::ProbeBlip& b) { return own.count(b.handle) != 0; }),
                                     probeBlips.end());
                    probeOwn = before - probeBlips.size();
                    blipProbeCursor = 0;
                    probeReading = true;
                    if (blipProbeOn) {
                        std::ostringstream fow;
                        if (canQueryFow) logFowProbe(fow, tel);
                        else fow << "# FOW native unavailable\n";
                        probeFow = fow.str();
                    }
                }
            }
        }
        if (probeReading && canScanNow) {
            for (int n = 0; n < 100 && blipProbeCursor < probeBlips.size(); ++n, ++blipProbeCursor) {
                auto& b = probeBlips[blipProbeCursor];
                const vh::Vector3 at = vh::invoke<vh::Vector3>(ID_GET_BLIP_COORDS, static_cast<uint64_t>(b.handle));
                b.x = at.x;
                b.y = at.y;
                b.z = at.z;
            }
            if (blipProbeCursor >= probeBlips.size()) {
                probeReading = false;
                if (scanForServices) g_bridge.pushServiceBlips(probeBlips);
                if (blipProbeOn) {
                    std::ofstream out(dataDir / "blip_probe.txt", probeFileWritten ? std::ios::app : std::ios::trunc);
                    probeFileWritten = true;
                    char line[256];
                    std::snprintf(line, sizeof(line),
                                  "# run %d: player (%.1f, %.1f, %.1f), pool count %u, %zu game blips, %zu of the mod left out, %u slots unreadable\n",
                                  probeRuns, tel.wx, tel.wy, tel.wz, probeHeader.count, probeBlips.size(), probeOwn, probeUnreadable);
                    out << line << probeFow << "# handle style category sprite x y z sprite_known nearest_mapgenie_category distance_m\n";
                    std::map<uint32_t, int> byStyle, bySprite, byCategory;
                    int atOrigin = 0;
                    for (const auto& b : probeBlips) {
                        ++byStyle[b.style];
                        ++bySprite[b.sprite];
                        ++byCategory[b.category];
                        if (b.x == 0.0f && b.y == 0.0f) {
                            ++atOrigin;
                            continue;
                        }
                        const lmap::ProbeMatch match = lmap::nearestMarker(*probeData, b.x, b.y, 60.0);
                        const lmap::Marker* m = match.marker >= 0 ? &probeData->markers[static_cast<size_t>(match.marker)] : nullptr;
                        const std::string nearText = m && m->catIndex >= 0
                            ? probeData->categories[static_cast<size_t>(m->catIndex)].name + " " + std::to_string(static_cast<int>(std::lround(match.dist)))
                            : "- -";
                        std::snprintf(line, sizeof(line), "%08X %08X %08X %08X %.1f %.1f %.1f %d ", b.handle, b.style, b.category,
                                      b.sprite, b.x, b.y, b.z,
                                      probeKnownSprites.empty() ? -1 : b.sprite == 0 ? 0 : static_cast<int>(probeKnownSprites.count(b.sprite)));
                        out << line << nearText << '\n';
                    }
                    auto summary = [&out](const char* name, const std::map<uint32_t, int>& counts) {
                        out << "# by " << name << ':';
                        char item[32];
                        for (const auto& [key, n] : counts) {
                            std::snprintf(item, sizeof(item), " %08X=%d", key, n);
                            out << item;
                        }
                        out << '\n';
                    };
                    summary("style", byStyle);
                    summary("sprite", bySprite);
                    summary("category", byCategory);
                    out << "# at (0, 0), left out: " << atOrigin << "\n\n";
                    vh::log("Blip probe: run %d written to blip_probe.txt", probeRuns);
                }
                probeBlips.clear();
            }
        }

        vh::wait(0);
    }

    leaveGame();
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        g_module = hModule;

        if (!vh::resolveViceHook()) {
            OutputDebugStringA("[LeonidaNativeMap] ViceHook.dll not found; plugin inactive.\n");
            return TRUE;
        }

        if (vh::api().keyboardHandlerRegister) {
            vh::api().keyboardHandlerRegister(onViceHookKey);
        }
        vh::api().scriptRegister(hModule, scriptMain);
        if (vh::api().unloadHandlerRegister) vh::api().unloadHandlerRegister(hModule, leaveGame);
        g_registered.store(true, std::memory_order_release);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_bridge.shutdownRequested.store(true, std::memory_order_release);
        if (g_registered.exchange(false)) {
            if (vh::api().keyboardHandlerUnregister) {
                vh::api().keyboardHandlerUnregister(onViceHookKey);
            }
            if (vh::api().scriptUnregister) {
                vh::api().scriptUnregister(g_module);
            }
        }
        if (lpReserved == nullptr) {
            g_overlay.stop(true);
        }
    }
    return TRUE;
}
