-- Specter for Fatality (owners, Nov 10 2026: "build a lua like Primo and GS for fatality, no resolver, perfect AA and every visual").
-- Written against the Fatality Lua API of the "Creating Scripts" docs (fatality.render / config / menu / callbacks / input, csgo.* types).
-- That API has NO createmove / anti-aim hook: only the callbacks "paint", "events" and "registered_shot". So the visuals are fully done here,
-- and the anti-aim is a STATE BUILDER that drives Fatality's own anti-aim menu controls by what we are doing (stand / move / slow walk /
-- duck / air). The control names (rage > anti-aim > angles / desync ...) come from a public Fatality anti-aim lua (MadTechnology).

local Render    = fatality.render
local Config    = fatality.config
local Menu      = fatality.menu
local Callbacks = fatality.callbacks
local Input     = fatality.input

local Interfaces = csgo.interface_handler
local EntityList = Interfaces:get_entity_list()
local Globals    = Interfaces:get_global_vars()
local Engine     = Interfaces:get_engine_client()
local Events     = Interfaces:get_events()
local Cvar       = Interfaces:get_cvar()

local NAME = "specter"
local ACCENT = csgo.color(180, 160, 255, 255)
local PANEL  = csgo.color(12, 12, 16, 215)
local EDGE   = csgo.color(58, 46, 98, 255)
local WHITE  = csgo.color(235, 235, 240, 255)
local GREY   = csgo.color(160, 160, 170, 255)
local GOOD   = { 140, 225, 130 }
local BAD    = { 255, 118, 118 }

local FONT      = Render:create_font("verdana", 12, 0, 0)
local FONT_BOLD = Render:create_font("verdana", 12, 700, 0)

-- every call into the game goes through this: a nil entity or a changed netvar must never stop the callback
local function safe(fn, ...)
    local ok, a, b, c = pcall(fn, ...)
    if ok then return a, b, c end
    return nil
end

