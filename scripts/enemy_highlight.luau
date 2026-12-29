-- Highlight Aware Enemies by BigDutchy: shades people behind walls near you in a solid colour, with the game's own drawing.
-- Needs plugins/highlight-walls.asi; without it nothing is highlighted.
-- Switches: VISE menu (F4 or Insert) > Extensions > "Highlight Aware Enemies". Settings are remembered.
-- Writes [highlight] lines to vise.log.
local MenuBridge = require("menu_bridge")
local VERSION = "1.1.2"

local WHO = { "active", "hostile", "everyone" }
local WHO_NAMES = { active = "After you: red attacks, yellow looks", everyone = "Everyone", hostile = "Hostile only" }
-- hidden: only people the camera cannot see. all: also people in plain sight.
local SHOW = { "hidden", "all" }
local SHOW_NAMES = { hidden = "Only people you can't see", all = "Everyone, in sight too" }
local RANGES = { 10, 20, 30, 50, 80 }
local LEAVE = 3 -- metres past the range before someone is dropped, so the edge does not flicker
local MAX_PEOPLE, MAX_CHECKED = 16, 32 -- shaded at once, and checked for being in sight; the nearest ones
local SCAN_SECONDS = 0.2
-- People show through walls with focus mode's own screen effect, of which the plugin keeps only the layers that paint people and
-- paints them in our colour: alpha, blue, green, red. The game brightens dark parts, so orange needs little green.
local EFFECT = 0x0CCBB65B
-- Layer 4 (overlay 1) paints mark channel 2 and layer 9 (overlay 5) channel 4; layer 3 (overlay 0) paints everybody hidden alike. Not
-- layer 10 (overlay 6), channel 3: focus mode leaves that mark on enemies, who would be red in plain sight and not through walls.
local TWO_COLOURS = 2 ^ 4 + 2 ^ 9
local ONE_COLOUR = 2 ^ 3 + 2 ^ 4
local COLOURS = { "orange", "red", "yellow", "green", "cyan", "blue", "purple", "pink", "white" }
local COLOUR_CODES = { orange = "FF051AFF", red = "FF0000FF", yellow = "FF008CFF", blue = "FFFF5005",
    green = "FF05FF05", cyan = "FFFFC005", purple = "FFFF0560", pink = "FF6010FF", white = "FFFFFFFF" }
-- The mark's four mask channels. Focus mode's own is 0.75, 0, 0.35, 0.
local MARK = { 0.75, 0.35, 0, 0 }
local MARK_LOOKS = { 0.75, 0, 0, 0.35 }
local KEEP_SECONDS = 1 -- how long red or yellow stays after the last sign, so brief gaps do not flicker
-- 100 is the most there is: the game's gain setting, its other layers and a mark of 1 changed nothing, four coats made it weaker.
local STRENGTHS = { 100, 75, 50, 25 } -- percent, for the menu
local EDGES = { "soft", "sharp" }
local BLUR = { soft = 1, sharp = 0.1 } -- times the game's own blur
-- How much a wall hides the person: 0.05 = clearly visible, 0.85 = barely, exactly 0 = not through walls.
local HIDES = { [100] = 0.05, [75] = 0.25, [50] = 0.45, [25] = 0.65 }
local SIGHT = { 0x34C53E77, 0x2B3FA955, 0x8133DE19 - 0x100000000 } -- head, chest and hip bones
local BLOCKS = 1 + 2 + 16 -- what stops a line of sight: map, vehicles, objects
local FOCUS_WAIT = 0.3 -- seconds between the end of focus mode and our shading coming back
local RECHECK = 0.3 -- seconds between checks that the game has not stopped our effect, as the end of focus mode can
local LINGERS = { 0, 0.5, 1, 1.5, 2, 3 } -- seconds somebody stays shaded after coming into view, so running between cover does not flicker
local FADES = { 0, 0.25, 0.5, 1 } -- seconds the shading takes to go away; it always comes on at once
local DOWN_PART = 0.25 -- how much of the shading downed enemies get, when they are shown at all

