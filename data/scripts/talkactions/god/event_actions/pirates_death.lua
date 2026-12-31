-- Fork only: the GM test actions of A Pirate's Death to Me (data-otservbr-global/scripts/annual_events/pirates_death/pirates_death.lua) for
-- /event (data/scripts/lib/event_actions.lua).
PiratesDeath = PiratesDeath or {}
local PD = PiratesDeath
local ID = "pirates_death"

-- the event's locals (AnnualEvents.internals.pirates_death), read when an action runs: the event's file loads after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.pirates_death[key]
	end,
})

-- "... @Name" acts on another online player (the harness drives a crew of four)
local function target(gmPlayer, rest)
	local who = (rest or ""):match("@%s*(.-)%s*$")
	local main = (rest or ""):gsub("%s*@.*$", "")
	local args = {}
	for a in main:gmatch("%S+") do
		args[#args + 1] = a
	end
	if who and who ~= "" then
		local p = Player(who)
		if not p then
			return nil, args, "no player " .. who
		end
		return p, args
	end
	if not gmPlayer then
		return nil, args, "needs a player"
	end
	return gmPlayer, args
end

-- run(player, args, j, w) with the target player; nil player -> the error text
local function act(usage, needJourney, fn)
	return {
		usage = usage,
		run = function(gmPlayer, _, rest)
			local player, args, err = target(gmPlayer, rest)
			if not player then
				return err
			end
			local j = E.LIVE.journey
			if needJourney and not j then
				return "no journey"
			end
			return fn(player, args, j, E.runningWorld())
		end,
	}
end

local function infoLine(player)
	local w = E.runningWorld()
	local j = E.LIVE.journey
	local core = j and j.core and Monster(j.core)
	local bats = 0
	for _ in pairs(j and j.bats or {}) do
		bats = bats + 1
	end
	local holes = 0
	for _ in pairs(j and j.holes or {}) do
		holes = holes + 1
	end
	local mine = "-"
	if player then
		mine = string.format("charge=%s mark=%s myscum=%d joined=%s myjourneys=%d pos=%s", j and j.charges[player:getId()] and j.charges[player:getId()].elem or "-", tostring(E.getMark(player)), E.getScum(player), tostring(E.joined(player)), E.lifetimeJourneys(player), E.fmtPos(player:getPosition()))
	end
	return string.format(
		"active=%s occ=%s journeys=%d/%d blessed=%s bonus=%s raidK=%d scum=%d smaralda=%s captain=%s built=%s map=%s crew=%d journey=%s phase=%s hp=%s core=%s spark=%s flame=%s bats=%d holes=%d rats=%d wraiths=%d %s",
		tostring(EventsScheduler.isActive(ID)),
		AnnualEvents.formatTime(w.occ),
		w.journeys,
		E.JOURNEYS_TO_BLESS,
		tostring(w.blessed),
		tostring(PD.bonusActive()),
		w.raidK,
		E.scumAlive(),
		tostring(E.npcUp("smaralda")),
		tostring(E.npcUp("captain")),
		tostring(E.LIVE.built),
		tostring(AnnualEvents.overlayLoaded(ID)),
		E.LIVE.crew or E.CREW_OFFICIAL,
		j and tostring(j.n) or "-",
		j and j.phase or "-",
		j and tostring(j.hp) or "-",
		core and string.format("%d/%d", core:getHealth(), core:getMaxHealth()) or "-",
		tostring(j and j.spark and Monster(j.spark) ~= nil or false),
		j and (j.flameOutUntil and "out" or (j.phase == "run" and "lit" or "-")) or "-",
		bats,
		holes,
		j and #E.aliveList(j.rats) or 0,
		j and #E.aliveList(j.wraiths) or 0,
		mine
	)
end

local function shrineSpot(elem)
	for _, s in ipairs(E.SHRINES) do
		if s.elem == elem then
			return E.P(s.pos.x, s.pos.y - 1, s.pos.z)
		end
	end
end

EventActions.register(ID, {
	aliases = { "pirates" },
	info = function(player)
		return infoLine(player)
	end,
	areas = function()
		local list = {
			{ name = "Smaralda's tent (crystal ball)", box = { from = Position(E.TENT.x1, E.TENT.y1, E.TENT.z), to = Position(E.TENT.x2, E.TENT.y2, E.TENT.z) } },
			{ name = "cave arrival (Ghost Captain's cave)", pos = E.POS.caveArrive },
			{ name = "Ghost Captain (cave)", pos = E.POS.captain },
			{ name = "cabin (Ghost Captain on board)", pos = E.POS.cabin },
			{ name = "upper deck (core, telescopes)", pos = E.POS.upper },
			{ name = "middle deck (flame, shrines)", pos = E.POS.middle },
			{ name = "lowest deck (cracks, rats)", pos = E.POS.lower },
			{ name = "fire shrine (stand)", pos = shrineSpot("fire") },
		}
		local map = E.scanned()
		if map.CAVE_SWITCHES[1] then
			list[#list + 1] = { name = "cave switches", positions = map.CAVE_SWITCHES }
		end
		if map.EXIT_POS then
			list[#list + 1] = { name = "cave exit teleport", pos = map.EXIT_POS }
		end
		if map.VORTICES[1] then
			list[#list + 1] = { name = "ship vortices", positions = map.VORTICES }
		end
		if map.GRATES[1] then
			list[#list + 1] = { name = "ship grates", positions = map.GRATES }
		end
		for z = 11, 14 do
			if map.DECK_TILES[z] and #map.DECK_TILES[z] > 0 then
				list[#list + 1] = { name = "ship deck tiles z" .. z, positions = map.DECK_TILES[z] }
			end
		end
		return list
	end,
	actions = {
		raid = {
			run = function()
				if not EventsScheduler.isActive(ID) then
					return "the event is not running"
				end
				E.raid("gm")
				return string.format("raid: %d scum", E.scumAlive())
			end,
		},
		scumhere = act("[@Name]", false, function(player)
			local p = player:getPosition()
			local m = Game.createMonster("Spectral Scum", E.P(p.x + 1, p.y, p.z), false, true)
			if m then
				E.LIVE.scums[#E.LIVE.scums + 1] = m:getId()
			end
			return m and ("scum at " .. E.fmtPos(m:getPosition())) or "no scum"
		end),
		mark = act("<arrow|rock|rope|rune|torch> [@Name]", false, function(player, args)
			local m = args[1] and args[1]:lower()
			if not (m and E.MARK_TEXT[m]) then
				return "usage: mark <arrow|rock|rope|rune|torch>"
			end
			E.setMark(player, m)
			return "mark " .. m
		end),
		prep = act("<mark> [@Name]", false, function(player, args)
			local m = args[1] and args[1]:lower()
			if not (m and E.MARK_TEXT[m]) then
				return "usage: prep <arrow|rock|rope|rune|torch>"
			end
			E.setMark(player, m)
			E.setScum(player, E.SCUM_NEEDED)
			E.pkv(player):set("bag", E.currentOcc())
			E.pkv(player):set("joined", E.currentOcc())
			return string.format("%s prepared: mark %s, scum %d, joined", player:getName(), m, E.SCUM_NEEDED)
		end),
		crew = {
			usage = "<n>",
			run = function(_, args)
				local n = tonumber(args[1])
				if not n then
					return "usage: crew <n>"
				end
				E.LIVE.crew = math.max(1, math.min(#E.scanned().CAVE_SWITCHES, n))
				return "crew " .. E.LIVE.crew
			end,
		},
		run = {
			run = function()
				local j = E.LIVE.journey
				if j and j.phase == "prep" then
					j.deadline = 0
					return "the ship sails"
				end
				return "no journey in prep"
			end,
		},
		hp = act("<n>", true, function(_, args, j)
			if not tonumber(args[1]) then
				return "usage: hp <n>"
			end
			j.hp = tonumber(args[1])
			return "ship health " .. j.hp
		end),
		win = act("", true, function(_, _, j)
			j.deadline = 0
			if j.phase == "prep" then
				E.startRun(j)
				j.deadline = 0
			end
			return "the journey ends now"
		end),
		fail = act("", true, function(_, _, j)
			j.hp = 0
			if j.phase == "prep" then
				E.startRun(j)
			end
			return "the ship sinks"
		end),
		journeys = act("<n>", false, function(_, args, _, w)
			if not tonumber(args[1]) then
				return "usage: journeys <n>"
			end
			w.journeys = tonumber(args[1])
			E.setWorld(w)
			if w.journeys >= E.JOURNEYS_TO_BLESS then
				E.bless(w, "GM")
			end
			return string.format("journeys %d/%d blessed=%s", w.journeys, E.JOURNEYS_TO_BLESS, tostring(w.blessed))
		end),
		bat = act("[lane]", true, function(_, args, j)
			local lane = tonumber(args[1]) or math.random(#E.LANES)
			j.bats[lane] = { y = E.SKY.y1, at = E.nowMs() }
			E.placeItem(E.P(E.LANES[lane], E.SKY.y1, E.SKY.z), E.BAT)
			return "bat in lane " .. lane
		end),
		charge = act("<fire|energy|earth> [@Name]", true, function(player, args)
			local e = args[1] and args[1]:lower()
			if not (e and E.ELEM[e]) then
				return "usage: charge <fire|energy|earth>"
			end
			E.setCharge(player, e)
			return "charged " .. e
		end),
		rat = act("[@Name]", true, function(player, _, j)
			local p = player:getPosition()
			local m = Game.createMonster("Ghost Rat", E.P(p.x + 1, p.y, p.z), false, true)
			if m then
				j.rats[#j.rats + 1] = m:getId()
			end
			return m and "rat" or "no rat"
		end),
		hole = act("[@Name]", true, function(player, _, j)
			local p = player:getPosition()
			local tp = E.P(p.x + 1, p.y, p.z)
			local tile = Tile(tp)
			if tile and not tile:getItemById(E.CRACK1) and not tile:getItemById(E.CRACK2) then
				Game.createItem(E.CRACK1, 1, tp)
				j.holes[E.key(tp)] = 1
			end
			return "crack at " .. E.fmtPos(tp)
		end),
		reset = act("[@Name]", false, function(player)
			if E.LIVE.journey then
				E.endJourney("failure", "reset")
			end
			E.setWorld(E.freshWorld(E.currentOcc()))
			local k = E.pkv(player)
			for _, name in ipairs({ "pd-mark", "pd-scum", "bag", "joined", "pd-journeys" }) do
				k:remove(name)
			end
			for _, a in ipairs({ "Ghost Sailor", "Spectral Traveller", "Nether Pirate", "Scourge of Death" }) do
				player:removeAchievement(a)
			end
			-- the event's items from earlier test runs (a full backpack hides new ones from the harness)
			local gone = 0
			for _, id in ipairs({ E.SCUM_BAG, E.DUSTER, E.KIT, E.PIRATE_BAG, E.SURPRISE }) do
				local c = player:getItemCount(id)
				if c > 0 and player:removeItem(id, c) then
					gone = gone + c
				end
			end
			E.LIVE.crew = E.CREW_OFFICIAL
			return string.format("reset (world, your own pd keys, the four achievements and %d event items)", gone)
		end),
		tile = {
			usage = "<x,y,z>",
			run = function(_, args)
				local spec = args[1] or ""
				local x, y, z = spec:match("(%d+),(%d+),(%d+)")
				local tile = x and Tile(E.P(tonumber(x), tonumber(y), tonumber(z)))
				local ids = {}
				for _, it in ipairs(tile and tile:getItems() or {}) do
					ids[#ids + 1] = tostring(it:getId()) .. (it:getActionId() > 0 and ("/aid" .. it:getActionId()) or "")
				end
				local ground = tile and tile:getGround()
				return string.format("tile %s: %s items %s", spec, ground and ("ground " .. ground:getId() .. (ground:getActionId() > 0 and ("/aid" .. ground:getActionId()) or "")) or "no ground", #ids > 0 and table.concat(ids, ",") or "-")
			end,
		},
	},
})