-- menu: every control sits in Visuals > Misc > Various (the group of the docs' own example), one config item each
local GROUP = { "Visuals", "Misc", "Various" }
local function checkbox(label, default)
    local item = Config:add_item("Specter " .. label, default and 1 or 0)
    Menu:add_checkbox("Specter " .. label, GROUP[1], GROUP[2], GROUP[3], item)
    return item
end

local function slider(label, default, lo, hi)
    local item = Config:add_item("Specter " .. label, default)
    Menu:add_slider("Specter " .. label, GROUP[1], GROUP[2], GROUP[3], item, lo, hi, 1)
    return item
end

local ui = {
    watermark  = checkbox("Watermark", true),
    binds      = checkbox("Binds", true),
    spectators = checkbox("Spectators", true),
    hitlog     = checkbox("Hit log", true),
    stats      = checkbox("Shot stats", true),
    speed      = checkbox("Speed bar", true),
    crosshair  = checkbox("Crosshair tag", true),
    aa_states  = checkbox("AA states", false),
}

local function on(item) return item:get_bool() end

-- ---------------------------------------------------------------- helpers
local function panel(x, y, w, h)
    Render:rect_filled(x, y, w, h, PANEL)
    Render:rect(x, y, w, h, EDGE)
    Render:rect_fade(x, y, w, 2, ACCENT, csgo.color(180, 160, 255, 0), true)
end

local function local_player()
    return safe(EntityList.get_localplayer, EntityList)
end

local function now() return Globals.realtime end

-- ---------------------------------------------------------------- watermark
local fps_smooth = 0
local function draw_watermark(screen)
    local frame = Globals.frametime
    if frame and frame > 0 then fps_smooth = fps_smooth * 0.9 + (1 / frame) * 0.1 end
    local me = local_player()
    local user = me and safe(me.get_name, me) or "player"
    local ping = safe(Engine.get_ping, Engine) or 0
    local clock = safe(os.date, "%H:%M") or ""
    local text = string.format("%s | %s | %d fps | %d ms | %s", NAME, user, math.floor(fps_smooth + 0.5), ping, clock)
    local size = Render:text_size(FONT, text)
    local w, h = size.x + 14, size.y + 8
    local x, y = screen.x - w - 10, 10
    panel(x, y, w, h)
    Render:text(FONT, x + 7, y + 4, text, WHITE)
    return y + h
end

-- ---------------------------------------------------------------- spectators
local spectators, spectators_at = {}, 0
local function scan_spectators(me)
    spectators = {}
    local mine = safe(me.get_index, me)
    for i = 1, math.min(64, safe(EntityList.get_max_players, EntityList) or 64) do
        local p = safe(EntityList.get_player, EntityList, i)
        if p and mine and i ~= mine and not safe(p.is_alive, p) and not safe(p.is_dormant, p) then
            local handle = safe(p.get_var_handle, p, "m_hObserverTarget")
            local target = handle and safe(EntityList.get_from_handle, EntityList, handle)
            if target and safe(target.get_index, target) == mine then
                spectators[#spectators + 1] = safe(p.get_name, p) or "?"
            end
        end
    end
end

local function draw_spectators(screen, top)
    local me = local_player()
    if not me then return end
    if now() - spectators_at > 0.25 then
        spectators_at = now()
        scan_spectators(me)
    end
    if #spectators == 0 then return end
    local w = 0
    for _, name in ipairs(spectators) do w = math.max(w, Render:text_size(FONT, name).x) end
    w = math.max(w + 14, 90)
    local h = 8 + 14 * (#spectators + 1)
    local x, y = screen.x - w - 10, top + 8
    panel(x, y, w, h)
    Render:text(FONT_BOLD, x + 7, y + 5, "spectators", ACCENT)
    for i, name in ipairs(spectators) do
        Render:text(FONT, x + 7, y + 5 + 14 * i, name, WHITE)
    end
end

-- ---------------------------------------------------------------- hit log + shot stats
local LOG_LIFE, LOG_MAX = 5, 7
local log = {}
local shots, hits = 0, 0
local HITGROUPS = { [1] = "head", [2] = "chest", [3] = "stomach", [4] = "left arm", [5] = "right arm",
                    [6] = "left leg", [7] = "right leg", [8] = "neck" }

local function add_log(text, color)
    table.insert(log, 1, { text = text, color = color, born = now() })
    while #log > LOG_MAX do table.remove(log) end
end

local function draw_log()
    local y = 10
    for i = #log, 1, -1 do
        local entry = log[i]
        local age = now() - entry.born
        if age > LOG_LIFE then
            table.remove(log, i)
        else
            local fade = age > LOG_LIFE - 1 and (LOG_LIFE - age) or 1
            local a = math.floor(255 * fade)
            local size = Render:text_size(FONT, entry.text)
            local w = size.x + 14
            Render:rect_filled(10, y, w, size.y + 8, csgo.color(12, 12, 16, math.floor(200 * fade)))
            Render:rect_fade(10, y, 2, size.y + 8, ACCENT, csgo.color(180, 160, 255, 0), false)
            Render:text(FONT, 17, y + 4, entry.text, csgo.color(entry.color[1], entry.color[2], entry.color[3], a))
            y = y + size.y + 11
        end
    end
end

local function draw_stats(screen)
    local rate = shots > 0 and math.floor(hits / shots * 100 + 0.5) or 0
    local text = string.format("shots %d | hits %d | %d%%", shots, hits, rate)
    local size = Render:text_size(FONT, text)
    local w, h = size.x + 14, size.y + 8
    panel(10, screen.y - h - 10, w, h)
    Render:text(FONT, 17, screen.y - h - 6, text, WHITE)
end

local function on_hurt(event)
    local me = local_player()
    if not me then return end
    local attacker = safe(EntityList.get_player_from_id, EntityList, event:get_int("attacker"))
    local victim = safe(EntityList.get_player_from_id, EntityList, event:get_int("userid"))
    if not attacker or not victim then return end
    local mine = safe(me.get_index, me)
    local a, v = safe(attacker.get_index, attacker), safe(victim.get_index, victim)
    local damage, group = event:get_int("dmg_health"), event:get_int("hitgroup")
    if a == mine and v ~= mine then
        add_log(string.format("hit %s in the %s for %d", safe(victim.get_name, victim) or "?", HITGROUPS[group] or "body", damage), GOOD)
    elseif v == mine and a ~= mine then
        add_log(string.format("hurt by %s for %d", safe(attacker.get_name, attacker) or "?", damage), BAD)
    end
end

local function on_event(event)
    if event:get_name() == "player_hurt" then
        on_hurt(event)
    end
end

local function on_shot(shot)
    shots = shots + 1
    if shot.hit and shot.hurt then
        hits = hits + 1
        return
    end
    local victim = shot.victim and safe(EntityList.get_player, EntityList, shot.victim)
    local name = victim and safe(victim.get_name, victim) or "?"
    local info = shot.shot_info
    local why = "spread"
    if info and info.has_info then
        if info.breaking_lc then why = "lag comp" elseif info.delayed_shot then why = "delayed" end
    end
    if shot.hit and not shot.hurt then why = "no damage" end
    local backtrack = info and info.has_info and info.backtrack_ticks or 0
    add_log(string.format("missed %s | %s | hc %d%% | bt %dt", name, why, math.floor(shot.hitchance or 0), backtrack), BAD)
end

Events:add_event("player_hurt")
Callbacks:add("events", function(event) safe(on_event, event) end)
Callbacks:add("registered_shot", function(shot) safe(on_shot, shot) end)

-- ---------------------------------------------------------------- speed bar and crosshair tag
local function draw_speed(screen, me)
    local v = safe(me.get_var_vector, me, "m_vecVelocity")
    if not v then return end
    local speed = math.sqrt((v.x or 0) ^ 2 + (v.y or 0) ^ 2)
    local frac = math.min(1, speed / 260)
    local w, h = 120, 6
    local x, y = math.floor(screen.x / 2 - w / 2), screen.y - 90
    Render:rect_filled(x, y, w, h, PANEL)
    Render:rect(x, y, w, h, EDGE)
    if frac > 0.01 then
        Render:rect_fade(x + 1, y + 1, math.floor((w - 2) * frac), h - 2, ACCENT, csgo.color(110, 190, 255, 255), true)
    end
    local text = string.format("%d u/s", math.floor(speed + 0.5))
    local size = Render:text_size(FONT, text)
    Render:text(FONT, math.floor(screen.x / 2 - size.x / 2), y - 15, text, GREY)
end

local function draw_crosshair(screen, state)
    local size = Render:text_size(FONT_BOLD, NAME)
    Render:text(FONT_BOLD, math.floor(screen.x / 2 - size.x / 2), math.floor(screen.y / 2) + 24, NAME, ACCENT)
    if state then
        local tag = string.lower(state)
        local tag_size = Render:text_size(FONT, tag)
        Render:text(FONT, math.floor(screen.x / 2 - tag_size.x / 2), math.floor(screen.y / 2) + 38, tag, GREY)
    end
end

-- ---------------------------------------------------------------- anti-aim states
-- The Lua API can not write the yaw / desync of a command (no createmove callback in the docs), it can only set menu controls:
-- menu:get_reference(tab, subtab, group, control). So per state we set Fatality's own yaw add, jitter and fake amount. A control
-- that is not found is skipped (named once in the console). Written only when the state or one of our sliders changes.
local AA_STATES = { "stand", "move", "slow", "duck", "air" }
local AA_LABEL  = { stand = "Stand", move = "Move", slow = "Slow walk", duck = "Duck", air = "Air" }
local AA_DEFAULT = {
    stand = { add = 0, jitter = 0,  fake = 100 },
    move  = { add = 0, jitter = 20, fake = 100 },
    slow  = { add = 0, jitter = 10, fake = -100 },
    duck  = { add = 0, jitter = 12, fake = 100 },
    air   = { add = 0, jitter = 30, fake = 100 },
}
local aa_ui = {}
for _, state in ipairs(AA_STATES) do
    local d = AA_DEFAULT[state]
    aa_ui[state] = {
        add    = slider(AA_LABEL[state] .. " yaw add", d.add, -90, 90),
        jitter = slider(AA_LABEL[state] .. " jitter range", d.jitter, 0, 90),
        fake   = slider(AA_LABEL[state] .. " fake amount", d.fake, -100, 100),
    }
end

local REFS = {
    yaw_add      = { "rage", "anti-aim", "angles", "yaw add" },
    add          = { "rage", "anti-aim", "angles", "add" },
    jitter       = { "rage", "anti-aim", "angles", "jitter" },
    jitter_range = { "rage", "anti-aim", "angles", "Jitter range" },
    fake_amount  = { "rage", "anti-aim", "desync", "fake amount" },
    slowwalk     = { "misc", "movement", "movement", "slide" },
    doubletap    = { "rage", "aimbot", "aimbot", "double tap" },
    hideshot     = { "rage", "aimbot", "aimbot", "hide shot" },
    fakeduck     = { "misc", "movement", "movement", "fake duck" },
}
local refs = {}
local function ref(name)
    local found = refs[name]
    if found == nil then
        local path = REFS[name]
        found = safe(Menu.get_reference, Menu, path[1], path[2], path[3], path[4]) or false
        refs[name] = found
        if not found then
            safe(Cvar.print_console, Cvar, "specter: menu control not found: " .. table.concat(path, " > ") .. "\n", ACCENT)
        end
    end
    return found or nil
end
local function ref_on(name)
    local r = ref(name)
    return r ~= nil and safe(r.get_bool, r) == true
end

local function aa_state(me)
    local flags = safe(me.get_var_int, me, "m_fFlags") or 0
    local v = safe(me.get_var_vector, me, "m_vecVelocity")
    local speed = v and math.sqrt((v.x or 0) ^ 2 + (v.y or 0) ^ 2) or 0
    if flags % 2 == 0 then return "air" end
    if math.floor(flags / 2) % 2 == 1 then return "duck" end
    if speed > 5 then return ref_on("slowwalk") and "slow" or "move" end
    return "stand"
end

local aa_now, aa_key = "stand", nil
local function run_aa(me)
    aa_now = aa_state(me)
    if not on(ui.aa_states) then
        aa_key = nil
        return
    end
    local cfg = aa_ui[aa_now]
    local add, jitter, fake = cfg.add:get_int(), cfg.jitter:get_int(), cfg.fake:get_int()
    local key = aa_now .. "|" .. add .. "|" .. jitter .. "|" .. fake
    if key == aa_key then return end
    aa_key = key
    local r = ref("yaw_add");      if r then r:set_bool(add ~= 0) end
    r = ref("add");                if r then r:set_int(add) end
    r = ref("jitter");             if r then r:set_bool(jitter > 0) end
    r = ref("jitter_range");       if r and jitter > 0 then r:set_int(jitter) end
    r = ref("fake_amount");        if r then r:set_int(fake) end
end

-- ---------------------------------------------------------------- binds (the cheat's own double tap / hide shot / fake duck / slow walk)
local BINDS = { { "doubletap", "double tap" }, { "hideshot", "hide shots" }, { "fakeduck", "fake duck" }, { "slowwalk", "slow walk" } }
local function draw_binds(screen)
    local active = {}
    for _, bind in ipairs(BINDS) do
        if ref_on(bind[1]) then active[#active + 1] = bind[2] end
    end
    if #active == 0 then return end
    local w, h = 110, 8 + 14 * (#active + 1)
    local x, y = 10, math.floor(screen.y / 2 - h / 2)
    panel(x, y, w, h)
    Render:text(FONT_BOLD, x + 7, y + 5, "binds", ACCENT)
    for i, name in ipairs(active) do
        Render:text(FONT, x + 7, y + 5 + 14 * i, name, WHITE)
    end
end

-- ---------------------------------------------------------------- paint
local function on_paint()
    local screen = Render:screen_size()
    local me = local_player()
    local top = 10
    if on(ui.watermark) then top = draw_watermark(screen) end
    if on(ui.spectators) then draw_spectators(screen, top) end
    if on(ui.hitlog) then draw_log() end
    if on(ui.stats) then draw_stats(screen) end
    if me and safe(me.is_alive, me) then
        run_aa(me)
        if on(ui.speed) then draw_speed(screen, me) end
        if on(ui.crosshair) then draw_crosshair(screen, AA_LABEL[aa_now]) end
        if on(ui.binds) then draw_binds(screen) end
    end
end

Callbacks:add("paint", function() safe(on_paint) end)
Cvar:print_console("specter for fatality loaded\n", ACCENT)
