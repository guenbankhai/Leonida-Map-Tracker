--!strict
-- Leonida Map Tracker, game pins: the MapGenie icon of each category as a map sprite of the game.
-- Made by scripts/build_game_pins.py. The map mod reads the sprite hashes from vise.log.

local GameUI = require("game_ui")

local ICONS: { { number } } = {
    { 29082, 1 },
    { 29083, 2 },
    { 29216, 3 },
    { 29092, 4 },
    { 29096, 5 },
    { 29097, 6 },
    { 29186, 7 },
    { 29183, 8 },
    { 29244, 9 },
    { 29246, 9 },
    { 29245, 9 },
    { 29185, 10 },
    { 29270, 11 },
    { 29271, 11 },
    { 29272, 11 },
    { 29273, 11 },
    { 29274, 11 },
    { 29275, 11 },
    { 29276, 11 },
    { 29277, 11 },
    { 29278, 11 },
    { 29279, 11 },
    { 29280, 11 },
    { 29281, 11 },
    { 29282, 11 },
    { 29283, 11 },
    { 29284, 11 },
    { 29285, 11 },
    { 29286, 11 },
    { 29287, 11 },
    { 29288, 11 },
    { 29289, 11 },
    { 29290, 11 },
    { 29291, 11 },
    { 29292, 11 },
    { 29293, 11 },
    { 29294, 11 },
    { 29150, 12 },
    { 29155, 13 },
    { 29093, 14 },
    { 29166, 15 },
    { 29182, 16 },
    { 29120, 14 },
    { 29143, 17 },
    { 29144, 18 },
    { 10296, 2 },
    { 29146, 19 },
    { 29148, 20 },
    { 29149, 21 },
    { 29167, 22 },
    { 29168, 22 },
    { 29169, 22 },
    { 29170, 22 },
    { 29171, 22 },
    { 29172, 22 },
    { 29173, 22 },
    { 29174, 22 },
    { 29175, 22 },
    { 29176, 22 },
    { 29177, 22 },
    { 29178, 22 },
    { 29112, 22 },
    { 29113, 22 },
    { 29114, 22 },
    { 29179, 22 },
    { 29180, 22 },
    { 29181, 22 },
    { 29065, 23 },
    { 29066, 23 },
    { 29067, 23 },
    { 29152, 23 },
    { 29153, 23 },
    { 29159, 24 },
    { 29163, 24 },
    { 29165, 24 },
    { 29162, 24 },
    { 29161, 24 },
    { 29158, 24 },
    { 29154, 24 },
    { 29164, 24 },
    { 29156, 24 },
    { 29160, 24 },
    { 29157, 24 },
    { 29011, 25 },
    { 29196, 26 },
    { 29028, 27 },
    { 29099, 28 },
    { 29019, 29 },
    { 29057, 30 },
    { 29059, 31 },
    { 29060, 32 },
    { 29142, 33 },
    { 29133, 34 },
    { 29134, 35 },
    { 29135, 36 },
    { 29136, 37 },
    { 29137, 38 },
    { 29138, 39 },
    { 29139, 40 },
    { 29140, 41 },
    { 29141, 42 },
    { 29021, 43 },
    { 29030, 44 },
    { 29031, 45 },
    { 29041, 46 },
    { 29022, 47 },
    { 29023, 48 },
    { 29024, 49 },
    { 29025, 50 },
    { 29026, 51 },
    { 29027, 52 },
    { 29037, 53 },
    { 29051, 54 },
    { 29052, 55 },
    { 29054, 56 },
    { 29029, 57 },
    { 29032, 58 },
    { 29033, 59 },
    { 29034, 60 },
    { 29035, 61 },
    { 29036, 62 },
    { 29038, 63 },
    { 29039, 64 },
    { 29040, 65 },
    { 29062, 66 },
    { 29063, 67 },
    { 29042, 68 },
    { 29043, 69 },
    { 29044, 70 },
    { 29045, 71 },
    { 29046, 72 },
    { 29047, 73 },
    { 29048, 74 },
    { 29049, 75 },
    { 29050, 76 },
    { 29053, 77 },
    { 29055, 78 },
    { 29056, 79 },
    { 29013, 80 },
    { 29015, 81 },
    { 29061, 82 },
    { 29017, 83 },
    { 29084, 84 },
    { 29085, 85 },
    { 29086, 86 },
    { 29087, 87 },
    { 29088, 88 },
    { 29089, 84 },
    { 29090, 84 },
    { 29091, 84 },
}

local cellSprite: { [number]: number } = {}
local nextIcon = 1
local ready = false
local full = false

vise.on_tick(function(_dt)
    if nextIcon > #ICONS then
        return
    end
    if not ready then
        GameUI.update()
        if not GameUI.capabilities.map_sprites then
            return
        end
        ready = true
        vise.log("LMT_PINS start " .. tostring(#ICONS))
    end
    for _ = 1, 8 do
        local entry = ICONS[nextIcon]
        if entry == nil then
            vise.log("LMT_PINS done")
            return
        end
        nextIcon += 1
        local cat, cell = entry[1], entry[2]
        local sprite = cellSprite[cell]
        if sprite == nil and full then
            continue
        end
        if sprite == nil then
            local made, err = GameUI.map.sprite("lmt_pin_" .. tostring(cell), { image = "leonida_pins/" .. tostring(cell) .. ".png", frame = "none" })
            if made == nil then
                vise.log("LMT_PINS fail " .. tostring(cell) .. " " .. tostring(err))
                full = err == "out_of_memory"
                continue
            end
            sprite = made
            cellSprite[cell] = made
        end
        vise.log(string.format("LMT_SPRITE %d %08X", cat, sprite :: number))
    end
end)
