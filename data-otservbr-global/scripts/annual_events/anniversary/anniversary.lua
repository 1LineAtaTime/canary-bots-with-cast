-- Tibia Anniversary (Jan 7 -> Jan 10): party time in Thais and Kendra's ferry to Vigintia and
-- Nostalgia. Partial: the Vigintia mini-games (Can Knockdown, Treasure Hunting) and the
-- Nostalgia arena are not in Canary and are left out.
--
-- Official behaviour (Tibia Anniversary, the official Tibia Anniversary quest details, "Old Rag",
-- "Sewing Table", "Piñata Dragon", "Kendra"; official loot statistics (Cyclops) for the rag rate):
--   * During the event Cyclopes, Wolves, Trolls and Bears drop Old Rags (24415).
--   * Using 30 Old Rags on the Sewing Table near Muriel in Thais (32300,32261,7) triggers party
--     time: Piñata Dragons spawn at their spots around Thais for one hour (and respawn while it
--     lasts), with a world-wide 15 % experience bonus. Party time can be repeated every hour.
--     Messages: 1-29 "You are stuffing the empty cuddly dragons with cloth. They are still
--     looking a bit floppy."; 30th "... But suddenly they come to live, spring off the table und
--     prowl around!" (sic); during party time "Currently it makes no sense to stuff further
--     dragons. There are already many of them prowling around."; broadcast "Strange cuddly
--     dragons are seen all around Thais. Partytime!".
--   * Kendra, south-west of Thais, ferries players to Vigintia (and Nostalgia, east of it) only
--     during the event.
--
-- Canary before this: the Piñata Dragon monster (no loot, no spawn), the items, and both
-- Kendras spawned ALL YEAR from data-otservbr-global/world/otservbr-npc.xml. Those two spawns were removed
-- (same names, same tiles) and are placed here only inside the window. The sewing table is not
-- on Canary's map, so it is created at its official tile during the window.
--
-- Deviations (the official data gives no number):
--   * Rag drop chance 0.55 % per kill: official loot statistics (Cyclops), version 11.02, counted 22 rags in
--     13536 kills over the whole version, of which the anniversary was roughly the first third.
--   * A killed piñata respawns after 60 s while party time lasts.
--   * Players still on Vigintia/Nostalgia when the ferry is gone are put on Kendra's Thais pier
--     at login (the islands have no other way out).
--
-- State: KV `anniversary` (world): occ (the occurrence the rag count belongs to), rags,
-- partyUntil (unix s), parties. Party time survives a restart (the piñatas come back at boot
-- for the time left).
-- GM: /event info|start|stop anniversary; test actions `/event <action> anniversary`: rags <n> | party [minutes] | partystop
local function eventLog(fmt, ...)
	logger.info("[Annual Events] {}", string.format(fmt, ...))
end

local function eventWarn(fmt, ...)
	logger.warn("[Annual Events] {}", string.format(fmt, ...))
end

local ID = "anniversary"

