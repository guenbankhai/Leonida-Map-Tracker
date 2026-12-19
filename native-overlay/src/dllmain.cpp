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
#include "game_pin_icons.h"
#include "event_work.h"
#include "game_sync.h"
#include "overlay_window.h"
#include "shared_state.h"
#include "teleport_plan.h"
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
    // Share the BlipMap data/icons/progress folder beside the .asi!
    return modPath.parent_path() / "BlipMap";
}

void onViceHookKey(DWORD key, WORD /*repeats*/, BYTE /*scanCode*/, BOOL /*isExtended*/,
                   BOOL /*isWithAlt*/, BOOL wasDownBefore, BOOL isUpNow) {
    if (isUpNow || wasDownBefore || g_bridge.shutdownRequested.load(std::memory_order_relaxed)) return;
    if ((key == 'M' || key == VK_ESCAPE) && !g_bridge.nativeMapOpen.load(std::memory_order_relaxed) &&
        !g_bridge.menuOpen.load(std::memory_order_relaxed))
        g_bridge.pauseKeyPressed.store(true, std::memory_order_release);
    if (g_bridge.bindingKey.load(std::memory_order_acquire)) return;
    const auto matches = [key](lmap::KeyAction action) { return key != 0 && key == g_bridge.hotkey(action); };
    if (matches(lmap::KeyAction::Menu)) {
        g_bridge.toggleMenuRequested.store(true, std::memory_order_release);
    } else if (g_bridge.nativeMapOpen.load(std::memory_order_relaxed) &&
               !g_bridge.menuOpen.load(std::memory_order_relaxed)) {
        if (matches(lmap::KeyAction::Collect)) {
            g_bridge.quickCollectRequested.store(true, std::memory_order_release);
        } else if (matches(lmap::KeyAction::Teleport)) {
            g_bridge.quickTeleportRequested.store(key, std::memory_order_release);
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

bool tickTeleport(ActiveTeleport& tp) {
    using namespace vh::natives;
    if (!tp.target.valid() || !doesEntityExist(tp.target)) {
        tp.phase = ActiveTeleport::Phase::None;
        return false;
    }

    const bool going = tp.phase == ActiveTeleport::Phase::Going;
    const uint64_t nowMs = GetTickCount64();
    const auto action = tp.wait.tick(nowMs, hasCollisionLoadedAroundEntity(tp.target) != FALSE);
    if (action == lmap::TeleportWait::Action::Wait) return false;

    if (!going) {  // back at the start: its ground is there again, or will not come
        releaseTeleport(tp);
        vh::notify(tp.req.failedText.c_str());
        return false;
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
    if (!arrived && !finalProbe) return false;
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
        return true;
    }

    tp.phase = ActiveTeleport::Phase::Returning;
    tp.wait.start(nowMs);
    requestCollisionAtCoord(tp.origin);
    moveTeleportTarget(tp, tp.origin);
    return false;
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

bool fetchGameUi(vise_gameui_api_v1& ui) {
    using GetGameUi = int(VISE_CALL*)(void*, uint32_t);
    const HMODULE core = GetModuleHandleW(L"vise_core.dll");
    const auto get = core ? reinterpret_cast<GetGameUi>(GetProcAddress(core, "vise_core_get_gameui_api")) : nullptr;
    return get && get(&ui, sizeof(ui)) && ui.available;
}

// The overlay cuts the icons and the script makes them into game sprites a few per tick.
class PinIconMaker {
public:
    bool needsSwitch(uint64_t request) const { return m_asked != request; }
    bool building() const { return m_building; }

    void tick(uint64_t request, uint64_t ticks, const lmap::TickBudget& budget) {
        if (g_bridge.takePinIconsAsked(request, m_asked, m_icons)) {
            m_next = m_iconsMade = 0;
            m_building = true;
            m_sprites.clear();
            m_askedTick = ticks;
            m_retryTick = 0;
            m_loggedRefusal = false;
        }
        if (needsSwitch(request)) return;
        if (!m_building || ticks < m_retryTick) return;
        const bool canWait = ticks - m_askedTick < 600;
        if (!m_icons.empty() && !m_ui.map_sprite_add) {
            if (!m_ui.available) fetchTable();
            if (!m_ui.map_sprite_add && canWait) {
                m_retryTick = ticks + 30;
                return;
            }
        }
        while (m_next < m_icons.size() && m_ui.map_sprite_add && budget.available()) {
            const auto& icon = m_icons[m_next];
            const std::string name = "lmt_pin_" + std::to_string(icon.slot + 1);
            vise_status_t status = VISE_OK;
            const uint32_t hash = m_cache.acquire(icon, [&] {
                vise_gameui_map_sprite_v1 sprite{};
                sprite.size = sizeof(sprite);
                sprite.name = name.c_str();
                sprite.rgba = icon.rgba.data();
                sprite.width = static_cast<uint32_t>(icon.width);
                sprite.height = static_cast<uint32_t>(icon.height);
                sprite.shape = VISE_GAMEUI_MAP_SPRITE_FRAME_NONE;
                lmap::PinSpriteCache::Registration result;
                sprite.out_revision = &result.revision;
                status = m_ui.map_sprite_add(m_ui.ctx, &sprite, &result.hash);
                return status == VISE_OK ? result : lmap::PinSpriteCache::Registration{};
            }, [&](uint32_t revision, uint32_t expectedHash) {
                vise_gameui_map_sprite_v1 sprite{};
                sprite.size = sizeof(sprite);
                sprite.name = name.c_str();
                sprite.flags = VISE_GAMEUI_MAP_SPRITE_RESTORE;
                sprite.restore_revision = revision;
                uint32_t restored = 0;
                status = m_ui.map_sprite_add(m_ui.ctx, &sprite, &restored);
                return status == VISE_OK && restored == expectedHash;
            }, [] {
                vh::log("Game pins: warning: 256 sprite adds used, using fallback icons for new sprites");
            });
            if (status == VISE_ERR_UNAVAILABLE && canWait) {
                m_retryTick = ticks + 30;
                return;
            }
            if (status != VISE_OK && !m_loggedRefusal) {
                vh::log("Game pins: sprite %s refused (%d), using fallback icons", name.c_str(), static_cast<int>(status));
                m_loggedRefusal = true;
            }
            if (hash) {
                for (int id : icon.catIds) m_sprites[id] = hash;
                ++m_iconsMade;
            }
            ++m_next;
        }
        if (m_next == m_icons.size() || !m_ui.map_sprite_add) {
            vh::log("Game pins: %zu of %zu icons ready, for %zu categories", m_iconsMade, m_icons.size(), m_sprites.size());
            g_bridge.setPinIconResult(m_asked, m_sprites);
            m_building = false;
            m_iconsMade = 0;
            m_icons.clear();
            m_sprites.clear();
        }
    }

    bool releaseSprites(const lmap::TickBudget* budget = nullptr) {
        m_cache.release([&](uint32_t hash) {
            if (budget && !budget->available()) return false;
            const auto result = m_ui.map_sprite_remove(m_ui.ctx, hash);
            if (result == VISE_OK || result == VISE_ERR_NOT_FOUND) return true;
            if (!m_loggedReleaseFailure) {
                vh::log("Game pins: waiting to release outgoing sprite %08X (%d)", hash, static_cast<int>(result));
                m_loggedReleaseFailure = true;
            }
            return false;
        });
        return m_cache.active() == 0;
    }

    void logUsage() const {
        vh::log("Game pins: VISE sprite slots %zu held, %zu/64 names registered by BlipMap, other mods unavailable; sprite adds %zu/%zu",
                m_cache.active(), m_cache.names(), m_cache.adds(), lmap::kPinSpriteAddLimit);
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
        vise_gameui_api_v1 ui{};
        if (!fetchGameUi(ui)) return;
        if (ui.size < offsetof(vise_gameui_api_v1, map_sprite_remove) + sizeof(ui.map_sprite_remove) ||
            !ui.map_sprite_remove) {
            ui.map_sprite_add = nullptr;
        }
        m_ui = ui;
        vh::log("Game pins: VISE game UI table found (%u bytes)", ui.size);
    }
    vise_gameui_api_v1 m_ui{};
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> m_dimStyles;
    lmap::PinSpriteCache m_cache;
    bool m_loggedRefusal = false;
    bool m_loggedReleaseFailure = false;
    bool m_building = false;
    size_t m_next = 0, m_iconsMade = 0;
    uint64_t m_asked = 0;
    uint64_t m_askedTick = 0;
    std::vector<lmap::SharedBridge::PinIcon> m_icons;
    uint64_t m_retryTick = 0;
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

// Game pins: a game blip follows each wanted marker, with its current collected look.
struct LiveBlip {
    int handle = 0;
    lmap::SharedBridge::GamePinTarget target;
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
    bool update(lmap::SharedBridge& bridge, lmap::PlayerTelemetry& tel, bool waypointEvent, uint64_t mapCloses) {
        using namespace vh::natives;
        tel.targetMarker = {};
        tel.treasureMarkers.clear();
        if (!m_available || !tel.valid || tel.screenFadedOut) return false;
        const auto now = GetTickCount64();
        uint64_t revision = 0;
        const auto targets = bridge.readTargetMarkers(revision);
        const bool refreshDive = !targets.treasures.empty() && now >= m_waypointDue;
        if (waypointEvent || refreshDive) {
            m_waypointDue = now + 250;
            const auto previous = m_waypoint;
            m_waypoint = {};
            if (isWaypointActive()) {
                const auto pos = getWaypointCoords();
                if (std::isfinite(pos.x) && std::isfinite(pos.y)) m_waypoint = {pos.x, pos.y, true};
            }
            if (waypointEvent || previous != m_waypoint) {
                m_groundDue = 0;
            }
            if (waypointEvent) tel.waypointMapClose = mapCloses;
        }
        tel.waypoint = m_waypoint;
        if (!m_waypoint.active || targets.waypoint != m_waypoint || tel.waypointMapClose != mapCloses) return false;
        if (m_revision != revision) {
            m_revision = revision;
            m_groundDue = 0;
        }

        bool nearby = false;
        if (targets.marker) nearby = projectTarget(*targets.marker, tel, now, revision);
        for (const auto& treasure : targets.treasures) {
            const double horizontal = std::hypot(treasure.x - tel.wx, treasure.y - tel.wy);
            lmap::TargetMarkerScreen screen;
            nearby |= project(treasure.x, treasure.y, treasure.z, horizontal, tel.wz, revision, screen);
            if (screen.visible) tel.treasureMarkers.push_back(screen);
        }
        return nearby;
    }

private:
    static constexpr double kRange = 150.0;

    bool projectTarget(const lmap::TargetMarkerWorld& target, lmap::PlayerTelemetry& tel,
                       ULONGLONG now, uint64_t revision) {
        const double horizontal = std::hypot(target.x - tel.wx, target.y - tel.wy);
        if (horizontal > kRange) return false;
        if (target.z) return project(target.x, target.y, *target.z, horizontal, tel.wz, revision, tel.targetMarker);

        if (now >= m_groundDue) {
            m_groundDue = now + 1000;
            if (m_hasGround && std::isfinite(tel.wz)) {
                vh::Vector3 world{static_cast<float>(target.x), static_cast<float>(target.y), 0.0f};
                for (float lift : {2.0f, 15.0f, 45.0f}) {
                    world.z = static_cast<float>(tel.wz) + lift;
                    float z = 0.0f;
                    if (vh::natives::getGroundZAndNormal(world, &z, nullptr) && std::isfinite(z)) break;
                }
            }
        }
        return true;
    }

    static bool project(double wx, double wy, double wz, double horizontal, double playerZ,
                        uint64_t revision, lmap::TargetMarkerScreen& screen) {
        if (horizontal > kRange) return false;
        const vh::Vector3 world{static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz)};
        const double distance = std::hypot(horizontal, world.z - playerZ);
        if (!std::isfinite(distance) || distance > kRange) return false;
        float x = -1.0f, y = -1.0f;
        if (vh::natives::getScreenCoordFromWorldCoord(world, &x, &y) &&
            x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f) {
            screen = {revision, x, y, static_cast<float>(distance), true};
        }
        return true;
    }

    const bool m_available = vh::nativeAvailable(vh::natives::ID_IS_WAYPOINT_ACTIVE) &&
                             vh::nativeAvailable(vh::natives::ID_GET_WAYPOINT_COORDS) &&
                             vh::nativeAvailable(vh::natives::ID_GET_SCREEN_COORD_FROM_WORLD_COORD);
    const bool m_hasGround = vh::nativeAvailable(vh::natives::ID_GET_GROUND_Z_AND_NORMAL);
    ULONGLONG m_groundDue = 0;
    ULONGLONG m_waypointDue = 0;
    uint64_t m_revision = 0;
    lmap::TargetWaypoint m_waypoint;
};

std::string sampleFowProbe(const lmap::PlayerTelemetry& tel, size_t index) {
    struct Point {
        const char* name;
        float dx, dy;
    };
    constexpr Point points[] = {{"player", 0, 0}, {"+X", 3000, 0}, {"-X", -3000, 0},
                                {"+Y", 0, 3000}, {"-Y", 0, -3000}};
    if (index >= std::size(points)) return {};
    const auto& point = points[index];
    const vh::Vector3 at{static_cast<float>(tel.wx) + point.dx, static_cast<float>(tel.wy) + point.dy,
                         static_cast<float>(tel.wz), 0.0f};
    const bool revealed = vh::invoke<bool>(kIsLocationRevealedInFowArea, at, kFowArea);
    std::ostringstream out;
    out << "# FOW " << point.name << " (" << at.x << ", " << at.y << ", " << at.z << "): "
        << (revealed ? "revealed" : "unrevealed") << '\n';
    return out.str();
}

// What the mod changed in the game. Not inside the script: ViceHook ends it where it waits.
ActiveTeleport g_teleport;
std::unordered_map<uint64_t, LiveBlip> g_blips;

// On the script thread, waits for nothing: before ViceHook unloads the plugin, or when another copy takes over.
void leaveGame() {
    g_bridge.shutdownRequested.store(true, std::memory_order_release);  // the overlay thread ends by itself
    if (g_teleport.active()) {  // not left frozen, nor dropped from the sky
        moveTeleportTarget(g_teleport, g_teleport.origin);
        releaseTeleport(g_teleport);
    }
    for (const auto& entry : g_blips) if (blipExists(entry.second.handle)) removeBlip(entry.second.handle);
    g_blips.clear();
    g_pinIcons.releaseDimStyles();
    g_pinIcons.releaseSprites();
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
    vh::log("Initializing BlipMap v%s (base=0x%llX build=%u data=%s)",
            "1.26",
            reinterpret_cast<unsigned long long>(g_bridge.gameBase),
            g_bridge.gameVersion,
            lmap::MapDataStore::wideToUtf8(dataDir.wstring()).c_str());
    g_overlay.start(g_module, dataDir, &g_bridge);

    while (!g_bridge.startupReady.load(std::memory_order_acquire)) {
        if (g_bridge.shutdownRequested.load(std::memory_order_relaxed)) return;
        vh::wait(0);
    }
    const auto& gameItems = *g_bridge.gameItems;
    const bool measure = g_bridge.perf.enabled;
    const auto& startupConfig = g_overlay.config();
    const uint32_t defaultStyle = joaat(startupConfig.pinFallbackStyle);

    bool hasFade   = vh::nativeAvailable(ID_IS_SCREEN_FADED_OUT);

    // Collectibles the game can be asked about directly (cards, flamingos, book swaps).
    // Read on the verified build, in passes triggered by load and pause-map events.
    constexpr uint32_t kSyncBuild = lmap::kKnownGameBuild;
    std::vector<uint32_t> scanHashes;
    std::vector<bool> scanByPosition;  // 'p' items: reported with the player position, never from the first pass
    std::vector<bool> scanReported, scanAnswered;
    // Category counters (kind 'n'): the game counts finds per category, so a find whose id is
    // not in the table still shows there. When a counter rises by more than the known ids of
    // its category explain, the overlay ticks the nearest uncollected marker of the pool.
    struct CategoryCounter {
        uint32_t category = 0;
        std::string pool;
        bool answered = false;
        int unexplained = 0;      // found in the category minus known ids found, as last settled
        bool pending = false;     // a rise seen at the end of the previous pass, to be confirmed
        double pendingWx = 0.0;
        double pendingWy = 0.0;
        int poolSize = 0;         // markers of the pool
        bool completeSent = false;  // whole category found: every marker of the pool reported once
    };
    const bool hasCategoryTotal = vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES);
    const bool hasCategoryCounts = vh::nativeAvailable(ID_COLLECTABLE_GET_CATEGORY) &&
                                   vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND);
    std::vector<CategoryCounter> counters;
    std::vector<uint32_t> scanCategory;
    {
        if (g_bridge.gameVersion == kSyncBuild && vh::nativeAvailable(ID_COLLECTABLE_GET_NUM_FOUND) &&
            !gameItems.items().empty()) {
            for (const auto& item : gameItems.items()) {
                if (item.kind == 'c' || item.kind == 's' || item.kind == 'p') {
                    scanHashes.push_back(item.hash);
                    scanByPosition.push_back(item.kind == 'p');
                }
            }
            scanReported.assign(scanHashes.size(), false);
            scanAnswered.assign(scanHashes.size(), false);
            scanCategory.assign(scanHashes.size(), 0u);
            if (hasCategoryCounts) {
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
    // story character's inventory): read in the same event-driven sweep.
    constexpr uint32_t kStatGangLocationCleared = 0x7B9F9321u;  // joaat("ganglocationcleared")
    std::vector<uint32_t> opHashes, kitHashes;
    std::vector<bool> opReported, kitReported;
    {
        if (g_bridge.gameVersion == kSyncBuild && !gameItems.items().empty()) {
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
        bool answered = false;
        lmap::CounterRise counter;  // kinds x and y only
    };
    std::vector<StatItem> statItems;
    {
        const bool statsOk = vh::nativeAvailable(ID_STAT_ID_GET_BOOL) && vh::nativeAvailable(ID_STAT_ID_GET_INT);
        if (g_bridge.gameVersion == kSyncBuild && statsOk && !gameItems.items().empty()) {
            for (const auto& item : gameItems.items()) {
                lmap::GameStat stat;
                if (lmap::gameStatOf(item, stat)) statItems.push_back({item.hash, item.kind, stat});
            }
        }
        vh::log("Game sync: scanning %zu stunts, meditation spots, robbery locations and activities through the game's stats",
                statItems.size());
    }
    // A drop in overall completion also signals a save load to the collection sync.
    const bool progressOk = g_bridge.gameVersion == kSyncBuild && vh::nativeAvailable(ID_STAT_ID_GET_FLOAT);
    uint64_t progressResumeTick = 0;
    size_t statCursor = 0;
    bool statBaselineDone = false;

    size_t statLastLogged = static_cast<size_t>(-1);
    struct PathSample {
        uint64_t ms;
        double wx, wy;
    };
    std::vector<PathSample> recentPath;
    const auto pathWithin = [&](uint64_t at, uint64_t windowMs) {
        std::vector<std::pair<double, double>> result;
        for (const auto& sample : recentPath) {
            if (sample.ms <= at && at - sample.ms <= windowMs) result.emplace_back(sample.wx, sample.wy);
        }
        return result;
    };
    const bool hasCharacterInventory = vh::nativeAvailable(ID_INVENTORY_GET_CHARACTER_ID);
    size_t opCursor = 0, kitCursor = 0;

    bool extraSummaryLogged = false;
    size_t extraLastTotal = 0;
    uint32_t inventoryIds[4] = {0, 0, 0, 0};
    int inventoryCount = 0;
    bool inventoryIdsRead = false;
    bool inventoryPrepared = false;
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
    if (startupConfig.statProbe && g_bridge.gameVersion == kSyncBuild) {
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
    auto& blips = g_blips;
    std::vector<lmap::SharedBridge::GamePinTarget> blipTargets;
    struct PinStep {
        uint64_t id;
        const lmap::SharedBridge::GamePinTarget* target;
    };
    lmap::LatestWork<PinStep> pinQueue;
    uint64_t plannedLoad = 0;
    lmap::PinBuildCounts pinCounts;
    bool pinReportPending = false;
    std::vector<lmap::SharedBridge::GamePinTarget> selectedTargets;
    std::unordered_set<uint64_t> wantedIds;
    std::vector<PinStep> pinSteps;
    std::optional<decltype(blips.begin())> planLive;
    enum class PinPlanning { Idle, Budget, Select, Retire, Update };
    PinPlanning pinPlanning = PinPlanning::Idle;
    size_t selectionCursor = 0, updateCursor = 0, pinLimit = 0;
    uint32_t budgetCursor = 0, budgetUnreadable = 0;
    lmap::BlipPoolHeader budgetHeader;
    lmap::BlipPoolUsage poolUsage;
    bool pinLimited = false;
    bool replanPins = false;
    // Pin mutations pause while this cursor walks the live handles.
    bool validatePins = true;
    bool pinRebuildReportPending = false;
    std::optional<decltype(blips.begin())> validationCursor;
    lmap::MissingPinHandles missingPins;
    std::unordered_set<uint32_t> ownedHandles;
    std::vector<int64_t> liveRemoved;
    std::vector<std::pair<int64_t, uint32_t>> liveAdded;
    uint64_t gameLoad = 0;
    int modifierLogs = 0;
    constexpr uint64_t kBlipAddModifier = 0x40E921D099D2C9B5ull;  // MAP::BLIP_ADD_MODIFIER
    const bool hasModifier = vh::nativeAvailable(kBlipAddModifier);
    const uint32_t mapOnlyModifier = joaat("blip_modifier_pause_map_only");
    constexpr uint64_t kBlipSetStyle = 0x67B53D6E12269B48ull;  // MAP::_BLIP_SET_STYLE
    const bool hasBlipSetStyle = vh::nativeAvailable(kBlipSetStyle);
    bool loggedMissingDim = false;
    bool loggedRestoreFailure = false;
    std::unordered_set<uint32_t> refusedDimStyles;
    uint64_t blipSeenVersion = 0;
    const auto forgetBlip = [&](auto it) {
        ownedHandles.erase(static_cast<uint32_t>(it->second.handle));
        liveRemoved.push_back(it->second.target.mapGenieId);
        blips.erase(it);
    };
    const auto eraseBlip = [&](auto it) {
        if (blipExists(it->second.handle)) {
            removeBlip(it->second.handle);
            if (blipExists(it->second.handle)) return false;
        }
        forgetBlip(it);
        return true;
    };
    const bool hasBlipSprite = vh::nativeAvailable(ID_SET_BLIP_SPRITE);
    const bool hasBlipLabel = vh::nativeAvailable(ID_SET_BLIP_LABEL_KEY);
    const auto setBlipDetails = [&](int handle, const lmap::SharedBridge::GamePinTarget& target) {
        const uint64_t blip = static_cast<uint32_t>(handle);
        if (target.sprite != 0 && hasBlipSprite) {
            vh::invoke<void>(ID_SET_BLIP_SPRITE, blip, static_cast<uint64_t>(target.sprite), 1ull);
        }
        if (target.label != 0 && hasBlipLabel) {
            vh::invoke<void>(ID_SET_BLIP_LABEL_KEY, blip, static_cast<uint64_t>(target.label));
        }
        if (hasModifier) {
            const int mapOnly = vh::invoke<int>(kBlipAddModifier, blip, static_cast<uint64_t>(mapOnlyModifier));
            if (modifierLogs++ < 3) vh::log("Game pins: map-only modifier -> %d", mapOnly);
        }
    };
    const auto setCollectedLook = [&](int handle, uint32_t style, const lmap::SharedBridge::GamePinTarget& target) {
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
    const bool hasBlips = g_bridge.gameBase && g_bridge.gameVersion == kSyncBuild && vh::nativeAvailable(ID_BLIP_ADD_FOR_COORDS) &&
                          vh::nativeAvailable(ID_REMOVE_BLIP) && vh::nativeAvailable(ID_DOES_BLIP_EXIST);
    vh::log("Game pins: game natives %s", hasBlips ? "available" : "not available on this build");
    size_t scanCursor = 0, categoryCursor = 0;
    bool scanBaselineDone = false;  // first full pass: what was already found before this session
    bool scanPending = true, extraPending = true, statPending = true;
    bool syncAgain = false;
    bool confirmCategory = false;
    lmap::PerfLog::Phase syncPhase = lmap::PerfLog::LoadSync;
    lmap::PerfLog::Phase nextSyncPhase = lmap::PerfLog::CloseSync;
    lmap::PlayerTelemetry syncPosition;
    uint64_t syncAt = 0;
    lmap::PlayerTelemetry nextSyncPosition;
    uint64_t nextSyncAt = 0;
    bool closePending = false;
    lmap::PlayerTelemetry tel;
    vh::Ped ped{};
    bool playerReady = false;
    bool loadPending = true;
    bool snapshotPending = true;
    bool snapshotComplete = false;
    bool previousSyncEnabled = g_bridge.gameSyncEnabled.load(std::memory_order_relaxed);
    bool manualResync = false;
    std::optional<std::vector<lmap::ProbeBlip>> loadStockBlips;
    lmap::GameAnswers snapshot;
    lmap::GameReadPass snapshotReads;
    std::optional<lmap::GameReadPass> firstSnapshotReads;
    uint64_t nextSnapshotRead = 0;
    const char* loadSource = "startup";
    using SaveDataGet = decltype(vise_gameui_api_v1::save_data_get);
    SaveDataGet saveDataGet = nullptr;
    void* saveDataContext = nullptr;
    {
        vise_gameui_api_v1 ui{};
        if (fetchGameUi(ui) && ui.size >= offsetof(vise_gameui_api_v1, save_data_get) + sizeof(ui.save_data_get)) {
            saveDataGet = ui.save_data_get;
            saveDataContext = ui.ctx;
        }
    }
    // This name is only read. VISE tracks its generation even when no blob is present.
    std::vector<char> savePayload(saveDataGet ? 4096 : 0);
    uint64_t nextSaveCheck = 0;
    uint64_t saveGeneration = 0;
    uint64_t settledGeneration = 0;
    bool generationAvailable = false;
    bool targetNearby = false;
    uint64_t nextTargetSample = 0;
    uint64_t nextPlayerCheck = 0;
    uint64_t pedValidTicks = 0;
    ActiveTeleport& teleport = g_teleport;
    uint64_t closeAfterTeleportMs = 0;
    const bool hasCloseUiApps = g_bridge.gameVersion == kSyncBuild && vh::nativeAvailable(ID_CLOSE_ALL_UIAPPS);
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

    // Read Services duplicate candidates on load, map close and entry into Services.
    const bool canReadBlips = g_bridge.gameVersion == kSyncBuild && g_bridge.gameBase;
    const bool blipProbeOn = startupConfig.blipProbe && canReadBlips;
    const bool canQueryFow = blipProbeOn && vh::nativeAvailable(kIsLocationRevealedInFowArea);
    if (startupConfig.blipProbe) vh::log("Blip probe: %s", blipProbeOn ? "on" : "not on this build");
    std::vector<lmap::ProbeBlip> probeBlips;
    lmap::BlipPoolHeader probeHeader;
    uint32_t poolCursor = 0;
    std::array<lmap::ProbeBlip, 8> poolScratch;
    std::vector<lmap::ProbeBlip> stockMatches;
    lmap::ScanPassTiming stockScanTiming;
    bool usedStockDupes = false;
    size_t probeOwn = 0;
    uint32_t probeUnreadable = 0;
    int probeRuns = 0;
    bool probeReading = false;
    bool loadDupeScanAttempted = false;
    bool scanFailed = false;
    size_t mappedWithoutPosition = 0;
    uint64_t retryScanMs = 0;
    bool fullDupeScan = false;
    bool logResearchScan = false;
    ULONGLONG initialScanMs = 0;  // research only
    bool initialScanDone = false;
    ULONGLONG mapCloseScanMs = 0;
    uint64_t seenMapCloses = 0;
    std::string probeFow;
    lmap::PlayerTelemetry probePlayer;
    size_t fowPoint = 0;
    bool fowPending = false;
    const auto abandonStockScan = [&] {
        stockScanTiming.report("discarded", poolCursor);
        stockScanTiming = {};
        probeReading = false;
    };
    TargetMarkerTracker targetMarker;

    while (!g_bridge.shutdownRequested.load(std::memory_order_relaxed)) {
        ++ticks;
        uint32_t nativeCount = 0;
        vh::nativeCallCounter = measure ? &nativeCount : nullptr;
        const auto waitForTick = [&] {
            vh::nativeCallCounter = nullptr;
            if (measure) g_bridge.perf.record(lmap::PerfLog::Natives, nativeCount);
            vh::wait(0);
        };
        const bool mapOpen = g_bridge.nativeMapOpen.load(std::memory_order_acquire);
        const uint64_t mapCloses = g_bridge.nativeMapCloses.load(std::memory_order_acquire);
        const bool mapClosed = mapCloses != seenMapCloses;
        const auto closeWork = lmap::workFor(lmap::GameEvent::MapClose);
        const int pinMode = g_bridge.activePinMode.load(std::memory_order_acquire);
        const bool useStockDupes = canReadBlips && !g_bridge.stockSprites.empty() && lmap::Config::usesStockBlipDupes(pinMode);
        if (useStockDupes != usedStockDupes) {
            usedStockDupes = useStockDupes;
            if (useStockDupes) mapCloseScanMs = GetTickCount64();
            else {
                abandonStockScan();
                retryScanMs = mapCloseScanMs = 0;
            }
        }
        if (mapClosed) {
            seenMapCloses = mapCloses;
            closePending = true;
            validatePins |= closeWork.validate;
            if (useStockDupes) mapCloseScanMs = GetTickCount64() + 2000;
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
            if (tickTeleport(teleport) && mapOpen && mapCloses == teleport.req.mapCloses) {
                if (hasCloseUiApps) {
                    vh::invoke<bool>(ID_CLOSE_ALL_UIAPPS);
                    vh::log("Teleport: requested map close via UIAPPS::_CLOSE_ALL_UIAPPS");
                }
                closeAfterTeleportMs = GetTickCount64() + (hasCloseUiApps ? 400 : 0);
            }
            if (!teleport.active()) g_bridge.finishTeleport();
        } else if (g_bridge.takeTeleport(tp)) {
            startTeleport(teleport, tp);
            if (!teleport.active()) g_bridge.finishTeleport();
        }
        if (teleport.active()) {
            if (tel.targetMarker.visible || !tel.treasureMarkers.empty()) {
                tel.targetMarker = {};
                tel.treasureMarkers.clear();
                g_bridge.clearTargetTelemetry();
            }
            waitForTick();
            continue;
        }
        if (teleport.watchUntilMs != 0) watchLanding(teleport);
        if (closeAfterTeleportMs) {
            if (!mapOpen || mapCloses != teleport.req.mapCloses) {
                closeAfterTeleportMs = 0;
            } else if (GetTickCount64() >= closeAfterTeleportMs) {
                closeAfterTeleportMs = 0;
                g_bridge.teleportCloseMap.store(mapCloses + 1, std::memory_order_release);
                g_bridge.overlayWake.signal();
            }
        }

        const bool pauseKey = g_bridge.pauseKeyPressed.exchange(false, std::memory_order_acq_rel) && !mapOpen;
        lmap::TickBudget budget;
        auto resetSyncSweep = [&] {
            snapshot.clear();
            snapshotReads.groups.clear();
            inventoryPrepared = false;
            scanBaselineDone = statBaselineDone = false;
            scanCursor = categoryCursor = statCursor = opCursor = kitCursor = 0;
            std::fill(scanReported.begin(), scanReported.end(), false);
            std::fill(scanAnswered.begin(), scanAnswered.end(), false);
            std::fill(opReported.begin(), opReported.end(), false);
            std::fill(kitReported.begin(), kitReported.end(), false);
            for (auto& counter : counters) {
                counter.answered = counter.pending = counter.completeSent = false;
                counter.unexplained = 0;
            }
            for (auto& item : statItems) {
                item.answered = item.reported = false;
                item.counter = lmap::CounterRise{};
            }
            confirmCategory = false;
            scanPending = extraPending = statPending = true;
            syncPhase = lmap::PerfLog::LoadSync;
        };
        auto restartSync = [&](const char* source) {
            scanFinds.take();
            statFinds.take();
            told.clear();
            firstSnapshotReads.reset();
            nextSnapshotRead = 0;
            g_bridge.discardSyncUpdates();
            snapshotPending = true;
            snapshotComplete = false;
            loadStockBlips.reset();
            loadDupeScanAttempted = false;
            abandonStockScan();
            retryScanMs = mapCloseScanMs = 0;
            validatePins = true;
            validationCursor.reset();
            loadPending = true;
            loadSource = source;
            saveWatch = {};
            pinQueue.replace({});
            pinPlanning = PinPlanning::Idle;
            planLive.reset();
            recentPath.clear();
            syncAgain = false;
            resetSyncSweep();
        };

        const auto nowMs = GetTickCount64();
        bool checkedGeneration = false;
        // The VISE event bus has no documented story-load event. A short fade can
        // fall between ped samples, so check the cached generation at 1 Hz.
        if (saveDataGet && nowMs >= nextSaveCheck) {
            nextSaveCheck = nowMs + 1000;
            uint64_t generation = 0;
            uint32_t size = 0;
            int32_t present = -1;
            const auto status = saveDataGet(saveDataContext, "blipmap_generation", &generation, savePayload.data(),
                static_cast<uint32_t>(savePayload.size()), &size, &present);
            generationAvailable = status == VISE_OK && generation != 0;
            if (status == VISE_OK) {
                checkedGeneration = generationAvailable;
                if (generation != saveGeneration) {
                    restartSync("vise");
                    pedValidTicks = 0;
                }
                saveGeneration = generation;
            }
        }

        // Only the save watcher needs the player handle when no feature needs coordinates.
        const bool checkPlayer = ticks >= nextPlayerCheck || closePending || pauseKey;
        if (checkPlayer) {
            nextPlayerCheck = ticks + 15;
            ped = playerPedId();
            playerReady = ped.valid() && doesEntityExist(ped);
            tel.screenFadedOut = hasFade && isScreenFadedOut();
            const auto playerSign = saveWatch.player(playerReady);
            if (!generationAvailable && playerSign == lmap::SaveWatch::Sign::Gap) {
                restartSync("ped");
            }
            if (!playerReady || tel.screenFadedOut) {
                // A partial sweep that crossed a fade or ped gap cannot confirm negatives.
                if (snapshotPending && !loadPending && pedValidTicks > 0 && !mapOpen) {
                    restartSync("player readiness interrupted");
                }
                pedValidTicks = 0;
                tel.valid = false;
                tel.targetMarker = {};
                tel.treasureMarkers.clear();
                g_bridge.updateTelemetry(tel);
            }
        }
        if (playerReady && !tel.screenFadedOut) ++pedValidTicks;
        if (!generationAvailable && progressOk && pedValidTicks > 120 && ticks >= progressResumeTick) {
            progressResumeTick = ticks + 300;
            constexpr uint32_t totalProgressStat = 0xD3526971u;
            static const uint32_t owner = joaat("story000");
            alignas(16) uint64_t statId[4];
            alignas(16) uint64_t value[2] = {0, 0};
            lmap::makeStatId(totalProgressStat, 0, owner, statId);
            const bool answered = vh::invoke<int>(ID_STAT_ID_GET_FLOAT, reinterpret_cast<uint64_t>(statId),
                                                  reinterpret_cast<uint64_t>(value)) != 0;
            const float completion = std::bit_cast<float>(static_cast<uint32_t>(value[0]));
            if (answered && std::isfinite(completion) && completion >= 0.0f && completion <= 100.5f &&
                saveWatch.completion(std::min(completion, 100.0f)) == lmap::SaveWatch::Sign::Progress) {
                restartSync("completion");
            }
        }

        const bool syncEnabled = g_bridge.gameSyncEnabled.load(std::memory_order_relaxed);
        if (playerReady && !tel.screenFadedOut && g_bridge.resync.start(mapOpen)) {
            manualResync = true;
            restartSync("manual");
        } else if (syncEnabled && !previousSyncEnabled && !snapshotPending) {
            restartSync("game sync enabled");
        }
        previousSyncEnabled = syncEnabled;
        const bool loaded = loadPending && pedValidTicks > 120 && !mapOpen;
        const bool keySync = pauseKey && syncEnabled && lmap::workFor(lmap::GameEvent::PauseKey).sync;
        const bool closed = closePending && playerReady && !tel.screenFadedOut && !mapOpen;
        const bool positionEvent = loaded || closed || keySync;
        const bool waypointEvent = (loaded && lmap::workFor(lmap::GameEvent::Load).waypoint) ||
                                   (closed && closeWork.waypoint);
        const bool menuOwnsScreen = g_bridge.menuOpen.load(std::memory_order_relaxed);
        const bool targetSample = !mapOpen && !menuOwnsScreen &&
                                  g_bridge.targetWorldAvailable.load(std::memory_order_relaxed) &&
                                  (targetNearby || nowMs >= nextTargetSample);
        // Controller pause may stop the script without an M/Esc event. The full popup uses a
        // cached position from the save-watch tick in that case.
        const bool popupSample = checkPlayer && !mapOpen && !menuOwnsScreen &&
                                 g_bridge.popupDistanceNeeded.load(std::memory_order_relaxed);
        const bool researchPosition = (blipProbeOn || !statProbes.empty()) && checkPlayer;
        const bool needPosition = positionEvent || targetSample || popupSample || researchPosition;
        if (needPosition && playerReady && !tel.screenFadedOut) {
            const auto pos = getEntityCoords(ped, FALSE);
            tel.valid = std::isfinite(pos.x) && std::isfinite(pos.y);
            if (tel.valid) {
                tel.wx = pos.x;
                tel.wy = pos.y;
                tel.wz = pos.z;
                if (recentPath.empty() || nowMs - recentPath.back().ms >= 1000) {
                    recentPath.push_back({nowMs, tel.wx, tel.wy});
                    if (recentPath.size() > 120) recentPath.erase(recentPath.begin());
                }
            }
        }
        if (loaded && tel.valid) {
            loadPending = false;
            vh::log("Sync: save load detected (generation %llu, source %s)",
                    static_cast<unsigned long long>(saveGeneration), loadSource);
        }
        if (waypointEvent || targetSample) {
            targetNearby = targetMarker.update(g_bridge, tel, waypointEvent, mapCloses);
            nextTargetSample = nowMs + 100;
        }
        if (needPosition || waypointEvent) g_bridge.updateTelemetry(tel);

        if ((closed && closeWork.sync) || keySync || loaded) {
            closePending = false;
            nextSyncPhase = keySync ? lmap::PerfLog::KeySync : lmap::PerfLog::CloseSync;
            if (loaded || (!snapshotPending && !scanPending && !extraPending && !statPending)) {
                syncPosition = tel;
                syncAt = nowMs;
                scanPending = extraPending = statPending = true;
            } else if (keySync && syncPhase != lmap::PerfLog::LoadSync) {
                // Prefer the current position on the hotkey if the previous sweep has not reached it yet.
                syncPosition = tel;
                syncAt = nowMs;
                nextSyncPosition = tel;
                nextSyncAt = nowMs;
                syncAgain = true;
            } else {
                nextSyncPosition = tel;
                nextSyncAt = nowMs;
                syncAgain = true;
            }
            if (!snapshotPending) syncPhase = nextSyncPhase;
        }
        if (!syncEnabled && (scanPending || extraPending || statPending)) {
            scanPending = extraPending = statPending = syncAgain = confirmCategory = false;
            scanCursor = categoryCursor = opCursor = kitCursor = statCursor = 0;
            inventoryPrepared = false;
        }
        if (!syncEnabled && snapshotPending) {
            snapshot.clear();
            firstSnapshotReads.reset();
            snapshotComplete = true;
        }
        const bool runSync = syncEnabled && !loadPending && !mapOpen && playerReady && !tel.screenFadedOut &&
                             !snapshotComplete && nowMs >= nextSnapshotRead &&
                             (scanPending || extraPending || statPending);
        const bool readForReplacement = snapshotPending && lmap::saveGenerationChanged(settledGeneration, saveGeneration);
        const auto answer = [&](uint32_t hash, bool collected) {
            if (snapshotPending) {
                if (collected || readForReplacement) snapshot[hash] = collected;
            } else if (collected) {
                pushFoundOnce(hash);
            }
        };
        const auto syncStart = measure && runSync ? lmap::qpcNow() : 0;
        if (runSync && scanPending && budget.available()) {
            for (; scanCursor < scanHashes.size() && budget.available(); ++scanCursor) {
                if (hasCategoryCounts && !scanBaselineDone) {
                    scanCategory[scanCursor] = vh::invoke<uint32_t>(ID_COLLECTABLE_GET_CATEGORY, scanHashes[scanCursor]);
                }
                if (scanReported[scanCursor]) continue;
                const uint32_t hash = scanHashes[scanCursor];
                const int found = vh::invokeOr(-1, ID_COLLECTABLE_GET_NUM_FOUND, hash);
                if (readForReplacement) {
                    const uint32_t category = scanCategory[scanCursor];
                    auto [it, first] = snapshotReads.groups.try_emplace(category);
                    auto& reads = it->second;
                    if (first) {
                        const auto categoryId = static_cast<uint64_t>(category);
                        const int total = category && hasCategoryTotal ? vh::invokeOr(
                            -1, ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES, categoryId, uint64_t{0}) : -1;
                        const int categoryFound = category ? vh::invokeOr(
                            -1, ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND, categoryId, uint64_t{0}) : -1;
                        reads.failed = total <= 0 || categoryFound < 0 || categoryFound > total;
                        if (!reads.failed) reads.source = {static_cast<uint64_t>(total), static_cast<uint64_t>(categoryFound)};
                    }
                    if (found < 0) reads.failed = true;
                    else reads.values.emplace(hash, static_cast<uint32_t>(found));
                }
                if (found < 0) continue;
                const bool hadAnswer = scanAnswered[scanCursor];
                scanAnswered[scanCursor] = true;
                if (snapshotPending) answer(hash, found > 0);
                if (found > 0) {
                    scanReported[scanCursor] = true;
                    if (snapshotPending) continue;
                    if (!scanByPosition[scanCursor] || !scanBaselineDone || !hadAnswer) {
                        // 'p' items found before this session: no position, only a learnt marker
                        // or a complete pool can tick them (overlay thread)
                        pushFoundOnce(scanHashes[scanCursor]);
                    } else if (syncPosition.valid) {
                        scanFinds.add({scanHashes[scanCursor], syncPosition.wx, syncPosition.wy, {}});
                    }
                }
            }
            if (scanCursor == scanHashes.size()) {
                if (categoryCursor == 0) settleFinds(scanFinds, true);
                for (; categoryCursor < counters.size() && budget.available(); ++categoryCursor) {
                    auto& counter = counters[categoryCursor];
                    int known = 0;
                    for (size_t i = 0; i < scanHashes.size(); ++i) {
                        if (scanReported[i] && scanCategory[i] == counter.category) ++known;
                    }
                    const int found = vh::invokeOr(-1, ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND,
                                                      static_cast<uint64_t>(counter.category), static_cast<uint64_t>(0));
                    if (found < 0) {
                        if (readForReplacement) snapshotReads.groups[counter.category].failed = true;
                        continue;
                    }
                    const int unexplained = found - known;
                    // Reading counts titles, even when the same title has several markers.
                    if (!counter.completeSent && hasCategoryTotal && counter.poolSize > 0 && found > 0 &&
                        (counter.pool == "reading" || found == counter.poolSize) &&
                        vh::invoke<int>(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES,
                                        static_cast<uint64_t>(counter.category), static_cast<uint64_t>(0)) == found) {
                        counter.completeSent = true;
                        answer(counter.category, true);
                        vh::log("Game sync: category %08X (%s) complete, its %d markers ticked",
                                counter.category, counter.pool.c_str(), counter.poolSize);
                    }
                    if (!counter.answered) {
                        counter.answered = true;
                        counter.unexplained = unexplained;
                        vh::log("Game sync: category %08X (%s): %d found, %d by known ids",
                                counter.category, counter.pool.c_str(), found, known);
                    } else if (snapshotPending) {
                        counter.unexplained = unexplained;
                    } else if (unexplained > counter.unexplained + static_cast<int>(lmap::PassFinds::kMostAtOnce)) {
                        vh::log("Game sync: category %08X (%s): %d finds at once, taken as made before (another save)",
                                counter.category, counter.pool.c_str(), unexplained - counter.unexplained);
                        counter.unexplained = unexplained;
                        counter.pending = false;
                    } else if (unexplained > counter.unexplained && syncPosition.valid) {
                        // Confirmed over two passes: a known id that flips a little after the
                        // counter must not be taken for an unknown find
                        if (!counter.pending) {
                            counter.pending = true;
                            confirmCategory = true;
                            counter.pendingWx = syncPosition.wx;
                            counter.pendingWy = syncPosition.wy;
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
                if (categoryCursor == counters.size()) {
                    scanCursor = categoryCursor = 0;
                    scanBaselineDone = true;
                    scanPending = false;
                }
            }
        }

        // 4b. Gang locations cleared and weapon kits owned
        if (runSync && extraPending && budget.available()) {
            if (!inventoryPrepared) {
                inventoryPrepared = true;
                inventoryIdsRead = true;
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
                    constexpr uint64_t missing = 0x100000000ull;
                    rawIds[0] = vh::invokeOr(missing, ID_INVENTORY_GET_ID_FROM_PED, ped);
                    inventoryIdsRead = rawIds[0] != missing;
                    if (rawIds[0] != missing) addInventory(rawIds[0]);
                    for (uint64_t character = 0; hasCharacterInventory && character <= 2; ++character) {
                        auto& id = rawIds[character + 1];
                        id = vh::invokeOr(missing, ID_INVENTORY_GET_CHARACTER_ID, character);
                        inventoryIdsRead &= id != missing;
                        if (id != missing) addInventory(id);
                    }
                    if (!inventoryLogged || rawIds[0] != lastPedInventoryRaw) {
                        inventoryLogged = true;
                        lastPedInventoryRaw = rawIds[0];
                        vh::log("Game sync: inventory ids raw: ped=0x%llX character0=0x%llX character1=0x%llX character2=0x%llX (%d usable)",
                                static_cast<unsigned long long>(rawIds[0]), static_cast<unsigned long long>(rawIds[1]),
                                static_cast<unsigned long long>(rawIds[2]), static_cast<unsigned long long>(rawIds[3]),
                                inventoryCount);
                    }
                    if (readForReplacement) {
                        auto& reads = snapshotReads.groups[lmap::GameReadPass::statGroup('k')];
                        std::copy_n(rawIds, reads.source.size(), reads.source.begin());
                        const auto activeId = static_cast<uint32_t>(rawIds[0]);
                        reads.failed = !hasCharacterInventory || !inventoryIdsRead ||
                                       activeId == 0 || activeId == 0xFFFFFFFFu;
                    }
                }
            }
            for (; opCursor < opHashes.size() && budget.available(); ++opCursor) {
                if (opReported[opCursor]) continue;
                alignas(16) uint64_t statId[4] = {kStatGangLocationCleared, opHashes[opCursor], 0, 0};
                alignas(16) uint64_t value = 0;
                const bool answered = vh::invoke<int>(ID_STAT_ID_IS_VALID, reinterpret_cast<uint64_t>(statId)) != 0 &&
                    vh::invoke<int>(ID_STAT_ID_GET_BOOL, reinterpret_cast<uint64_t>(statId),
                                    reinterpret_cast<uint64_t>(&value)) != 0;
                if (readForReplacement) {
                    auto& reads = snapshotReads.groups[lmap::GameReadPass::statGroup('g')];
                    if (answered) reads.values.emplace(opHashes[opCursor], static_cast<uint32_t>(value));
                    else reads.failed = true;
                }
                if (answered) {
                    opReported[opCursor] = (value & 0xFFFFFFFFull) != 0;
                    answer(opHashes[opCursor], opReported[opCursor]);
                }
            }
            for (; opCursor >= opHashes.size() && kitCursor < kitHashes.size() && budget.available(); ++kitCursor) {
                if (kitReported[kitCursor]) continue;
                bool answered = inventoryCount > 0 && inventoryIdsRead;
                uint32_t ownedBy = 0;
                for (int i = 0; i < inventoryCount; ++i) {
                    const int count = vh::invokeOr(-1, ID_INVENTORY_GET_ITEM_COUNT,
                        static_cast<uint64_t>(inventoryIds[i]), static_cast<uint64_t>(kitHashes[kitCursor]), uint64_t{0});
                    if (count > 0) {
                        kitReported[kitCursor] = true;
                        if (!readForReplacement) break;
                        ownedBy |= 1u << i;
                    }
                    answered &= count >= 0;
                }
                if (readForReplacement) {
                    auto& reads = snapshotReads.groups[lmap::GameReadPass::statGroup('k')];
                    if (answered) reads.values.emplace(kitHashes[kitCursor], ownedBy);
                    else reads.failed = true;
                }
                if (answered || kitReported[kitCursor]) answer(kitHashes[kitCursor], kitReported[kitCursor]);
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
                    std::ostringstream state;
                    for (size_t i = 0; i < opHashes.size(); ++i) {
                        if (opReported[i]) state << "g " << std::hex << std::uppercase << opHashes[i] << '\n';
                    }
                    for (size_t i = 0; i < kitHashes.size(); ++i) {
                        if (kitReported[i]) state << "k " << std::hex << std::uppercase << kitHashes[i] << '\n';
                    }
                    g_bridge.setSyncState(state.str());
                }
                opCursor = kitCursor = 0;
                inventoryPrepared = false;
                extraPending = false;
            }
        }

        // 4c. Stunts and meditation spots (game stats)
        if (runSync && statPending && budget.available()) {
            for (; statCursor < statItems.size() && budget.available(); ++statCursor) {
                StatItem& item = statItems[statCursor];
                if (item.reported) continue;
                alignas(16) uint64_t statId[4];
                alignas(16) uint64_t value = 0;
                lmap::makeStatId(item.stat.base, item.stat.qualifier, item.stat.owner, statId);
                const bool answered = vh::invoke<int>(item.stat.isBool ? ID_STAT_ID_GET_BOOL : ID_STAT_ID_GET_INT,
                                                      reinterpret_cast<uint64_t>(statId),
                                                      reinterpret_cast<uint64_t>(&value)) != 0;
                if (lmap::isCounterKind(item.kind)) {  // never settled: every rise is a find, where the player was just before
                    if (answered && item.counter.next(static_cast<uint32_t>(value & 0xFFFFFFFFull)) && syncPosition.valid) {
                        auto lastPoints = pathWithin(syncAt, lmap::counterReach(item.kind).seconds * 1000ull);
                        lastPoints.emplace_back(syncPosition.wx, syncPosition.wy);
                        g_bridge.pushFoundAt(item.hash, syncPosition.wx, syncPosition.wy, std::move(lastPoints));
                    }
                    continue;
                }
                if (readForReplacement) {
                    auto& reads = snapshotReads.groups[lmap::GameReadPass::statGroup(item.kind)];
                    if (answered) reads.values.emplace(item.hash, static_cast<uint32_t>(value));
                    else reads.failed = true;
                }
                if (!answered) continue;
                const bool hadAnswer = std::exchange(item.answered, true);
                item.reported = item.stat.done(static_cast<uint32_t>(value & 0xFFFFFFFFull));
                if (snapshotPending) answer(item.hash, item.reported);
                if (snapshotPending || !item.reported) continue;
                if (!lmap::isPoolKind(item.kind) || !statBaselineDone || !hadAnswer || !syncPosition.valid) {
                    pushFoundOnce(item.hash);
                } else {
                    statFinds.add({item.hash, syncPosition.wx, syncPosition.wy, pathWithin(syncAt, 120000)});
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
                statPending = false;
            }
        }

        // Commit only after a subsequent generation check verifies the completed pass.
        const bool commitSnapshot = snapshotPending && snapshotComplete && (!useStockDupes || loadDupeScanAttempted) &&
            !loadPending && !mapOpen &&
            playerReady && !tel.screenFadedOut && (!generationAvailable || checkedGeneration || !syncEnabled);
        if (commitSnapshot) {
            std::optional<lmap::GameSnapshot> completed;
            if (syncEnabled) {
                // A generation seen while the game is still starting cannot establish a switch.
                const bool confirmedSwitch = firstSnapshotReads.has_value() && lmap::saveGenerationChanged(
                    settledGeneration, checkedGeneration ? std::optional{saveGeneration} : std::nullopt);
                completed.emplace(lmap::GameSnapshot{std::move(snapshot), confirmedSwitch});
                if (checkedGeneration) settledGeneration = saveGeneration;
            }
            g_bridge.finishLoad(++gameLoad, std::move(completed), std::exchange(loadStockBlips, std::nullopt));
            snapshotPending = snapshotComplete = false;
            firstSnapshotReads.reset();
            snapshotReads.groups.clear();
            nextSnapshotRead = 0;
        }
        const bool sweepFinished = runSync && !scanPending && !extraPending && !statPending;
        if (sweepFinished && snapshotPending) {
            if (readForReplacement && generationAvailable && !firstSnapshotReads) {
                firstSnapshotReads.emplace(std::move(snapshotReads));
                nextSnapshotRead = GetTickCount64() + lmap::GameReadPass::kSettleMs;
                resetSyncSweep();
            } else {
                if (firstSnapshotReads) snapshotReads.keepStableNegatives(*firstSnapshotReads, snapshot);
                snapshotComplete = true;
            }
        }
        if (commitSnapshot || (sweepFinished && !snapshotPending)) {
            scanPending = confirmCategory || syncAgain;
            extraPending = statPending = syncAgain;
            if (syncAgain) {
                syncPosition = nextSyncPosition;
                syncAt = nextSyncAt;
                syncPhase = nextSyncPhase;
            }
            confirmCategory = syncAgain = false;
        }
        if (measure && runSync) g_bridge.perf.elapsed(syncPhase, syncStart);

        // 5. Optional research probe (see probe_names.txt above)
        if (probeCursor < probeNames.size() && pedValidTicks > 240) {
            for (int n = 0; n < 40 && probeCursor < probeNames.size() && budget.available(); ++n, ++probeCursor) {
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

        // 5b. Research: statistics of data/stat_probe.txt
        if (statProbeCursor < statProbes.size() && scanBaselineDone && pedValidTicks > 240) {
            if (!statNativesOk) {
                vh::log("Stat probe: statistics natives not available, nothing read");
                statProbeCursor = statProbes.size();
            }
            const uint32_t story000 = joaat("story000");
            for (int n = 0; n < 24 && statProbeCursor < statProbes.size() && budget.available(); ++n, ++statProbeCursor) {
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
            for (int n = 0; n < 24 && watchCursor < statProbes.size() && budget.available(); ++watchCursor) {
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

        // Pin operations share the tick deadline with progress and pool work.
        const bool pinWorkAllowed = !loadPending && pedValidTicks > 120 && !tel.screenFadedOut && !mapOpen;
        const auto iconRequest = g_bridge.publishedIconRequest.load(std::memory_order_acquire);
        const bool switchingPins = g_pinIcons.needsSwitch(iconRequest);
        const bool pinsReady = !switchingPins && !g_pinIcons.building() && !snapshotPending && g_bridge.pinTargetsLoad.load(std::memory_order_acquire) == gameLoad &&
            g_bridge.pinTargetsMapClose.load(std::memory_order_acquire) == mapCloses &&
            g_bridge.pinTargetsIconRequest.load(std::memory_order_acquire) == iconRequest;
        const bool checkPins = pinWorkAllowed && validatePins;
        const bool hasPinRequest = blipSeenVersion != g_bridge.publishedPinVersion.load(std::memory_order_acquire);
        const bool pinWork = pinWorkAllowed && pinsReady &&
            (hasPinRequest || plannedLoad != gameLoad || pinQueue.pending() || pinPlanning != PinPlanning::Idle || replanPins);
        const bool iconWork = pinWorkAllowed && (switchingPins || g_pinIcons.building());
        const auto queueStart = measure && (checkPins || pinWork || iconWork) ? lmap::qpcNow() : 0;
        if (checkPins && !hasBlips) validatePins = false;
        if (checkPins && hasBlips && budget.available()) {
            if (!validationCursor) validationCursor = blips.begin();
            while (*validationCursor != blips.end() && budget.available()) {
                const auto live = (*validationCursor)++;
                if (missingPins.check(live->first, blipExists(live->second.handle))) forgetBlip(live);
            }
            if (*validationCursor == blips.end()) {
                validationCursor.reset();
                validatePins = false;
                replanPins = true;
                pinRebuildReportPending = true;
            }
        }
        if (iconWork && !validatePins && budget.available()) {
            if (switchingPins) {
                pinQueue.replace({});
                pinPlanning = PinPlanning::Idle;
                planLive.reset();
                replanPins = true;
                if (lmap::retirePinSet(blips, budget, eraseBlip) &&
                    g_pinIcons.releaseSprites(&budget) && budget.available()) {
                    g_pinIcons.tick(iconRequest, ticks, budget);
                }
            } else {
                g_pinIcons.tick(iconRequest, ticks, budget);
            }
        }
        if (pinWork && !validatePins && budget.available()) {
            const bool newTargets = g_bridge.takeGamePinTargets(blipSeenVersion, blipTargets, pinCounts,
                                                                gameLoad, mapCloses, iconRequest);
            if (!hasBlips) {
                plannedLoad = gameLoad;
                replanPins = false;
            } else if (newTargets || replanPins || (pinPlanning == PinPlanning::Idle && plannedLoad != gameLoad)) {
                pinReportPending = true;
                replanPins = false;
                pinPlanning = PinPlanning::Budget;
                selectionCursor = updateCursor = budgetCursor = budgetUnreadable = 0;
                pinLimit = 0;
                pinLimited = false;
                budgetHeader = {};
                poolUsage = {};
                pinQueue.replace({});
                selectedTargets.clear();
                wantedIds.clear();
                pinSteps.clear();
                planLive.reset();
            }
            const auto prepareDim = [&](lmap::SharedBridge::GamePinTarget& target) {
                if (!target.dimmed) return true;
                const bool canDim = hasBlipSetStyle && g_pinIcons.hasStyleApi();
                if (!canDim) {
                    if (!loggedMissingDim) {
                        loggedMissingDim = true;
                        vh::log("Game pins: hiding collected pins, %s unavailable",
                                hasBlipSetStyle ? "VISE map style API" : "MAP::_BLIP_SET_STYLE");
                    }
                    return false;
                }
                target.dimStyle = g_pinIcons.dimStyle(target.style ? target.style : defaultStyle, target.sprite);
                return target.dimStyle && !refusedDimStyles.contains(target.dimStyle);
            };
            if (pinPlanning == PinPlanning::Budget) {
                while (budget.available()) {
                    size_t read = 0;
                    uint32_t unreadable = 0;
                    const auto result = lmap::readBlipPool(reinterpret_cast<uintptr_t>(g_bridge.gameBase) + lmap::kBlipPoolRva,
                        &budgetHeader, nullptr, lmap::kBlipPoolMaxCount, &read, &unreadable, &budgetCursor,
                        128, &poolUsage, &ownedHandles, &budget);
                    budgetUnreadable += unreadable;
                    if (result == lmap::PoolRead::Ok && budgetCursor < budgetHeader.count) continue;

                    const size_t nonMod = poolUsage.used - poolUsage.owned;
                    if (result == lmap::PoolRead::Ok) {
                        pinLimit = lmap::allowedPins(budgetHeader.count, nonMod);
                        if (measure) {
                            vh::log("Game pins: pool capacity %u, used %zu, BlipMap %zu, stock + other mods %zu live (%zu occupied), unreadable %u, reserve %zu, allowed %zu",
                                    budgetHeader.count, poolUsage.used, poolUsage.owned, poolUsage.nonModLive,
                                    nonMod, budgetUnreadable, lmap::kBlipSafetyMargin, pinLimit);
                        }
                    } else {
                        vh::log("Game pins: budget unavailable (%s), skipping allocation", lmap::blipPoolError(result));
                    }
                    if (measure) g_pinIcons.logUsage();
                    pinLimited = blipTargets.size() > pinLimit;
                    pinPlanning = PinPlanning::Select;
                    break;
                }
            }
            if (pinPlanning == PinPlanning::Select) {
                const size_t first = selectedTargets.size();
                lmap::selectNearestPins(blipTargets, pinLimit, selectionCursor, selectedTargets, budget, prepareDim);
                for (size_t i = first; i < selectedTargets.size(); ++i) wantedIds.insert(selectedTargets[i].id);
                if (selectionCursor == blipTargets.size() || selectedTargets.size() == pinLimit) {
                    pinPlanning = PinPlanning::Retire;
                    planLive = blips.begin();
                    pinSteps.reserve(blips.size() + selectedTargets.size() * 2);
                }
            }
            if (pinPlanning == PinPlanning::Retire) {
                while (*planLive != blips.end() && budget.available()) {
                    const auto id = (*planLive)++->first;
                    if (!wantedIds.contains(id)) pinSteps.push_back({id, nullptr});
                }
                if (*planLive == blips.end()) {
                    pinPlanning = PinPlanning::Update;
                    planLive.reset();
                }
            }
            if (pinPlanning == PinPlanning::Update) {
                while (updateCursor < selectedTargets.size() && budget.available()) {
                    const auto& target = selectedTargets[updateCursor++];
                    const auto it = blips.find(target.id);
                    if (it == blips.end()) {
                        pinSteps.push_back({target.id, &target});
                        continue;
                    }
                    const auto change = lmap::pinDelta(it->second.target, target);
                    if (change == lmap::PinDelta::Replace) pinSteps.push_back({target.id, nullptr});
                    if (change != lmap::PinDelta::Keep) pinSteps.push_back({target.id, &target});
                }
                if (updateCursor == selectedTargets.size()) {
                    pinQueue.replace(std::move(pinSteps));
                    plannedLoad = gameLoad;
                    pinPlanning = PinPlanning::Idle;
                }
            }
            pinQueue.run(budget, [&](const PinStep& step) {
                const auto live = blips.find(step.id);
                if (!step.target) return live == blips.end() || eraseBlip(live);
                auto target = *step.target;
                const uint32_t style = target.style ? target.style : defaultStyle;
                if (live != blips.end()) {
                    if (live->second.target.dimmed == target.dimmed) return true;
                    if (!blipExists(live->second.handle)) {
                        forgetBlip(live);
                    } else if ((!target.dimmed || prepareDim(target)) &&
                               setCollectedLook(live->second.handle, target.dimmed ? target.dimStyle : style, target)) {
                        live->second.target = target;
                        return true;
                    } else {
                        removeBlip(live->second.handle);
                        forgetBlip(live);
                        if (target.dimmed) return true;
                    }
                }
                if (target.dimmed && !prepareDim(target)) return true;
                const vh::Vector3 pos{static_cast<float>(target.wx), static_cast<float>(target.wy), static_cast<float>(tel.wz)};
                int handle = vh::invoke<int>(ID_BLIP_ADD_FOR_COORDS, static_cast<uint64_t>(style), pos);
                bool exists = blipExists(handle);
                if (!exists && style != defaultStyle) {
                    handle = vh::invoke<int>(ID_BLIP_ADD_FOR_COORDS, static_cast<uint64_t>(defaultStyle), pos);
                    exists = blipExists(handle);
                }
                if (!exists) {
                    vh::log("Game pins: the game refused an allocation with %zu BlipMap pins live", blips.size());
                    return false;
                }
                if (target.dimmed) {
                    if (!setCollectedLook(handle, target.dimStyle, target)) {
                        removeBlip(handle);
                        return true;
                    }
                } else {
                    setBlipDetails(handle, target);
                }
                blips.emplace(step.id, LiveBlip{handle, target});
                if (pinRebuildReportPending) missingPins.created(step.id);
                ownedHandles.insert(static_cast<uint32_t>(handle));
                liveAdded.emplace_back(target.mapGenieId, static_cast<uint32_t>(handle));
                return true;
            });
        }
        if (!liveAdded.empty() || !liveRemoved.empty()) {
            g_bridge.changeLivePins(liveAdded, liveRemoved);
            liveAdded.clear();
            liveRemoved.clear();
        }
        const bool pinsSettled = pinsReady && !validatePins && plannedLoad == gameLoad &&
            !replanPins && pinPlanning == PinPlanning::Idle && !pinQueue.pending() &&
            blipSeenVersion == g_bridge.publishedPinVersion.load(std::memory_order_acquire);
        if (pinWorkAllowed && pinsSettled) {
            if (pinReportPending || pinRebuildReportPending) {
                vh::log("Pins: mode %s, target %zu, live %zu, hidden by dupes %zu, hidden by filter %zu",
                        lmap::Config::pinModeName(pinCounts.mode), pinCounts.target, blips.size(),
                        pinCounts.dupes, pinCounts.filtered);
                g_bridge.setPinStatus({pinCounts.mode, blips.size(), pinCounts.target, pinLimited});
                pinReportPending = false;
            }
            if (pinRebuildReportPending) {
                vh::log("Pins: rebuilt %zu of %zu", missingPins.rebuilt(), missingPins.checked());
                missingPins = {};
                pinRebuildReportPending = false;
            }
            if (manualResync) {
                g_bridge.resync.finish(GetTickCount64());
                g_bridge.overlayWake.signal();
                manualResync = false;
            }
        }
        if (measure && (checkPins || pinWork || iconWork)) g_bridge.perf.elapsed(lmap::PerfLog::Queue, queueStart);

        // Opening the map pauses the cursor. Leaving Services or changing saves discards it.
        const bool canScanNow = useStockDupes && lmap::canScanStockBlips(pinMode, mapOpen) &&
                                tel.valid && !tel.screenFadedOut;
        const bool fullDue = snapshotPending && !loadPending && !validatePins && !loadDupeScanAttempted;
        if (canScanNow && blipProbeOn && initialScanMs == 0) initialScanMs = nowMs + 30000;
        const bool initialDue = blipProbeOn && !initialScanDone && initialScanMs && nowMs >= initialScanMs;
        const bool closeDue = mapCloseScanMs && nowMs >= mapCloseScanMs;
        const bool retryDue = retryScanMs && nowMs >= retryScanMs;
        const bool scanDue = fullDue || (!snapshotPending && (initialDue || closeDue || retryDue));
        if (canScanNow && !probeReading && scanDue && budget.available()) {
            fullDupeScan = fullDue;
            logResearchScan = blipProbeOn && (initialDue || closeDue);
            initialScanDone |= logResearchScan && initialDue;
            if (closeDue) mapCloseScanMs = 0;
            if (logResearchScan) {
                ++probeRuns;
                probePlayer = tel;
                probeFow = canQueryFow ? "" : "# FOW native unavailable\n";
            }
            fowPending = logResearchScan && canQueryFow;
            fowPoint = 0;
            poolCursor = 0;
            probeOwn = probeUnreadable = 0;
            mappedWithoutPosition = 0;
            probeBlips.clear();
            stockMatches.clear();
            probeHeader = {};
            stockScanTiming = {};
            probeReading = true;
        }
        if (canScanNow && probeReading && budget.available() && fowPending) {
            // Keep optional native sampling separate from the pool walk.
            const auto line = sampleFowProbe(probePlayer, fowPoint++);
            fowPending = !line.empty();
            probeFow += line;
        } else if (canScanNow && probeReading && budget.available()) {
            const auto scanStart = measure ? lmap::qpcNow() : 0;
            auto result = lmap::PoolRead::Ok;
            while (budget.available()) {
                size_t read = 0;
                uint32_t unreadable = 0;
                result = lmap::readBlipPool(reinterpret_cast<uintptr_t>(g_bridge.gameBase) + lmap::kBlipPoolRva,
                    &probeHeader, poolScratch.data(), poolScratch.size(), &read, &unreadable, &poolCursor,
                    static_cast<uint32_t>(poolScratch.size()), nullptr, &ownedHandles, &budget, &probeOwn,
                    logResearchScan ? nullptr : &g_bridge.stockSprites);
                if (result != lmap::PoolRead::Ok) break;
                probeUnreadable += unreadable;
                for (size_t i = 0; i < read; ++i) {
                    const auto& blip = poolScratch[i];
                    if (!logResearchScan || g_bridge.stockSprites.contains(blip.sprite)) {
                        if (blip.positionRead) stockMatches.push_back(blip);
                        else ++mappedWithoutPosition;
                    }
                    if (logResearchScan) probeBlips.push_back(blip);
                }
                if (poolCursor == probeHeader.count) break;
            }
            if (measure) {
                const auto us = static_cast<uint64_t>((lmap::qpcNow() - scanStart) * 1000000 / lmap::qpcFrequency());
                g_bridge.perf.record(lmap::PerfLog::Scan, us);
                stockScanTiming.add(us);
            }
            if (result != lmap::PoolRead::Ok || (probeHeader.count != 0 && poolCursor == probeHeader.count)) {
                probeReading = false;
                loadDupeScanAttempted |= fullDupeScan;
                // Entity-backed blips have no fixed position in this layout.
                const bool complete = result == lmap::PoolRead::Ok && !probeUnreadable &&
                                      (!stockMatches.empty() || mappedWithoutPosition == 0);
                if (!complete) {
                    if (!scanFailed) {
                        if (result != lmap::PoolRead::Ok)
                            vh::log("Blip pool: %s, keeping duplicates and retrying", lmap::blipPoolError(result));
                        else
                            vh::log("Blip pool: unreadable %u, mapped without fixed position %zu, keeping duplicates and retrying",
                                    probeUnreadable, mappedWithoutPosition);
                    }
                    scanFailed = true;
                    retryScanMs = nowMs + 1000;
                } else {
                    if (scanFailed) vh::log("Blip pool: retry succeeded");
                    scanFailed = false;
                    retryScanMs = 0;
                    if (fullDupeScan) loadStockBlips = std::move(stockMatches);
                    else g_bridge.pushStockBlips(gameLoad, std::move(stockMatches));
                }
                if (logResearchScan && result == lmap::PoolRead::Ok) {
                    g_bridge.pushResearchBlips({probeRuns, probeHeader.count, probeOwn, probeUnreadable,
                                                probePlayer, std::move(probeFow), std::move(probeBlips)});
                }
                stockScanTiming.report(complete ? "complete" : "retry", poolCursor);
                stockScanTiming = {};
            }
        }

        waitForTick();
    }

    leaveGame();
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        g_module = hModule;

        if (!vh::resolveViceHook()) {
            OutputDebugStringA("[BlipMap] ViceHook.dll not found; plugin inactive.\n");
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
