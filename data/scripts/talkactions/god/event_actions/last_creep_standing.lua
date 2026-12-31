-- Fork only: Last Creep Standing's GM test actions for /event (data/scripts/lib/event_actions.lua).
--   /event info last_creep_standing              the world/round line, map areas (median x,y,z for /pos), actions
--   /event round last_creep_standing [delayS]    a round from the carpet in delayS seconds (default 15)
--   /event form last_creep_standing <N|NE|E|SE|S|SW|W|NW>   force the GM's form in a running cycle
--   /event ring last_creep_standing              shift the GM like a worn Shapeshifter Ring
--   /event wins last_creep_standing <n>          the world's won rounds
--   /event reset last_creep_standing             the world, the GM's own keys and Master Shapeshifter
--   /event tile last_creep_standing <x,y,z>      the tile's ground and items (with action ids)
-- "lcs" works in place of "last_creep_standing". Bot players: data/scripts/bot_events/last_creep_standing.lua.

local ID = "last_creep_standing"

local function infoLine(player)
	local L = AnnualEvents.internals[ID]
	local fmtTs = AnnualEvents.formatTime
	local w = L.runningWorld()
	local LIVE = L.LIVE
	local r = LIVE.round
	local e = r and player and r.active[player:getId()]
	local win = L.currentWindow()
	local players = 0
	for _ in pairs(r and r.active or {}) do
		players = players + 1
	end
	local mine = "-"
	if player then
		mine = string.format("forms=%d boxes=%d puddles=%d pos=%s", tonumber(player:kv():scoped(ID):get("forms")) or 0, L.boxes(player).n, #LIVE.puddles, L.fmtPos(player:getPosition()))
	end
	return string.format(
		"active=%s occ=%s rounds=%d won=%d/%d need=%d result=%d bonus=%s casper=%s built=%s round=%s cycle=%d phase=%s players=%d form=%s safe=%s %s",
		tostring(EventsScheduler.isActive(ID)),
		fmtTs(w.occ),
		win and win.active and L.roundCount(win) or 0,
		w.wins,
		w.held,
		L.ROUNDS_TO_WIN,
		w.result,
		tostring(EventsScheduler.isActive(L.BONUS_ID)),
		tostring(L.casperUp()),
		tostring(LIVE.built),
		r and tostring(r.k) or "-",
		r and r.cycle or 0,
		r and r.phase or "-",
		players,
		e and tostring(e.form) or "-",
		e and tostring(e.safe) or "-",
		mine
	)
end

local function box(b)
	return { from = Position(b.x1, b.y1, b.z1), to = Position(b.x2, b.y2, b.z2) }
end

EventActions.register(ID, {
	aliases = { "lcs" },
	info = function(player)
		return infoLine(player)
	end,
	areas = function()
		local L = AnnualEvents.internals[ID]
		local list = {
			{ name = "Casper's room (carpet)", box = box(L.CARPET) },
			{ name = "reward room", box = box(L.REWARD_ROOM) },
			-- stage.otbm
			{ name = "Casper's room dummies", positions = { Position(33261, 32354, 9), Position(33268, 32354, 9), Position(33268, 32360, 9), Position(33268, 32366, 9), Position(33261, 32366, 9), Position(33254, 32366, 9), Position(33254, 32360, 9), Position(33254, 32354, 9) } },
			{ name = "stage centre", pos = L.CENTER },
		}
		local white = L.whiteFloor()
		if #white > 0 then
			list[#list + 1] = { name = "stage white floor", positions = white }
		end
		for _, d in ipairs({ "N", "NE", "E", "SE", "S", "SW", "W", "NW" }) do
			local g = L.GATES[d]
			if g then
				list[#list + 1] = { name = "teleporter " .. d, pos = g.tp }
				list[#list + 1] = { name = "side room " .. d, pos = g.room }
			end
		end
		return list
	end,
	actions = {
		round = {
			usage = "[delayS]",
			run = function(_, args)
				local L = AnnualEvents.internals[ID]
				if not EventsScheduler.isActive(ID) then
					return "the event is not running"
				end
				local delay = math.max(0, tonumber(args[1]) or 15)
				Game.broadcastMessage(L.MSG.announce, MESSAGE_EVENT_ADVANCE)
				-- the bot engine reads the start from the world KV (nextTs), as for a scheduled round
				L.LIVE.gmNextTs = os.time() + delay
				local w = L.runningWorld()
				w.nextTs = L.LIVE.gmNextTs
				L.setWorld(w)
				addEvent(function()
					local _, why = L.startRound("gm", true)
					L.LIVE.gmNextTs = nil
					logger.info("[Annual Events] {}", "last_creep_standing: GM round: " .. tostring(why))
				end, delay * 1000)
				return string.format("round in %d s", delay)
			end,
		},
		form = {
			usage = "<N|NE|E|SE|S|SW|W|NW>",
			run = function(player, args)
				local L = AnnualEvents.internals[ID]
				local d = (args[1] or ""):upper()
				if not L.FORM[d] then
					return "usage: form <N|NE|E|SE|S|SW|W|NW>"
				end
				local r = L.LIVE.round
				local e = r and player and r.active[player:getId()]
				if e and r.phase == "run" and not e.safe then
					e.form, e.wand = d, true
					L.setForm(player, d, (L.CYCLE_S[r.cycle] + L.WAIT_S + 5) * 1000)
					return "form " .. d .. " (" .. L.FORM[d].name .. ")"
				end
				return "not in a running cycle"
			end,
		},
		ring = {
			run = function(player)
				if not player then
					return "needs a player"
				end
				local d = AnnualEvents.internals[ID].ringShift(player, "gm")
				return d and ("ring form " .. AnnualEvents.internals[ID].FORM[d].name) or "ring dead"
			end,
		},
		wins = {
			usage = "<n>",
			run = function(_, args)
				local L = AnnualEvents.internals[ID]
				if not tonumber(args[1]) then
					return "usage: wins <n>"
				end
				local w = L.runningWorld()
				w.wins = tonumber(args[1])
				w.held = math.max(w.held, w.wins)
				L.setWorld(w)
				return string.format("wins %d/%d", w.wins, w.held)
			end,
		},
		reset = {
			run = function(player)
				local L = AnnualEvents.internals[ID]
				L.abortRound("reset")
				L.setWorld(L.freshWorld(L.currentOcc()))
				L.LIVE.announced = -1
				if player then
					local pkv = player:kv():scoped(ID)
					pkv:remove("wand")
					pkv:remove("forms")
					pkv:remove("boxes")
					pkv:remove("claim-ring")
					player:removeAchievement("Master Shapeshifter")
				end
				return "reset (world, your own lcs keys and Master Shapeshifter)"
			end,
		},
		tile = {
			usage = "<x,y,z>",
			run = function(_, args)
				local spec = args[1] or ""
				local x, y, z = spec:match("(%d+),(%d+),(%d+)")
				local tile = x and Tile(Position(tonumber(x), tonumber(y), tonumber(z)))
				local ids = {}
				for _, it in ipairs(tile and tile:getItems() or {}) do
					ids[#ids + 1] = tostring(it:getId()) .. (it:getActionId() > 0 and ("/aid" .. it:getActionId()) or "")
				end
				local ground = tile and tile:getGround()
				return string.format("tile %s: %s items %s", spec, ground and ("ground " .. ground:getId()) or "no ground", #ids > 0 and table.concat(ids, ",") or "-")
			end,
		},
	},
})
