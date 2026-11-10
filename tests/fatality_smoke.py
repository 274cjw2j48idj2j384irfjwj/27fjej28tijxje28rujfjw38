"""Loads specter_fatality.lua in a mock of the Fatality Lua API (docs: Creating Scripts) and drives paint / events / registered_shot.
Run: python3 tests/fatality_smoke.py   (needs `pip install lupa`)"""
import sys
from lupa import LuaRuntime

lua = LuaRuntime(unpack_returned_tuples=True)
lua.execute(r'''
CALLS = { rect = 0, text = 0, fade = 0, filled = 0 }
CBS, CHECKS, CFG = {}, {}, {}
local function value(v)
  return { v = v, get_bool = function(s) return s.v ~= 0 and s.v ~= false end, get_int = function(s) return s.v end,
    set_int = function(s, x) s.v = x end, set_bool = function(s, x) s.v = x and 1 or 0 end, set_float = function(s, x) s.v = x end }
end
local function vec(x, y, z) return { x = x, y = y, z = z } end
csgo = { color = function(r, g, b, a) return { r = r, g = g, b = b, a = a } end, vector2 = vec, vector3 = vec }
local players = {}
local function player(i, name, alive, spec_of)
  return { idx = i, get_index = function() return i end, get_name = function() return name end,
    is_alive = function() return alive end, is_dormant = function() return false end,
    get_var_handle = function() return spec_of end,
    get_var_int = function() return 1 end,
    get_var_vector = function() return vec(120, 90, 0) end }
end
players[1] = player(1, "me", true, nil)
players[2] = player(2, "enemy", true, nil)
players[3] = player(3, "watcher", false, 1)
local entity_list = {
  get_localplayer = function() return players[1] end,
  get_player = function(_, i) return players[i] end,
  get_player_from_id = function(_, id) return players[id] end,
  get_from_handle = function(_, h) return players[h] end,
  get_max_players = function() return 64 end }
local events = { added = {}, add_event = function(s, n) s.added[#s.added + 1] = n end }
csgo.interface_handler = {
  get_entity_list = function() return entity_list end,
  get_global_vars = function() return { realtime = 100, frametime = 0.005 } end,
  get_engine_client = function() return { get_ping = function() return 42 end } end,
  get_events = function() return events end,
  get_cvar = function() return { print_console = function() end } end }
fatality = {
  render = { create_font = function() return {} end, screen_size = function() return vec(1920, 1080) end,
    text_size = function(_, _, t) return vec(#t * 6, 12) end,
    rect_filled = function() CALLS.filled = CALLS.filled + 1 end, rect = function() CALLS.rect = CALLS.rect + 1 end,
    rect_fade = function() CALLS.fade = CALLS.fade + 1 end, text = function() CALLS.text = CALLS.text + 1 end },
  config = { add_item = function(_, name, d) local v = value(d); CFG[name] = v; return v end },
  menu = { add_checkbox = function(_, name) CHECKS[#CHECKS + 1] = name end, add_slider = function(_, name) SLIDERS = (SLIDERS or 0) + 1 end,
    get_reference = function(_, a, b, c, d)
      local k = a .. ">" .. b .. ">" .. c .. ">" .. d
      if d == "fake amount" then return nil end   -- a control the build does not have
      REFS_SEEN = REFS_SEEN or {}
      REFS_SEEN[k] = REFS_SEEN[k] or value(d == "double tap" and 1 or 0)
      return REFS_SEEN[k]
    end },
  callbacks = { add = function(_, n, f) CBS[n] = f end },
  input = {} }
function EVENT(name, ints)
  CBS.events({ get_name = function() return name end, get_int = function(_, k) return ints[k] end })
end
''')
lua.execute(open('specter_fatality.lua').read())
ok = True
def check(label, cond):
    global ok
    print(("ok   " if cond else "FAIL ") + label)
    ok = ok and bool(cond)
g = lua.globals()
check("8 checkboxes, 15 AA sliders", len(g.CHECKS) == 8 and g.SLIDERS == 15)
lua.execute('CBS.paint()')
check("paint draws", g.CALLS.text > 3 and g.CALLS.filled > 1)
check("spectator found (list panel drawn)", g.CALLS.text >= 6)
lua.execute('EVENT("player_hurt", {attacker = 1, userid = 2, dmg_health = 87, hitgroup = 1})')
lua.execute('CBS.registered_shot({ victim = 2, hit = false, hurt = false, hitchance = 71.4, shot_info = { has_info = true, backtrack_ticks = 5, breaking_lc = false, delayed_shot = false } })')
lua.execute('CBS.registered_shot({ victim = 2, hit = true, hurt = true, hit_damage = 80, hitchance = 90 })')
before = g.CALLS.text
lua.execute('CBS.paint()')
check("hit log + stats draw", g.CALLS.text - before >= 5)
lua.execute('EVENT("player_hurt", {attacker = 99, userid = 98, dmg_health = 1, hitgroup = 1})')
lua.execute('CBS.paint()')
check("unknown players do not error", True)
check("AA off: nothing written", g.REFS_SEEN["rage>anti-aim>angles>Jitter range"] is None or g.REFS_SEEN["rage>anti-aim>angles>Jitter range"].v == 0)
lua.execute('CFG["Specter AA states"].v = 1; CBS.paint()')
check("AA on, moving: jitter 20 written, missing control skipped", g.REFS_SEEN["rage>anti-aim>angles>Jitter range"].v == 20 and g.REFS_SEEN["rage>anti-aim>angles>jitter"].v == 1)
lua.execute('CFG["Specter Move yaw add"].v = -12; CBS.paint()')
check("slider change is written", g.REFS_SEEN["rage>anti-aim>angles>add"].v == -12 and g.REFS_SEEN["rage>anti-aim>angles>yaw add"].v == 1)
sys.exit(0 if ok else 1)