type Person = { ped: string, distance: number, why: string, hidden_at: number, hidden: boolean, down: boolean, level: string?,
    level_at: number }

local function log(message: string)
    vise.log("[highlight] " .. message)
end

local function saved(key: string, choices: { any }, default: any): any
    local value = vise.storage.get(key)
    return if table.find(choices, value) then value else default
end

local on = vise.storage.get("on") ~= false
local show: string = saved("show", SHOW, "hidden")
local who: string = saved("who_v2", WHO, "active")
local range: number = saved("range", RANGES, 20)
local colour: string = saved("colour", COLOURS, "orange")
local edges: string = saved("edges", EDGES, "sharp")
local strength: number = saved("strength_v2", STRENGTHS, 100)
local linger: number = saved("linger", LINGERS, 0.5)
local fade: number = saved("fade", FADES, 0.25)
local show_down = vise.storage.get("show_down") == true

local people: { [string]: Person } = {}
local known: { [string]: Person } = {} -- everyone checked in the last scan, shaded or not
local applied: { [string]: string } = {} -- people we have marked, and how
local heard = -math.huge -- when the plugin last reported; it does so every second
vise.events.on("enemy_highlight:raised", function()
    heard = vise.time.clock()
end)
local function plugin_runs(): boolean
    return vise.time.clock() - heard < 3
end
-- Focus mode plays the same effect and marks the same people, and when it ends both are gone. So we let go of them while it is on.
local focus = false -- told by the plugin
vise.events.on("enemy_highlight:focus", function(active: any)
    focus = tostring(active) == "true"
end)
local paused, resume_at = false, 0
local stale: { [string]: boolean } = {} -- people we had marked when focus mode started
local fading_until = 0 -- somebody's shading is still going away, so the effect must stay
local playing = false -- whether we started the screen effect
local check_at: number? = nil -- when to ask whether it runs; starting is queued, so not at once
local fired: { [string]: number } = {}
local scan_wait, status_wait = 0, 0
local failed: { [string]: boolean } = {}

-- A failing call is logged once, and reads as nil.
local function ask(name: string, signature: string, ...: any): (any, any, any)
    local ok, a, b, c = pcall(vise.native.call, name, signature, ...)
    if not ok then
        if not failed[name] then
            failed[name] = true
            log(name .. " failed: " .. tostring(a))
        end
        return nil
    end
    return a, b, c
end