local OLD_RAG = 24415
local SEWING_TABLE = 24414
local TABLE_POS = { x = 32300, y = 32261, z = 7 }
local RAGS_NEEDED = 30
local PARTY_SECONDS = 3600
local EXP_BONUS_PCT = 15
local RAG_CHANCE = 550 -- of 100000
local RAG_DROPPERS = { ["cyclops"] = true, ["wolf"] = true, ["troll"] = true, ["bear"] = true }
local PINATA = "Pinata Dragon"
local PINATA_RESPAWN = 60
local RESPAWN_CHECK_MS = 10000
local THAIS_PIER = { x = 32259, y = 32262, z = 7 } -- Kendra's "thais" destination
-- Vigintia + Nostalgia (one land mass on Canary's map)
local ISLANDS = { fromX = 33436, toX = 33692, fromY = 30948, toY = 31096, fromZ = 5, toZ = 8 }

-- Piñata Dragon location map: the 73 piñata marks (the 74th mark is a mountain
-- marker on the same tile as the z6 spot).
local SPOTS = {
	{ 32276, 32280, 7 },
	{ 32240, 32277, 7 },
	{ 32264, 32306, 7 },
	{ 32263, 32325, 7 },
	{ 32238, 32332, 7 },
	{ 32236, 32345, 7 },
	{ 32267, 32353, 7 },
	{ 32248, 32366, 7 },
	{ 32271, 32377, 7 },
	{ 32286, 32411, 7 },
	{ 32319, 32402, 7 },
	{ 32333, 32383, 7 },
	{ 32361, 32385, 7 },
	{ 32321, 32411, 7 },
	{ 32349, 32411, 7 },
	{ 32373, 32422, 7 },
	{ 32386, 32406, 7 },
	{ 32393, 32391, 7 },
	{ 32383, 32373, 7 },
	{ 32417, 32371, 7 },
	{ 32429, 32394, 7 },
	{ 32302, 32378, 7 },
	{ 32292, 32358, 7 },
	{ 32328, 32353, 7 },
	{ 32368, 32346, 7 },
	{ 32393, 32344, 7 },
	{ 32445, 32334, 7 },
	{ 32417, 32336, 7 },
	{ 32390, 32324, 7 },
	{ 32360, 32316, 7 },
	{ 32353, 32332, 7 },
	{ 32328, 32341, 7 },
	{ 32333, 32315, 7 },
	{ 32300, 32326, 7 },
	{ 32445, 32290, 7 },
	{ 32468, 32272, 7 },
	{ 32487, 32251, 7 },
	{ 32505, 32237, 7 },
	{ 32479, 32217, 7 },
	{ 32465, 32200, 7 },
	{ 32454, 32188, 7 },
	{ 32453, 32158, 7 },
	{ 32481, 32174, 7 },
	{ 32503, 32194, 7 },
	{ 32515, 32181, 7 },
	{ 32498, 32142, 7 },
	{ 32517, 32141, 7 },
	{ 32518, 32106, 7 },
	{ 32529, 32088, 6 },
	{ 32481, 32110, 7 },
	{ 32467, 32107, 7 },
	{ 32430, 32136, 7 },
	{ 32439, 32114, 7 },
	{ 32424, 32100, 7 },
	{ 32400, 32106, 7 },
	{ 32373, 32107, 7 },
	{ 32384, 32119, 7 },
	{ 32340, 32117, 7 },
	{ 32293, 32115, 7 },
	{ 32261, 32117, 7 },
	{ 32243, 32113, 7 },
	{ 32232, 32124, 7 },
	{ 32224, 32114, 7 },
	{ 32277, 32139, 7 },
	{ 32269, 32156, 7 },
	{ 32296, 32170, 7 },
	{ 32313, 32133, 7 },
	{ 32322, 32157, 7 },
	{ 32345, 32154, 7 },
	{ 32418, 32355, 7 },
	{ 32292, 32277, 7 },
	{ 32389, 32302, 7 },
	{ 32413, 32272, 7 },
}

ANNIVERSARY_STATE = ANNIVERSARY_STATE or { token = nil, pinatas = {}, tableUid = nil, stats = { rags = 0, kills = 0 } }
local A = ANNIVERSARY_STATE

local function log(fmt, ...)
	eventLog("anniversary: " .. fmt, ...)
end

local function worldKv()
	return kv:scoped("anniversary")
end

local function P(p)
	return Position(p.x or p[1], p.y or p[2], p.z or p[3])
end

local function currentOcc()
	local w = AnnualEvents.window(ID)
	return w and w.occ or 0
end

-- the world record of the running occurrence (a new occurrence starts at 0 rags)
local function state()
	local w = worldKv():get("world")
	local occ = currentOcc()
	if type(w) ~= "table" or w.occ ~= occ then
		w = { occ = occ, rags = 0, partyUntil = 0, parties = 0 }
	end
	return w
end

local function saveState(w)
	worldKv():set("world", w)
	A.partyUntil = tonumber(w.partyUntil) or 0 -- cached: read on every experience gain
end

local function partyActive(now)
	return (A.partyUntil or 0) > (now or os.time()) and EventsScheduler.isActive(ID)
end

function ANNIVERSARY_PARTY_ACTIVE()
	return partyActive()
end

-- -----------------------------------------------------------------------------------------
-- Sewing table
-- -----------------------------------------------------------------------------------------
local function findTable()
	local tile = Tile(P(TABLE_POS))
	return tile and tile:getItemById(SEWING_TABLE)
end

local function placeTable()
	if findTable() then
		return true
	end
	local item = Game.createItem(SEWING_TABLE, 1, P(TABLE_POS))
	if not item then
		eventWarn("anniversary: could not place the sewing table at %d,%d,%d", TABLE_POS.x, TABLE_POS.y, TABLE_POS.z)
		return false
	end
	log("sewing table placed at %d,%d,%d", TABLE_POS.x, TABLE_POS.y, TABLE_POS.z)
	return true
end

local function removeTable()
	local item = findTable()
	if item then
		item:remove()
		log("sewing table removed")
	end
end

-- -----------------------------------------------------------------------------------------
-- Party time: piñatas at the spots, respawned while it lasts
-- -----------------------------------------------------------------------------------------
local function removePinatas()
	for _, p in ipairs(A.pinatas) do
		local m = p.cid and Creature(p.cid)
		if m then
			m:getPosition():sendMagicEffect(CONST_ME_POFF)
			m:remove()
		end
	end
	A.pinatas = {}
end

local function partyLoop(token, first)
	if A.token ~= token then
		return
	end
	local now = os.time()
	if not partyActive(now) then
		local alive = 0
		for _, p in ipairs(A.pinatas) do
			if p.cid and Creature(p.cid) then
				alive = alive + 1
			end
		end
		removePinatas()
		A.token = nil
		log("party time over: %d piñata(s) removed, %d killed this party", alive, A.stats.kills)
		return
	end
	local up, refused = 0, 0
	for _, p in ipairs(A.pinatas) do
		local alive = p.cid and Creature(p.cid)
		if not alive then
			if p.cid then
				p.cid, p.diedAt = nil, now
				A.stats.kills = A.stats.kills + 1
			end
			if not p.diedAt or now - p.diedAt >= PINATA_RESPAWN then
				local m = Game.createMonster(PINATA, P(p.pos), false, false)
				if m then
					p.cid, p.diedAt = m:getId(), nil
					m:getPosition():sendMagicEffect(CONST_ME_GIFT_WRAPS)
				else
					refused = refused + 1
				end
			end
		end
		if p.cid then
			up = up + 1
		end
	end
	if first then
		log("party time: %d/%d piñatas up (%d tile(s) refused), until %s", up, #A.pinatas, refused, AnnualEvents.formatTime(tonumber(state().partyUntil) or 0))
	end
	addEvent(partyLoop, RESPAWN_CHECK_MS, token, false)
end

local function startPartyLoop()
	removePinatas()
	A.stats.kills = 0
	for _, s in ipairs(SPOTS) do
		A.pinatas[#A.pinatas + 1] = { pos = { x = s[1], y = s[2], z = s[3] } }
	end
	local token = os.time() .. ":" .. math.random(1, 1e6)
	A.token = token
	partyLoop(token, true)
end

local function startParty(seconds, why)
	local w = state()
	w.rags = 0
	w.partyUntil = os.time() + (seconds or PARTY_SECONDS)
	w.parties = (tonumber(w.parties) or 0) + 1
	saveState(w)
	Game.broadcastMessage("Strange cuddly dragons are seen all around Thais. Partytime!", MESSAGE_EVENT_ADVANCE)
	log("party time #%d started (%s), +%d%% experience until %s", w.parties, why, EXP_BONUS_PCT, AnnualEvents.formatTime(w.partyUntil))
	startPartyLoop()
end

local function stopParty()
	local w = state()
	w.partyUntil = 0
	saveState(w)
	A.token = nil
	removePinatas()
	log("party time stopped")
end

-- -----------------------------------------------------------------------------------------
-- Old rag on the sewing table
-- -----------------------------------------------------------------------------------------
Anniversary = Anniversary or {}

-- the world record (rags, parties, partyUntil)
function Anniversary.world()
	return state()
end

-- up to n rags into the dragons, the last one needed starts party time (none are taken while it lasts): returns how
-- many were taken
function Anniversary.addRags(n, why)
	if partyActive() then
		return 0
	end
	local w = state()
	local rags = tonumber(w.rags) or 0
	n = math.min(n, math.max(1, RAGS_NEEDED - rags))
	w.rags = rags + n
	A.stats.rags = A.stats.rags + n
	saveState(w)
	if w.rags >= RAGS_NEEDED then
		startParty(PARTY_SECONDS, why)
	end
	return n
end

local rag = Action()

function rag.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or not target.isItem or not target:isItem() or target:getId() ~= SEWING_TABLE then
		return false
	end
	if not EventsScheduler.isActive(ID) then
		return false
	end
	if partyActive() then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "Currently it makes no sense to stuff further dragons. There are already many of them prowling around.")
		return true
	end
	if not item:remove(1) then
		return false
	end
	local rags = (tonumber(state().rags) or 0) + 1
	toPosition:sendMagicEffect(CONST_ME_GIFT_WRAPS)
	if rags >= RAGS_NEEDED then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You are stuffing the empty cuddly dragons with cloth. But suddenly they come to live, spring off the table und prowl around!")
		log("rag %d/%d by %s: party time", rags, RAGS_NEEDED, player:getName())
	else
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You are stuffing the empty cuddly dragons with cloth. They are still looking a bit floppy.")
		log("rag %d/%d by %s", rags, RAGS_NEEDED, player:getName())
	end
	Anniversary.addRags(1, "rags by " .. player:getName())
	return true
end

rag:id(OLD_RAG)
rag:register()

-- -----------------------------------------------------------------------------------------
-- Rag drops and the experience bonus
-- -----------------------------------------------------------------------------------------
local drop = EventCallback("AnnualAnniversaryRagDrop")

function drop.monsterOnDropLoot(monster, corpse)
	if not monster or not corpse or not RAG_DROPPERS[monster:getName():lower()] then
		return
	end
	if not EventsScheduler.isActive(ID) then
		return
	end
	local player = Player(corpse:getCorpseOwner())
	if not player or not player:canReceiveLoot() then
		return
	end
	-- a full corpse takes no event drop (Container:addItem raises a Lua error on a full corpse; arm)
	if corpse:getEmptySlots() == 0 then
		return
	end
	if math.random(1, 100000) <= RAG_CHANCE then
		corpse:addItem(OLD_RAG, 1)
	end
end

drop:register()

local exp = EventCallback("AnnualAnniversaryPartyExp")

function exp.playerOnGainExperience(player, target, gained, rawExp)
	if target and not target:isPlayer() and partyActive() then
		return math.floor(gained * (100 + EXP_BONUS_PCT) / 100)
	end
	return gained
end

exp:register()

-- -----------------------------------------------------------------------------------------
-- Players left on the islands after the ferry is gone
-- -----------------------------------------------------------------------------------------
local function onIslands(pos)
	return pos.x >= ISLANDS.fromX and pos.x <= ISLANDS.toX and pos.y >= ISLANDS.fromY and pos.y <= ISLANDS.toY and pos.z >= ISLANDS.fromZ and pos.z <= ISLANDS.toZ
end

local strand = CreatureEvent("AnnualAnniversaryIslands")

function strand.onLogin(player)
	if not EventsScheduler.isActive(ID) and onIslands(player:getPosition()) then
		local from = player:getPosition()
		player:teleportTo(P(THAIS_PIER))
		P(THAIS_PIER):sendMagicEffect(CONST_ME_TELEPORT)
		log("%s logged in on the islands (%d,%d,%d) outside the event: moved to Kendra's Thais pier", player:getName(), from.x, from.y, from.z)
	end
	return true
end

strand:register()

-- -----------------------------------------------------------------------------------------
-- Calendar hooks
-- -----------------------------------------------------------------------------------------
AnnualEvents.register(ID, {
	npcs = {
		{ name = "Kendra (Thais)", pos = { x = 32261, y = 32262, z = 7 } },
		{ name = "Kendra", pos = { x = 33494, y = 31057, z = 7 } },
	},
	onStart = function(ctx)
		Game.broadcastMessage("Happy birthday, Tibia! Cyclopes, wolves, trolls and bears carry old rags: stuff the cuddly dragons on the sewing table in Thais. Kendra ferries you to Vigintia.", MESSAGE_EVENT_ADVANCE)
		log("started occurrence %s, ends %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs))
	end,
	onActive = function(ctx)
		placeTable()
		local w = state()
		saveState(w)
		if partyActive() then
			log("party time still on after %s: piñatas back until %s", ctx.boot and "boot" or "live start", AnnualEvents.formatTime(w.partyUntil))
			startPartyLoop()
		end
		log("active (%s): rags %d/%d, parties %d", ctx.boot and "boot" or tostring(ctx.reason), tonumber(w.rags) or 0, RAGS_NEEDED, tonumber(w.parties) or 0)
	end,
	onInactive = function()
		A.token = nil
		A.partyUntil = 0
		removePinatas()
		removeTable()
	end,
	onEnd = function()
		log("ended")
	end,
})

-- -----------------------------------------------------------------------------------------
-- /event (lib/command.lua): info, areas, test actions
-- -----------------------------------------------------------------------------------------
local function infoLine()
	local w = state()
	local up = 0
	for _, p in ipairs(A.pinatas) do
		if p.cid and Creature(p.cid) then
			up = up + 1
		end
	end
	return string.format(
		"active=%s occ=%s rags=%d/%d party=%s until=%s parties=%d pinatasUp=%d/%d killsThisParty=%d table=%s",
		tostring(EventsScheduler.isActive(ID)),
		AnnualEvents.formatTime(tonumber(w.occ) or 0),
		tonumber(w.rags) or 0,
		RAGS_NEEDED,
		tostring(partyActive()),
		AnnualEvents.formatTime(tonumber(w.partyUntil) or 0),
		tonumber(w.parties) or 0,
		up,
		#A.pinatas,
		A.stats.kills,
		tostring(findTable() ~= nil)
	)
end

-- read by the GM test actions
AnnualEvents.internals.anniversary = {
	state = state,
	saveState = saveState,
	startParty = startParty,
	stopParty = stopParty,
	infoLine = infoLine,
	ID = ID,
	TABLE_POS = TABLE_POS,
	RAGS_NEEDED = RAGS_NEEDED,
	THAIS_PIER = THAIS_PIER,
	ISLANDS = ISLANDS,
	SPOTS = SPOTS,
}
