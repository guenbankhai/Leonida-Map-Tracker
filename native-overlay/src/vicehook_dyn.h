#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

namespace vh {

#pragma pack(push, 1)
struct Entity {
    uint64_t a = 0;
    uint64_t b = 0;
    bool valid() const { return a != 0 || b != 0; }
    bool operator==(const Entity& o) const { return a == o.a && b == o.b; }
    bool operator!=(const Entity& o) const { return !(*this == o); }
};
using Ped = Entity;
using Vehicle = Entity;
using Object = Entity;

struct Vector3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float _w = 0.0f;
};
#pragma pack(pop)

static_assert(sizeof(Entity) == 16, "Entity must be 16 bytes");
static_assert(sizeof(Vector3) == 16, "Vector3 must be 16 bytes");

using Hash = uint32_t;
using Any = uint64_t;

static constexpr uint32_t BLOCK_KEYBOARD = 1;
static constexpr uint32_t BLOCK_PAD_NAV = 2;

struct VhPad {
    WORD buttons = 0;
    BYTE leftTrigger = 0;
    BYTE rightTrigger = 0;
    SHORT thumbLX = 0;
    SHORT thumbLY = 0;
    SHORT thumbRX = 0;
    SHORT thumbRY = 0;
};

using KeyboardHandler = void (*)(DWORD key, WORD repeats, BYTE scanCode, BOOL isExtended,
                                 BOOL isWithAlt, BOOL wasDownBefore, BOOL isUpNow);

// Dynamic bindings to ViceHook.dll (compatible with v0.3.3 through v0.6.x+)
struct Api {
    void (*scriptRegister)(HMODULE, void (*)()) = nullptr;
    void (*scriptUnregister)(HMODULE) = nullptr;
    void (*scriptWait)(DWORD) = nullptr;
    void (*unloadHandlerRegister)(HMODULE, void (*)()) = nullptr;  // since ViceHook 0.10.0
    void (*nativeInit)(uint64_t) = nullptr;
    void (*nativePush64)(uint64_t) = nullptr;
    uint64_t* (*nativeCall)() = nullptr;
    BOOL (*nativeExists)(uint64_t) = nullptr;
    void (*keyboardHandlerRegister)(KeyboardHandler) = nullptr;
    void (*keyboardHandlerUnregister)(KeyboardHandler) = nullptr;
    void (*blockGameInput)(uint32_t) = nullptr;
    void (*blockGameKey)(int) = nullptr;
    BOOL (*getPadState)(VhPad*) = nullptr;
    BOOL (*gameInView)() = nullptr;
    void (*showNotification)(const char*) = nullptr;
    void (*logLine)(const char*) = nullptr;
    uint32_t (*getHookVersion)() = nullptr;
    uint32_t (*getGameVersion)() = nullptr;
    void* (*getGameBase)() = nullptr;

    bool resolved = false;
};

Api& api();
bool resolveViceHook();
void log(const char* fmt, ...);
void notify(const std::string& utf8);

inline void wait(DWORD ms) {
    if (api().scriptWait) api().scriptWait(ms);
}

template <typename T>
inline void push(const T& v) {
    static_assert(sizeof(T) <= 16, "Native arg max 16 bytes");
    auto& a = api();
    if constexpr (std::is_same_v<T, bool>) {
        a.nativePush64(v ? 1ull : 0ull);
    } else if constexpr (sizeof(T) <= 8) {
        uint64_t c = 0;
        std::memcpy(&c, &v, sizeof(T));
        a.nativePush64(c);
    } else {
        uint64_t c[2] = {0, 0};
        std::memcpy(c, &v, sizeof(T));
        a.nativePush64(c[0]);
        a.nativePush64(c[1]);
    }
}

template <typename R, typename... Args>
inline R invoke(uint64_t id, Args... args) {
    auto& a = api();
    if (!a.nativeInit || !a.nativePush64 || !a.nativeCall) {
        if constexpr (!std::is_void_v<R>) return R{};
        else return;
    }
    a.nativeInit(id);
    (push(args), ...);
    uint64_t* ret = a.nativeCall();
    if constexpr (!std::is_void_v<R>) {
        R out{};
        if (ret) {
            if constexpr (std::is_same_v<R, bool>) {
                out = (ret[0] & 0xFF) != 0;
            } else {
                std::memcpy(&out, ret, sizeof(R));
            }
        }
        return out;
    }
}

inline bool nativeAvailable(uint64_t id) {
    return api().nativeExists && api().nativeExists(id) != FALSE;
}