local function peds_near(x: number, y: number, z: number, radius: number): { string }
    local out: { string } = {}
    local set = ask("ITEMSETS::CREATE_ITEMSET", "b->i32", true)
    if set == nil then
        return out
    end
    if ask("ENTITY::_GET_ENTITIES_NEAR_POINT", "v3,f32,i32,i32->i32", x, y, z, radius, set, 1) then
        local size = ask("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", set) or 0
        for i = 0, math.min(size, 256) - 1 do
            local item = ask("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, set)
            local ped = item and ask("MISC::_GET_PED_FROM_INDEXED_ITEM", "i32->h", item)
            if ped and vise.native.handle_valid(ped) then
                table.insert(out, ped)
            end
        end
    end
    ask("ITEMSETS::DESTROY_ITEMSET", "i32->", set)
    return out
end

-- Why someone counts as an enemy, or nil.
local function hostile(ped: string, me: string): string?
    if ask("PED::IS_PED_IN_COMBAT", "h,h->b", ped, me) == true then
        return "combat"
    end
    if ask("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY", "h,h,b,b->b", ped, me, true, true) == true then
        return "hurt"
    end
    if ask("PED::IS_PED_SHOOTING", "h->b", ped) == true then
        fired[ped] = vise.time.clock()
    end
    if fired[ped] and vise.time.clock() - fired[ped] < 15 then
        return "fired"
    end
    local feeling = ask("PED::GET_RELATIONSHIP_BETWEEN_PEDS", "h,h->i32", ped, me)
    if (feeling == 4 or feeling == 5) and ask("WEAPON::IS_PED_ARMED", "h,i32->b", ped, 4) == true then
        return "armed"
    end
    return nil
end

-- "red" = attacking you, "yellow" = hostile and looking for you, nil = neither. Worked out from recorded fights.
-- Wounded people lying on the ground are "downed", awake or not. They can get up, so it only counts while it lasts.
-- Some people the game calls "incapacitated" fight on, minutes later. So it only counts for as long as they do not notice you.
-- Behaviour 7 runs on everybody knocked out or dead. In the recordings nobody who had it ever fought, aimed or noticed anything again;
-- it only stops while they are carried. The game may go on calling them "in combat".
local function is_out(ped: string): boolean
    return ask("TASK::GET_IS_TASK_ACTIVE", "h,i32->b", ped, 7) == true
end
-- Behaviour 105 runs on people lying badly wounded but awake, from the fall until they are knocked out.
-- "Downed motion" covers only the first seconds of that.
local function is_wounded(ped: string): boolean
    return ask("TASK::GET_IS_TASK_ACTIVE", "h,i32->b", ped, 105) == true
        or ask("PED::_IN_DOWNED_MOTION_STATE", "h->b", ped) == true
end
local fought: { [string]: boolean } = {} -- has fought the player, so stays yellow after giving up
local out: { [string]: boolean } = {} -- is out of the fight for good
local shown: { [string]: string } = {} -- the last level of everybody who counted, for when they go down
local function level_of(ped: string, me: string): string?
    local fights = ask("PED::IS_PED_IN_COMBAT", "h,h->b", ped, me) == true
    if fights then
        fought[ped] = true
    end
    local aware = ask("PED::_ARE_PED_AWARE_OF_ENTITY", "h,h->b", ped, me) == true
    if aware and (fights or ask("PED::_IS_PED_TARGETTING_ENTITY", "h,h,b->b", ped, me, false) == true) then
        return "red"
    elseif fights then
        return "yellow"
    end
    local feeling = ask("PED::GET_RELATIONSHIP_BETWEEN_PEDS", "h,h->i32", ped, me)
    if (feeling == 4 or feeling == 5) and (ask("PED::_IS_PED_INVESTIGATING", "h->b", ped) == true
        or aware and ask("PED::_GET_IS_PED_IN_DISPUTE_WITH_PED", "h,h->b", ped, me) == true) then
        return "yellow"
    end
    -- The game's own note of who started a fight outlasts it, and a reload of this script.
    if (feeling == 4 or feeling == 5)
        and (fought[ped] or ask("PED::_DID_PED_INITIATE_COMBAT", "h->b", ped) == true) then
        return "yellow"
    end
    return nil
end

local function mark_for(p: Person): string
    local mark = if who == "active" and p.level == "yellow" then MARK_LOOKS else MARK
    local part, hides = 1, HIDES[strength]
    if p.down and p.hidden then
        hides = 1 - (1 - hides) * DOWN_PART -- behind something this is what sets how solid they look
    elseif p.down then
        part = DOWN_PART
    end
    return string.format("%g %g %g %g %g 0", mark[1] * part, mark[2] * part, mark[3] * part, mark[4] * part, hides)
end

-- Tells the plugin a mark and gives it to somebody. The plugin changes the mark of this one call; no native can.
local function send(ped: string, mark: string, seconds: number)
    vise.events.emit("enemy_highlight:arm", string.format("%s %g", mark, seconds))
    ask("GRAPHICS::_ADD_ENTITY_TO_ENTITY_MASK_WITH_INTENSITY", "h,i32,f32->", ped, 0, 1.0)
    vise.events.emit("enemy_highlight:arm", false)
end

-- A mark stays until it is removed, so every change goes through here. nil = no mark. The plugin fades to a weaker mark or none over
-- `seconds`, and keeps the game from changing it meanwhile.
local function put(ped: string, mark: string?, seconds: number)
    if applied[ped] == mark then
        return
    end
    if not mark then
        applied[ped] = nil
        if vise.native.handle_valid(ped) then
            if plugin_runs() then
                send(ped, "0 0 0 0 0 0", seconds)
                fading_until = math.max(fading_until, vise.time.clock() + seconds)
            else
                ask("GRAPHICS::_REMOVE_ENTITY_FROM_ENTITY_MASK", "h->", ped)
            end
        end
    else
        send(ped, mark, seconds)
        applied[ped] = mark
    end
end

local function set_mask(want: boolean)
    -- Only while somebody is marked or still fading, and never without the plugin: focus mode's whole tint would show.
    local wanted = want and plugin_runs() and (next(applied) ~= nil or vise.time.clock() < fading_until)
    -- Before the effect starts, and every scan so a reloaded plugin catches up.
    -- Layers, blur, then the colours of overlays 0, 1, 4, 5 and 6.
    local paint: any = false
    if wanted and who == "active" then
        paint = string.format("%d %g 0 %s 0 %s 0", TWO_COLOURS, BLUR[edges], COLOUR_CODES.red, COLOUR_CODES.yellow)
    elseif wanted then
        paint = string.format("%d %g %s %s 0 0 0", ONE_COLOUR, BLUR[edges], COLOUR_CODES[colour], COLOUR_CODES[colour])
    end
    pcall(vise.events.emit, "enemy_highlight:layers", paint)
    if wanted ~= playing then
        playing = wanted
        ask(if wanted then "GRAPHICS::_PLAY_ANIMPOSTFX_STACKHASH" else "GRAPHICS::_STOP_ANIMPOSTFX_STACKHASH", "u32->", EFFECT)
        check_at = if wanted then vise.time.clock() + RECHECK else nil
    end
    if check_at and playing and vise.time.clock() >= check_at then
        check_at = vise.time.clock() + RECHECK
        if ask("GRAPHICS::_IS_ANIMPOSTFX_STACKHASH_PLAYING", "u32->b", EFFECT) == false then
            log("the game stopped the effect, starting again")
            playing, wanted = false, false -- the next scan starts it
        end
    end
    -- Sent every scan, so a reloaded plugin catches up; it only acts on a change. Last, so a failure leaves no effect on.
    pcall(vise.events.emit, "enemy_highlight:switch", wanted)
end

local function unmark()
    local peds = {}
    for ped in applied do
        table.insert(peds, ped)
    end
    for _, ped in peds do
        put(ped, nil, 0)
    end
end

local function clear()
    unmark()
    fading_until = 0
    set_mask(false)
    people, known = {}, {}
end

-- True if a straight line from the camera reaches any of three points on the person. From the camera, not from you: it often sees past
-- the cover you are behind. A check that fails counts as blocked.
local hit, unused = buffer.create(16), buffer.create(16)
local function in_sight(cx: number, cy: number, cz: number, ped: string, me: string): boolean
    for _, bone in SIGHT do
        local x, y, z = ask("PED::GET_PED_BONE_COORDS", "h,i32,v3->v3", ped, bone, 0, 0, 0)
        if x and (x ~= 0 or y ~= 0) then
            local id = ask("SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE", "v3,v3,i32,h,i32->i32", cx, cy, cz, x, y, z,
                BLOCKS, me, 3) -- 3: look through glass and other see-through things
            if type(id) == "number" and id ~= 0 then
                local result = ask("SHAPETEST::GET_SHAPE_TEST_RESULT", "i32,buf,buf,buf,buf,b->i32", id, hit, unused, unused, unused,
                    false)
                if result == 2 and buffer.readi32(hit, 0) == 0 then
                    return true
                end
            end
        end
    end
    return false
end

-- True while focus mode is on and shortly after. Nothing is stopped or unmarked during it: that would break focus mode itself.
local function wait_for_focus(): boolean
    if focus then
        if not paused then
            paused = true
            for ped in applied do
                stale[ped] = true
            end
            applied, people, known, playing, check_at = {}, {}, {}, false, nil
            fading_until = 0
            set_mask(false)
            log("paused for focus mode")
        end
        resume_at = vise.time.clock() + FOCUS_WAIT
        return true
    end
    if not paused then
        return false
    elseif vise.time.clock() < resume_at then
        return true
    end
    paused = false
    for ped in stale do
        if vise.native.handle_valid(ped) then
            ask("GRAPHICS::_REMOVE_ENTITY_FROM_ENTITY_MASK", "h->", ped)
        end
    end
    stale, scan_wait = {}, 0
    log("back after focus mode")
    return false
end

local function scan(me: string)
    local x, y, z = ask("ENTITY::GET_ENTITY_COORDS", "h,b->v3", me, true)
    if not x then
        return
    end
    local found: { Person } = {}
    for _, ped in peds_near(x, y, z, range + LEAVE) do
        if ped == me then
            continue
        end
        local px, py, pz = ask("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
        if not px then
            continue
        end
        local distance = math.sqrt((px - x) ^ 2 + (py - y) ^ 2 + (pz - z) ^ 2)
        local old = known[ped]
        if distance > (if old then range + LEAVE else range) then
            continue
        end
        local why: string? = nil
        local level, level_at = nil :: string?, -math.huge
        if ask("PED::IS_PED_DEAD_OR_DYING", "h,b->b", ped, true) == true or is_out(ped) then
            out[ped] = true
        elseif out[ped] and level_of(ped, me) == "red" then
            out[ped] = nil -- never seen, but somebody attacking must not look harmless
        end
        local downed = out[ped] == true
        if not downed then
            level, level_at = level_of(ped, me), vise.time.clock()
            if old and old.level and level ~= "red" and level ~= old.level and level_at - old.level_at < KEEP_SECONDS then
                level, level_at = old.level, old.level_at
            end
            downed = is_wounded(ped)
                or level ~= "red" and ask("PED::IS_PED_INCAPACITATED", "h->b", ped) == true
        end
        if downed then
            -- Only those who counted before they went down, in the colour they had.
            level, level_at = shown[ped], -math.huge
            if not show_down or not level then
                continue
            end
        elseif who == "active" then
            if not level then
                continue
            end
            why = level
        elseif who == "hostile" then
            why = hostile(ped, me)
            if not why then
                continue
            end
        end
        if not downed then
            shown[ped] = level or "red"
        end
        table.insert(found, { ped = ped, distance = distance, why = why or "-",
            hidden_at = if old then old.hidden_at else -math.huge, hidden = true, down = downed, level = level, level_at = level_at })
    end
    table.sort(found, function(a, b)
        if a.down ~= b.down then
            return b.down -- bodies never take the place of somebody standing
        end
        return a.distance < b.distance
    end)
    known = {}
    local next_people: { [string]: Person } = {}
    local cx, cy, cz = ask("CAMERA::GET_FINAL_RENDERED_CAM_COORD", "->v3")
    local shaded, now = 0, vise.time.clock()
    for i = 1, math.min(#found, MAX_CHECKED) do
        local p = found[i]
        known[p.ped] = p
        if cx and (show == "hidden" or p.down) then
            p.hidden = not in_sight(cx, cy, cz, p.ped, me)
        end
        if p.hidden or show == "all" then
            p.hidden_at = now
        end
        if shaded < MAX_PEOPLE and now - p.hidden_at <= linger then
            next_people[p.ped] = p
            shaded += 1
        end
    end

    local gone = {}
    for ped in applied do
        if not next_people[ped] then
            table.insert(gone, ped)
        end
    end
    for _, ped in gone do
        put(ped, nil, fade)
    end
    for ped, p in next_people do
        put(ped, if plugin_runs() then mark_for(p) else nil, fade) -- marked without the plugin, they would keep the wrong mark
    end
    for _, list in { fought :: any, out :: any, shown :: any } do
        for ped in table.clone(list) do
            if not vise.native.handle_valid(ped) then
                list[ped] = nil
            end
        end
    end
    set_mask(true)
    people = next_people
end

local bridge = MenuBridge.new()
local page = bridge:add_menu("enemy_highlight", "Highlight Aware Enemies", "Shows enemies behind walls")

local function set(key: string, value: any)
    local ok = vise.storage.set(key, value)
    if ok == false then
        log("could not save " .. key)
    end
    log(key .. " = " .. tostring(value))
end

-- A row that steps through choices each time it is pressed.
local function cycle(id: string, choices: { any }, get: () -> any, apply: (any) -> (), label: (any) -> string, about: string)
    page:add_action(id, label(get()), about, function()
        local at = table.find(choices, get()) or 0
        local value = choices[at % #choices + 1]
        clear()
        apply(value)
        set(id, value)
        page:set_label(id, label(value))
        scan_wait = 0
    end)
end

page:add_toggle("on", "Highlight people", "Master switch", on, function(value)
    on = value
    set("on", value)
    if not value then
        clear()
    end
end)
cycle("show", SHOW, function() return show end, function(v) show = v end,
    function(v) return "Show: " .. SHOW_NAMES[v] end, "Press to change")
cycle("who_v2", WHO, function() return who end, function(v) who = v end,
    function(v) return "Who: " .. WHO_NAMES[v] end, "Press to change")
cycle("range", RANGES, function() return range end, function(v) range = v end,
    function(v) return "Range: " .. v .. " m" end, "Press to change")
cycle("colour", COLOURS, function() return colour end, function(v) colour = v end,
    function(v) return "Colour: " .. v end, "For everyone and hostile only; the after you choice has its own")
cycle("strength_v2", STRENGTHS, function() return strength end, function(v) strength = v end,
    function(v) return "Strength: " .. v .. "%" end, "How solid people behind walls look; those in plain sight stay solid")
cycle("edges", EDGES, function() return edges end, function(v) edges = v end,
    function(v) return "Edges: " .. v end, "How blurred people behind walls are")
cycle("linger", LINGERS, function() return linger end, function(v) linger = v end,
    function(v) return if v == 0 then "Stay on in view: off" else string.format("Stay on in view: %g s", v) end,
    "How long somebody stays shaded after coming out of cover")
cycle("fade", FADES, function() return fade end, function(v) fade = v end,
    function(v) return if v == 0 then "Fade out: off" else string.format("Fade out: %g s", v) end,
    "How long the shading takes to go away; it always comes on at once")
page:add_toggle("show_down", "Still show downed enemies", "Faint shading on enemies who are dead, knocked out or lying wounded", show_down, function(value)
    show_down = value
    set("show_down", value)
    scan_wait = 0
end)
page:add_action("status", "Status: starting", "Needs both files of the mod and game build 1.0.2.1")
if not bridge:sync(true) then
    log("menu page was not accepted")
end

local function status(): string
    if not plugin_runs() then
        return "Status: plugin highlight-walls.asi is not running"
    elseif not on then
        return "Status: off"
    elseif paused then
        return "Status: waiting for focus mode"
    end
    return "Status: working"
end

local function tick(dt: number)
    bridge:poll()
    status_wait -= dt
    if status_wait <= 0 then
        status_wait = 1
        page:set_label("status", status())
    end
    if bridge:is_dirty() then
        bridge:sync()
    end
    if wait_for_focus() or not on then
        return
    end
    local me = ask("PLAYER::PLAYER_PED_ID", "->h")
    if not me or not vise.native.handle_valid(me) then
        clear()
        return
    end
    scan_wait -= dt
    if scan_wait <= 0 then
        scan_wait = SCAN_SECONDS
        scan(me)
    end
end

local last_error: string? = nil
local function guarded(what: string, fn: () -> ())
    local ok, err = pcall(fn)
    if not ok and tostring(err) ~= last_error then
        last_error = tostring(err)
        log(what .. " error: " .. last_error)
    end
end

vise.on_tick(function(dt)
    guarded("tick", function()
        tick(dt)
    end)
end)

vise.on_unload(function(reason: string)
    -- Natives do not run during shutdown.
    if reason ~= "shutdown" then
        clear()
    end
end)

log("loaded " .. VERSION)
