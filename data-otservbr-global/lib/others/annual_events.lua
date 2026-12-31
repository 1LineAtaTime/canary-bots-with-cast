--[[
	Helpers for event content that comes and goes with data/json/eventscheduler/events.json.

	AnnualEvents.loadOverlay(id, overlay) loads an event's own map at startup and places the
	creatures of its spawn files: Game.loadMap reads no spawn files, so the monsters are spawned and
	respawned from here (every 10 s while the event is on) and the NPCs are placed once.

	overlay = {
		area = "percht_island",            -- two events on the same area are refused
		map = "<path>.otbm",               -- or maps = { "<a>.otbm", "<b>.otbm" } (in this order)
		monsters = "<path>-monster.xml",   -- optional
		npcs = "<path>-npc.xml",           -- optional
	}

	Call it from onStartup while the event is active. The maps stay until the next restart. The
	state lives in globals, so /reload scripts keeps it.

	AnnualEvents.register(id, content) wires an event's content to the schedule: at startup, and
	for a GM's /event start|stop (EventCommands), it places and removes NPCs, runs city waves,
	loads an overlay and calls the event's hooks.

	content = {
		npcs = { { name = "Ned Nobel", pos = Position(...) }, ... },  -- placed while the event is on
		waves = { monster = "...", size = 25, interval = 3600, firstDelay = 60,
		          cities = { { name = "Thais", from = Position(...), to = Position(...) }, ... },
		          messages = { { delay = 0, text = "... %s ..." }, ... } },  -- %s = the city
		overlay = { ... },                  -- AnnualEvents.loadOverlay, startup only
		onStart = function(ctx) end,        -- once per occurrence (kept in the event's KV)
		onEnd = function(ctx) end,          -- once per occurrence, at the first startup after it
		                                    -- (within a week of the end or the reward days)
		onActive = function(ctx) end,       -- every startup while on, and a GM start
		onInactive = function(ctx) end,     -- a GM stop
	}
	ctx = { id, occ, startTs, endTs, rewardUntil, reason = "boot" | "gm", boot = reason == "boot" }
	occ is the start of the occurrence: per-player claims store it, so they reset every year.

	AnnualEvents.onBeforeCount(id), optional: called right before what the world did for an event is
	counted because its time is up (the end of the event, or of one of its phases), so that
	contributions that are still due reach the tally.
]]

AnnualEvents = AnnualEvents or { loaded = {}, areas = {}, tokens = {} }
-- an event file's locals, for tools that inspect it (GM test commands)
AnnualEvents.internals = AnnualEvents.internals or {}

local RESPAWN_CHECK = 10 * 1000
local POPULATE_DELAY = 5 * 1000

local function readFile(path)
	local file = io.open(path, "rb")
	if not file then
		return nil
	end
	local text = file:read("*a")
	file:close()
	return text
end

local function attributes(tag)
	local result = {}
	for key, value in tag:gmatch('([%w_]+)%s*=%s*"([^"]*)"') do
		result[key] = value
	end
	return result
end

-- Reads a map editor spawn file (<monsters> or <npcs>): { { name, x, y, z, spawntime }, ... }
function AnnualEvents.parseSpawnFile(path, tagName)
	local xml = readFile(path)
	if not xml then
		return nil, "cannot read " .. tostring(path)
	end
	local points = {}
	for head, body in xml:gmatch("<" .. tagName .. "%s+(centerx[^>]-)>(.-)</" .. tagName .. ">") do
		local center = attributes(head)
		local cx, cy, cz = tonumber(center.centerx), tonumber(center.centery), tonumber(center.centerz)
		for child in body:gmatch("<" .. tagName .. "%s+([^>]-)/>") do
			local a = attributes(child)
			if a.name and cx then
				points[#points + 1] = {
					name = a.name,
					x = cx + (tonumber(a.x) or 0),
					y = cy + (tonumber(a.y) or 0),
					z = tonumber(a.z) or cz,
					spawntime = tonumber(a.spawntime) or 60,
				}
			end
		end
	end
	return points
end

local function respawn(id, token, points)
	if AnnualEvents.tokens[id] ~= token or not EventsScheduler.isActive(id) then
		return
	end
	local now = os.time()
	local rate = math.max((SCHEDULE_SPAWN_RATE or 100) / 100, 0.01)
	for _, point in ipairs(points) do
		if not (point.cid and Creature(point.cid)) then
			if point.cid then
				point.cid, point.diedAt = nil, now
			end
			if not point.diedAt or now - point.diedAt >= point.spawntime / rate then
				local monster = Game.createMonster(point.name, Position(point.x, point.y, point.z), false, true)
				if monster then
					point.cid, point.diedAt = monster:getId(), nil
				end
			end
		end
	end
	addEvent(respawn, RESPAWN_CHECK, id, token, points)
end

function AnnualEvents.overlayLoaded(id)
	return AnnualEvents.loaded[id] == true
end

function AnnualEvents.loadOverlay(id, overlay)
	if AnnualEvents.loaded[id] then
		return true
	end
	if overlay.area and AnnualEvents.areas[overlay.area] and AnnualEvents.areas[overlay.area] ~= id then
		logger.warn("[Annual Events] {}: the area '{}' is already used by '{}'", id, overlay.area, AnnualEvents.areas[overlay.area])
		return false
	end
	local maps = overlay.maps or { overlay.map }
	for _, map in ipairs(maps) do
		if not readFile(map) then
			logger.warn("[Annual Events] {}: map {} not found", id, map)
			return false
		end
	end
	if overlay.area then
		AnnualEvents.areas[overlay.area] = id
	end
	for _, map in ipairs(maps) do
		Game.loadMap(map)
	end
	AnnualEvents.loaded[id] = true

	local monsters = overlay.monsters and AnnualEvents.parseSpawnFile(overlay.monsters, "monster") or {}
	local npcs = overlay.npcs and AnnualEvents.parseSpawnFile(overlay.npcs, "npc") or {}
	local token = os.time() .. ":" .. math.random(1, 1000000)
	AnnualEvents.tokens[id] = token
	-- Game.loadMap runs on the dispatcher: place the creatures once the map is in
	addEvent(function()
		local placed = 0
		for _, n in ipairs(npcs) do
			local position = Position(n.x, n.y, n.z)
			local npc = Game.createNpc(n.name, position, false, true)
			if npc then
				npc:setMasterPos(position)
				placed = placed + 1
			end
		end
		respawn(id, token, monsters)
		logger.info("[Annual Events] {}: {} loaded ({}/{} NPCs, {} monster spawns)", id, table.concat(maps, ", "), placed, #npcs, #monsters)
	end, POPULATE_DELAY)
	return true
end

-- Stops the respawn of an event's monsters (a GM /event stop); the map stays until the restart.
function AnnualEvents.stopOverlay(id)
	AnnualEvents.tokens[id] = nil
end

-- -------------------------------------------------------------------------------------------
-- Occurrences and per-player claims
-- -------------------------------------------------------------------------------------------
-- The event's window: the running one, else the one whose reward days still run, else the next
-- one. occ (= its start) identifies the occurrence; nil when the event is not in the schedule.
function AnnualEvents.window(id)
	local event = EventsScheduler.getEvent(id)
	if not event or event.startTime <= 0 then
		return nil
	end
	return { occ = event.startTime, startTs = event.startTime, endTs = event.endTime, rewardUntil = event.rewardUntil, active = event.active }
end

-- Has the player claimed `what` in this occurrence? (player KV scoped by the event id,
-- key "claim-<what>" = the occurrence's start)
function AnnualEvents.hasClaimed(player, id, what)
	local window = AnnualEvents.window(id)
	return window ~= nil and player:kv():scoped(id):get("claim-" .. what) == window.occ
end

-- Claims `what` once per occurrence: true the first time.
function AnnualEvents.claim(player, id, what)
	local window = AnnualEvents.window(id)
	if not window then
		return false
	end
	local store = player:kv():scoped(id)
	if store:get("claim-" .. what) == window.occ then
		return false
	end
	store:set("claim-" .. what, window.occ)
	return true
end

function AnnualEvents.formatTime(timestamp)
	if not timestamp or timestamp <= 0 then
		return "-"
	end
	return os.date("%Y-%m-%d %H:%M", timestamp)
end

-- -------------------------------------------------------------------------------------------
-- NPCs and city waves
-- -------------------------------------------------------------------------------------------
AnnualEvents.npcIds = AnnualEvents.npcIds or {}
AnnualEvents.waveTokens = AnnualEvents.waveTokens or {}

function AnnualEvents.placeNpcs(id, list)
	AnnualEvents.removeNpcs(id)
	local ids = {}
	for _, n in ipairs(list) do
		local position = Position(n.pos.x, n.pos.y, n.pos.z)
		local npc = Game.createNpc(n.name, position, false, true)
		if npc then
			npc:setMasterPos(position)
			ids[#ids + 1] = npc:getId()
		else
			logger.warn("[Annual Events] {}: could not place NPC {} at {}", id, n.name, position:toString())
		end
	end
	AnnualEvents.npcIds[id] = ids
	return #ids
end

function AnnualEvents.removeNpcs(id)
	for _, cid in ipairs(AnnualEvents.npcIds[id] or {}) do
		local npc = Npc(cid)
		if npc then
			npc:getPosition():sendMagicEffect(CONST_ME_POFF)
			npc:remove()
		end
	end
	AnnualEvents.npcIds[id] = nil
end

local function spawnWave(wave, city)
	local zMin, zMax = math.min(city.from.z, city.to.z), math.max(city.from.z, city.to.z)
	local count = 0
	for _ = 1, wave.size or 10 do
		local position = Position(math.random(city.from.x, city.to.x), math.random(city.from.y, city.to.y), math.random(zMin, zMax))
		if Game.createMonster(wave.monster, position, false, false) then
			count = count + 1
		end
	end
	return count
end

function AnnualEvents.startWaves(id, wave)
	local token = os.time() .. ":" .. math.random(1, 1000000)
	AnnualEvents.waveTokens[id] = token
	local function tick()
		if AnnualEvents.waveTokens[id] ~= token or not EventsScheduler.isActive(id) then
			return
		end
		local city = wave.cities[math.random(#wave.cities)]
		for _, message in ipairs(wave.messages or {}) do
			addEvent(function()
				if AnnualEvents.waveTokens[id] == token then
					Game.broadcastMessage(string.format(message.text, city.name), MESSAGE_EVENT_ADVANCE)
				end
			end, (message.delay or 0) * 1000)
		end
		logger.info("[Annual Events] {}: wave of {} {} in {}", id, spawnWave(wave, city), wave.monster, city.name)
		addEvent(tick, (wave.interval or 3600) * 1000)
	end
	addEvent(tick, (wave.firstDelay or 60) * 1000)
end

function AnnualEvents.stopWaves(id)
	AnnualEvents.waveTokens[id] = nil
end

-- -------------------------------------------------------------------------------------------
-- Content wired to the schedule
-- -------------------------------------------------------------------------------------------
AnnualEvents.contents = AnnualEvents.contents or {}

local function callHook(id, content, name, ctx)
	local hook = content[name]
	if hook then
		local ok, err = pcall(hook, ctx)
		if not ok then
			logger.error("[Annual Events] {} {} failed: {}", id, name, tostring(err))
		end
	end
end

-- see AnnualEvents.onBeforeCount above
function AnnualEvents.beforeCount(id)
	if AnnualEvents.onBeforeCount then
		local ok, err = pcall(AnnualEvents.onBeforeCount, id)
		if not ok then
			logger.error("[Annual Events] {} onBeforeCount failed: {}", id, tostring(err))
		end
	end
end

local function contextOf(id, window, reason)
	return { id = id, occ = window.startTime, startTs = window.startTime, endTs = window.endTime, rewardUntil = window.rewardUntil, reason = reason, boot = reason == "boot" }
end

local function activate(id, content, event, reason)
	local ctx = contextOf(id, event.current or event, reason)
	local store = kv.scoped(id)
	if store:get("started") ~= ctx.occ then
		store:set("started", ctx.occ)
		callHook(id, content, "onStart", ctx)
	end
	-- the running window, for a GM stop (the scheduler forgets a stopped GM start)
	store:set("window", { startTs = ctx.startTs, endTs = ctx.endTs, rewardUntil = ctx.rewardUntil })
	if content.npcs then
		AnnualEvents.placeNpcs(id, content.npcs)
	end
	if content.waves then
		AnnualEvents.startWaves(id, content.waves)
	end
	if content.overlay and reason == "boot" then
		AnnualEvents.loadOverlay(id, content.overlay)
	end
	callHook(id, content, "onActive", ctx)
end

-- An occurrence that ended long ago (a server that was off for months, or the first start with
-- this script) is not finished again: onEnd runs only up to a week after the end or until the
-- end of the reward days, whichever is later.
local END_GRACE = 7 * 24 * 60 * 60

local function finishLast(id, content, event, reason)
	local last = event.last
	if not last or not content.onEnd or os.time() > math.max(last.rewardUntil, last.endTime + END_GRACE) then
		return
	end
	local store = kv.scoped(id)
	if store:get("ended") ~= last.startTime then
		store:set("ended", last.startTime)
		AnnualEvents.beforeCount(id)
		callHook(id, content, "onEnd", contextOf(id, last, reason))
	end
end

function AnnualEvents.register(id, content)
	AnnualEvents.contents[id] = content

	local startup = GlobalEvent("AnnualEventStartup_" .. id)
	function startup.onStartup()
		local event = EventsScheduler.getEvent(id)
		if not event then
			logger.warn("[Annual Events] {}: no entry in the schedule", id)
			return true
		end
		if not event.enabled then
			return true
		end
		finishLast(id, content, event, "boot")
		if event.active then
			activate(id, content, event, "boot")
			logger.info("[Annual Events] {}: {} is active until {}", id, event.name, os.date("%Y-%m-%d %H:%M", event.endTime))
		end
		return true
	end
	startup:register()

	local hooks = EventCommands[id] or {}
	hooks.start = function()
		local event = EventsScheduler.getEvent(id)
		if event and event.active then
			activate(id, content, event, "gm")
		end
	end
	hooks.stop = function()
		AnnualEvents.removeNpcs(id)
		AnnualEvents.stopWaves(id)
		AnnualEvents.stopOverlay(id)
		-- the occurrence that was running ends now; its reward days count from now
		local store = kv.scoped(id)
		local window = store:get("window")
		if type(window) ~= "table" or not window.startTs then
			return
		end
		local now = os.time()
		local rewardDays = math.max(0, (window.rewardUntil or 0) - (window.endTs or 0))
		local ctx = { id = id, occ = window.startTs, startTs = window.startTs, endTs = now, rewardUntil = now + rewardDays, reason = "gm", boot = false }
		callHook(id, content, "onInactive", ctx)
		if content.onEnd and store:get("ended") ~= ctx.occ then
			store:set("ended", ctx.occ)
			callHook(id, content, "onEnd", ctx)
		end
	end
	EventCommands[id] = hooks
end