// Verified native IDs of the game (from 0x000NULL/vicehook sdk/inc/natives.h)
namespace natives {
constexpr uint64_t ID_PLAYER_PED_ID                     = 0x6471F11FF69D8A77ull;
constexpr uint64_t ID_DOES_ENTITY_EXIST                 = 0xD1F0E9882BD42914ull;
constexpr uint64_t ID_GET_ENTITY_COORDS                 = 0x6C660BB25792A0F9ull;
constexpr uint64_t ID_GET_ENTITY_HEADING                = 0x91D0AAF83DCF226Aull;
constexpr uint64_t ID_GET_ENTITY_SPEED                  = 0x5ACC207E04945AEFull;
constexpr uint64_t ID_GET_GAMEPLAY_CAM_ROT              = 0xA7D6A859FDAD2D4Aull;
constexpr uint64_t ID_IS_PED_SITTING_IN_ANY_VEHICLE     = 0x124601077D955A79ull;
constexpr uint64_t ID_GET_VEHICLE_PED_IS_USING          = 0xE5D157829F6B52FEull;
constexpr uint64_t ID_SET_ENTITY_COORDS_NO_OFFSET       = 0x53E25C7ADC65CCAEull;
constexpr uint64_t ID_FREEZE_ENTITY_POSITION            = 0x294E68AB82610485ull;
constexpr uint64_t ID_REQUEST_COLLISION_AT_COORD        = 0x9D5FCC36F5C8DF0Eull;
constexpr uint64_t ID_HAS_COLLISION_LOADED_AROUND_ENT   = 0xAD4630A3414E9FF6ull;
constexpr uint64_t ID_GET_GROUND_Z_AND_NORMAL           = 0x9CE61954D5D63565ull;
constexpr uint64_t ID_SET_ENTITY_VELOCITY               = 0x91692E90E3664484ull;  // (Entity, Vector3)
constexpr uint64_t ID_GET_WATER_HEIGHT_NO_WAVES         = 0x5D9D3FC0230C96F5ull;  // (Vector3, float*) -> BOOL
constexpr uint64_t ID_GET_SCREEN_COORD_FROM_WORLD_COORD = 0x3374F13934AF2850ull;
constexpr uint64_t ID_IS_WAYPOINT_ACTIVE                = 0x3954A11BDFD4E440ull;
constexpr uint64_t ID_GET_WAYPOINT_COORDS               = 0x3C0878C4D64CF2F8ull;
constexpr uint64_t ID_SET_WAYPOINT_OFF                  = 0xFDF2CBC60573BE17ull;
constexpr uint64_t ID_IS_SCREEN_FADED_OUT               = 0x20D007B80AB8D37Full;
// COLLECTABLE::_COLLECTABLE_GET_NUM_FOUND(uint itemHash) -> int, build 1794606036
constexpr uint64_t ID_COLLECTABLE_GET_NUM_FOUND         = 0xB2C37E9607C2C225ull;
// Research probe only: other read-only questions about a collectable (all take ids by value)
constexpr uint64_t ID_COLLECTABLE_GET_NUM_TURNED_IN     = 0x2BB9115365FC0DD5ull;
constexpr uint64_t ID_COLLECTABLE_GET_CATEGORY          = 0xE5A161098DA2AD0Dull;
constexpr uint64_t ID_COLLECTABLE_GET_SUBCATEGORY       = 0x99A897B09FAD4B21ull;
constexpr uint64_t ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND        = 0x2FF01EA5AB9E37DEull;
constexpr uint64_t ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES = 0x9D152BCB9D354824ull;
// STATS::STAT_ID_IS_VALID(sStatId*) -> bool, STATS::STAT_ID_GET_BOOL(sStatId*, out*) -> bool
constexpr uint64_t ID_STAT_ID_IS_VALID                  = 0xE368BC003B701E68ull;
constexpr uint64_t ID_STAT_ID_GET_BOOL                  = 0x518C0B70EE4A192Dull;
constexpr uint64_t ID_STAT_ID_GET_INT                   = 0x37FD10C1898043D5ull;
constexpr uint64_t ID_STAT_ID_GET_FLOAT                 = 0x63953AB228519363ull;
// INVENTORY: id of a ped's inventory, id of a story character's inventory (0..2),
// and how many of an item an inventory holds (inventoryId, itemHash, bool) -> int
constexpr uint64_t ID_INVENTORY_GET_ID_FROM_PED         = 0x5C09919CEC2DCB5Dull;
constexpr uint64_t ID_INVENTORY_GET_CHARACTER_ID        = 0x1D700EA3D8997483ull;
constexpr uint64_t ID_INVENTORY_GET_ITEM_COUNT          = 0x0368842118780FA2ull;
// MAP/HUD blips (build 1794606036): BLIP_ADD_FOR_COORDS(styleHash, vector3) -> int handle,
// DOES_BLIP_EXIST(handle), GET_BLIP_COORDS(handle), SET_BLIP_COORDS(handle, vector3)
constexpr uint64_t ID_BLIP_ADD_FOR_COORDS               = 0x09692FFDAAB262ACull;
constexpr uint64_t ID_DOES_BLIP_EXIST                   = 0xBF7F4C4E327D05E8ull;
constexpr uint64_t ID_GET_BLIP_COORDS                   = 0x684259FCDFE3CE68ull;
constexpr uint64_t ID_SET_BLIP_COORDS                   = 0x1DC2B631B0098B0Aull;
// SET_BLIP_SPRITE(handle, spriteHash, bool): all by value
constexpr uint64_t ID_SET_BLIP_SPRITE                   = 0xF812ADA38B08B2CDull;
// _SET_BLIP_LABEL_KEY(handle, text key): by value; the text of the game's card on the blip
constexpr uint64_t ID_SET_BLIP_LABEL_KEY                = 0xDDBB343E2839E45Eull;
// REMOVE_BLIP(int* handle): reads the handle through the pointer and zeroes it
constexpr uint64_t ID_REMOVE_BLIP                       = 0xB8555AB50D3C3625ull;

inline Ped playerPedId() { return invoke<Ped>(ID_PLAYER_PED_ID); }
inline BOOL doesEntityExist(Entity e) { return invoke<BOOL>(ID_DOES_ENTITY_EXIST, e); }
inline Vector3 getEntityCoords(Entity e, BOOL alive = FALSE) { return invoke<Vector3>(ID_GET_ENTITY_COORDS, e, alive); }
inline float getEntityHeading(Entity e) { return invoke<float>(ID_GET_ENTITY_HEADING, e); }
inline float getEntitySpeed(Entity e) { return invoke<float>(ID_GET_ENTITY_SPEED, e); }
inline Vector3 getGameplayCamRot(int order = 2) { return invoke<Vector3>(ID_GET_GAMEPLAY_CAM_ROT, order); }
inline BOOL isPedSittingInAnyVehicle(Ped p) { return invoke<BOOL>(ID_IS_PED_SITTING_IN_ANY_VEHICLE, p); }
inline Vehicle getVehiclePedIsUsing(Ped p, BOOL p1 = FALSE) { return invoke<Vehicle>(ID_GET_VEHICLE_PED_IS_USING, p, p1); }
inline void setEntityCoordsNoOffset(Entity e, Vector3 pos, BOOL xAxis = FALSE, BOOL yAxis = FALSE, BOOL zAxis = FALSE, float p5 = 0.0f) {
    invoke<void>(ID_SET_ENTITY_COORDS_NO_OFFSET, e, pos, xAxis, yAxis, zAxis, p5);
}
inline void freezeEntityPosition(Entity e, BOOL toggle) { invoke<void>(ID_FREEZE_ENTITY_POSITION, e, toggle); }
inline void requestCollisionAtCoord(Vector3 pos) { invoke<void>(ID_REQUEST_COLLISION_AT_COORD, pos); }
inline BOOL hasCollisionLoadedAroundEntity(Entity e) { return invoke<BOOL>(ID_HAS_COLLISION_LOADED_AROUND_ENT, e); }
inline BOOL getGroundZAndNormal(Vector3 pos, float* outZ, Vector3* outNormal) {
    // The game writes the normal with an aligned 16-byte store: on an unaligned address the native
    // faults, and ViceHook stops calling it after three faults.
    alignas(16) float z[4] = {};
    alignas(16) Vector3 normal{};
    const BOOL found = invoke<BOOL>(ID_GET_GROUND_Z_AND_NORMAL, pos, reinterpret_cast<uint64_t>(z),
                                    reinterpret_cast<uint64_t>(&normal));
    if (outZ) *outZ = z[0];
    if (outNormal) *outNormal = normal;
    return found;
}
inline bool getScreenCoordFromWorldCoord(Vector3 world, float* x, float* y) {
    return invoke<bool>(ID_GET_SCREEN_COORD_FROM_WORLD_COORD, world, x, y);
}
inline BOOL isWaypointActive() { return invoke<BOOL>(ID_IS_WAYPOINT_ACTIVE); }
inline Vector3 getWaypointCoords() { return invoke<Vector3>(ID_GET_WAYPOINT_COORDS); }
inline BOOL isScreenFadedOut() { return invoke<BOOL>(ID_IS_SCREEN_FADED_OUT); }
}  // namespace natives

}  // namespace vh
