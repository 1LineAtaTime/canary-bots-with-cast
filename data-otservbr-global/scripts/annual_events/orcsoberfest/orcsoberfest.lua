-- Orcsoberfest (2nd Friday -> 3rd Friday of March and October): Orcsoberfest Island.
--
-- The island, the way there and back, Xaver, the island's creatures, the window, the world reward and
-- what happens outside the window. The mini-games, festive-point prizes, King Chuck's feast, the
-- Feeding Grounds and the Schnitzel hunt are the other orcsoberfest_*.lua files of this folder.
--
-- Official behaviour:
--   * From the server save of the second Friday of March and October to the one of the third Friday, a
--     tent south of Thais holds a teleport open to every premium player; it leads to Orcsoberfest
--     Island. The island has the same coordinates as Percht Island; which one is there depends on the
--     running event.
--   * Xaver, the friendly orger, sells worms for gold and trades prizes for festive points.
--   * Island creatures: cows, roast porks, celebrating orgers, sheep, bears, bandits, smugglers.
--   * World reward: the weekend after the event (Friday to Monday server save), +50 % experience from
--     creatures of the Demon bestiary class, on every world (the orcsoberfest_bonus entry of
--     data/json/eventscheduler/events.json).
--
-- This server:
--   * The island is ✶ LuN's map, a boot-only overlay on Percht Island
--     (data-otservbr-global/world/annual_events/orcsoberfest/, README there). The overlay shares the area tag
--     "percht_island" with Winterlight, so the two can never be loaded together.
--   * The base map keeps Percht Island all year. The Percht tiles the overlay does not cover (mountain
--     tops on z5/z6, the caves on z8/z9) are cleared at boot inside the window (percht_clear.lua), so
--     only one island is there. The next restart brings the base map back.
--   * Teleports: the tent teleport south of Thais (32360,32296,7) is placed only inside the window; it
--     lands players next to the island's entrance (33805,31084,7, south of the Feeding Grounds
--     teleport). The teleport on the island's west pier (33794,31088,7) takes them back to the tent.
--     Both are position step-ins on inert teleports (the map's teleports have no destination), so the
--     premium check can refuse. A game teleport stays closed unless its stage file handles it
--     (O.attractionStep).
--   * Outside the window: a player who logs in on the island area while the Orcsoberfest island is not
--     loaded, and who came over the tent (KV flag) or stands on a place only Orcsoberfest has (z1-z4,
--     the game rooms on z10, the Feeding Grounds on z11/z12), is moved to the tent in Thais.
--
-- Own defaults (not published): the creature spawn spots and counts (island-monster.xml), the refusal
-- and broadcast wording, the arrival tile.
local ID = "orcsoberfest"
local BONUS_ID = "orcsoberfest_bonus"
local DIR = DATA_DIRECTORY .. "/world/annual_events/orcsoberfest/"

Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local POS = {
	tentTeleport = Position(32360, 32296, 7),
	thaisLanding = Position(32361, 32297, 7),
	arrival = Position(33805, 31084, 7),
	pierTeleport = Position(33794, 31088, 7),
	xaver = Position(33830, 31082, 7),
}
O.POS = POS

local TELEPORT_ITEM = 1949 -- magic forcefield
-- the island and everything under it (Percht Island's box plus the z10 game rooms; the Feeding Grounds on
-- z11/z12 are O.isFeedingTile, orcsoberfest_feeding.lua)
local BOX = { fromX = 33740, toX = 33920, fromY = 30980, toY = 31145, fromZ = 1, toZ = 10 }
local DEMON_EXP_PCT = 50

-- the island's game teleports (LuN's map, Canary coordinates); closed until their stage is built
-- (Whack the Orc: orcsoberfest_whack.lua; the Sausage contest: _sausage.lua; the Food Race: _race.lua)
local ATTRACTIONS = {
	{ pos = Position(33805, 31081, 7), name = "The Feeding Grounds" },
	{ pos = Position(33858, 31084, 7), name = "The Great Food Race" },
	{ pos = Position(33858, 31117, 7), name = "Whack the Orc" },
	{ pos = Position(33861, 31115, 7), name = "Whack the Orc" },
	{ pos = Position(33876, 31076, 7), name = "The Sausage Eating Contest" },
}

ORCSOBERFEST_STATE = ORCSOBERFEST_STATE or { cleared = 0, clearedRuns = 0 }
local ST = ORCSOBERFEST_STATE

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local function inBox(pos)
	return pos.x >= BOX.fromX and pos.x <= BOX.toX and pos.y >= BOX.fromY and pos.y <= BOX.toY and pos.z >= BOX.fromZ and pos.z <= BOX.toZ
end
O.inBox = inBox

-- the overlay is in this process (boot inside the window); it stays until the restart, also after a
-- live end
function O.mapLoaded()
	return AnnualEvents.overlayLoaded(ID)
end

-- the island can be visited: the event runs and the overlay is in
function O.open()
	return EventsScheduler.isActive(ID) and O.mapLoaded()
end

-- -----------------------------------------------------------------------------------------
-- Festive points (player KV `orcsoberfest`/`points`; kept from one occurrence to the next)
-- -----------------------------------------------------------------------------------------
function O.points(player)
	return tonumber(player:kv():scoped(ID):get("points")) or 0
end

function O.addPoints(player, n, why)
	local total = math.max(0, O.points(player) + n)
	player:kv():scoped(ID):set("points", total)
	if n > 0 then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You earned %d festive point%s. You have %d now.", n, n == 1 and "" or "s", total))
	end
	log("%s %+d festive points (%s), now %d", player:getName(), n, why or "?", total)
	return total
end

-- Xaver's lines go through here so the server log shows them
function O.npcSay(npc, player, text, npcHandler)
	npcHandler:say(text, npc, player)
	-- the logger reads {} as format placeholders: the keyword braces are dropped from the log line
	log("xaver to %s: %s", player:getName(), (text:gsub("[{}]", "")))
end

-- the stage-1 answer; orcsoberfest_prizes.lua replaces it with the full trade (whichever file loads first)
if not O.npcTalk then
	function O.npcTalk(npc, player, message, npcHandler)
		local msg = message:lower()
		if msg:find("festive", 1, true) or msg:find("point", 1, true) then
			O.npcSay(npc, player, string.format("You have %d festive points. Win the games of the Orcsoberfest to earn more!", O.points(player)), npcHandler)
			return true
		end
		return true
	end
end

-- -----------------------------------------------------------------------------------------
-- Percht Island leftovers
-- -----------------------------------------------------------------------------------------
local function clearPercht()
	local ok, runs = pcall(dofile, DIR .. "percht_clear.lua")
	if not ok or type(runs) ~= "table" then
		logger.warn("[Annual Events] {}", string.format("orcsoberfest: cannot read percht_clear.lua: %s", tostring(runs)))
		return
	end
	local tiles, items = 0, 0
	for _, r in ipairs(runs) do
		local z, y = r[1], r[2]
		for x = r[3], r[4] do
			local tile = Tile(Position(x, y, z))
			if tile then
				for _, item in ipairs(tile:getItems() or {}) do
					item:remove()
					items = items + 1
				end
				local ground = tile:getGround()
				if ground then
					ground:remove()
				end
				tiles = tiles + 1
			end
		end
	end
	ST.cleared, ST.clearedRuns = tiles, #runs
	log("Percht Island leftovers cleared: %d tiles (%d items) in %d runs", tiles, items, #runs)
end

-- -----------------------------------------------------------------------------------------
-- The tent teleport (placed only inside the window, with the island loaded)
-- -----------------------------------------------------------------------------------------
local function findTentTeleport()
	local tile = Tile(POS.tentTeleport)
	return tile and tile:getItemById(TELEPORT_ITEM)
end

local function placeTentTeleport()
	if findTentTeleport() then
		return true
	end
	if not Game.createItem(TELEPORT_ITEM, 1, POS.tentTeleport) then
		logger.warn("[Annual Events] {}", string.format("orcsoberfest: could not place the tent teleport at %d,%d,%d", POS.tentTeleport.x, POS.tentTeleport.y, POS.tentTeleport.z))
		return false
	end
	log("tent teleport placed at %d,%d,%d", POS.tentTeleport.x, POS.tentTeleport.y, POS.tentTeleport.z)
	return true
end

local function removeTentTeleport()
	local item = findTentTeleport()
	if item then
		item:remove()
		log("tent teleport removed")
	end
end

local function setOnIsland(player, on)
	if on then
		player:kv():scoped(ID):set("onIsland", true)
	else
		player:kv():scoped(ID):remove("onIsland")
	end
end

local function pushBack(player, fromPosition, text)
	player:teleportTo(fromPosition, true)
	if text then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, text)
	end
end

local tentStep = MoveEvent()

function tentStep.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not findTentTeleport() then
		return true
	end
	if not O.open() then
		pushBack(player, fromPosition, "The way to the Orcsoberfest Island is closed.")
		return true
	end
	if not player:isPremium() then
		pushBack(player, fromPosition, "Only premium players can travel to the Orcsoberfest Island.")
		log("%s refused at the tent: not premium", player:getName())
		return true
	end
	position:sendMagicEffect(CONST_ME_TELEPORT)
	player:teleportTo(POS.arrival)
	POS.arrival:sendMagicEffect(CONST_ME_TELEPORT)
	setOnIsland(player, true)
	log("%s travelled to the island", player:getName())
	return true
end

tentStep:type("stepin")
tentStep:position(POS.tentTeleport)
tentStep:register()

local pierStep = MoveEvent()

function pierStep.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not O.mapLoaded() then
		return true -- Percht Island's tile at these coordinates outside the Orcsoberfest
	end
	position:sendMagicEffect(CONST_ME_TELEPORT)
	player:teleportTo(POS.thaisLanding)
	POS.thaisLanding:sendMagicEffect(CONST_ME_TELEPORT)
	setOnIsland(player, false)
	log("%s returned to Thais", player:getName())
	return true
end

pierStep:type("stepin")
pierStep:position(POS.pierTeleport)
pierStep:register()

-- the game teleports: closed until their stage replaces this
local attractionStep = MoveEvent()
local attractionAt = {}

function attractionStep.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not O.mapLoaded() then
		return true
	end
	local a = attractionAt[string.format("%d,%d,%d", position.x, position.y, position.z)]
	if O.attractionStep and a and O.attractionStep(player, a, position, fromPosition) then
		return true
	end
	pushBack(player, fromPosition, string.format("%s is closed for now.", a and a.name or "This attraction"))
	log("%s pushed back from the closed %s", player:getName(), a and a.name or "attraction")
	return true
end

attractionStep:type("stepin")
for _, a in ipairs(ATTRACTIONS) do
	attractionAt[string.format("%d,%d,%d", a.pos.x, a.pos.y, a.pos.z)] = a
	attractionStep:position(a.pos)
end
attractionStep:register()

-- -----------------------------------------------------------------------------------------
-- Login: nobody stays on an island that is not there
-- -----------------------------------------------------------------------------------------
local login = CreatureEvent("OrcsoberfestLogin")

function login.onLogin(player)
	local pos = player:getPosition()
	local flagged = player:kv():scoped(ID):get("onIsland") == true
	local cave = O.isFeedingTile ~= nil and O.isFeedingTile(pos)
	if not inBox(pos) and not cave then
		if flagged then
			setOnIsland(player, false)
		end
		return true
	end
	if O.mapLoaded() then
		local tile = Tile(pos)
		if not tile or not tile:getGround() then
			player:teleportTo(POS.arrival)
			POS.arrival:sendMagicEffect(CONST_ME_TELEPORT)
			log("%s logged in on a cleared Percht tile (%d,%d,%d): moved to the island's entrance", player:getName(), pos.x, pos.y, pos.z)
		end
		return true
	end
	if flagged or pos.z <= 4 or pos.z == 10 or cave then
		player:teleportTo(POS.thaisLanding)
		POS.thaisLanding:sendMagicEffect(CONST_ME_TELEPORT)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The Orcsoberfest is over and its island is gone. You find yourself back at the tent south of Thais.")
		setOnIsland(player, false)
		log("%s logged in on the island area (%d,%d,%d) without the Orcsoberfest island: moved to the Thais tent", player:getName(), pos.x, pos.y, pos.z)
	end
	return true
end

login:register()

-- -----------------------------------------------------------------------------------------
-- World reward: +50 % experience from Demon-class creatures for the weekend after the event
-- -----------------------------------------------------------------------------------------
local demonExp = EventCallback("OrcsoberfestDemonExp")

function demonExp.playerOnGainExperience(player, target, gained, rawExp)
	if not target or not EventsScheduler.isActive(BONUS_ID) then
		return gained
	end
	local monster = target:getMonster()
	local mType = monster and monster:getType()
	if mType and mType:Bestiaryrace() == BESTY_RACE_DEMON then
		return math.floor(gained * (100 + DEMON_EXP_PCT) / 100)
	end
	return gained
end

demonExp:register()

function O.demonExpFor(name, gained)
	local mType = MonsterType(name)
	if mType and EventsScheduler.isActive(BONUS_ID) and mType:Bestiaryrace() == BESTY_RACE_DEMON then
		return math.floor(gained * (100 + DEMON_EXP_PCT) / 100)
	end
	return gained
end

-- -----------------------------------------------------------------------------------------
-- Calendar hooks
-- -----------------------------------------------------------------------------------------
local function afterOverlay()
	if not EventsScheduler.isActive(ID) then
		return
	end
	if not O.mapLoaded() then
		log("island overlay not loaded in this process: the tent teleport stays away until a boot inside the window")
		return
	end
	clearPercht()
	placeTentTeleport()
	if O.onIslandLoaded then
		O.onIslandLoaded()
	end
end

AnnualEvents.register(ID, {
	overlay = {
		area = "percht_island",
		-- the island (LuN's map), the Feeding Grounds cave under it (orcsoberfest_feeding.lua) and the Great
		-- Schnitzel's lair (orcsoberfest_schnitzel.lua)
		maps = { DIR .. "island.otbm", DIR .. "feeding_grounds.otbm", DIR .. "schnitzel_lair.otbm" },
		monsters = DIR .. "island-monster.xml",
		npcs = DIR .. "island-npc.xml",
	},
	onStart = function(ctx)
		Game.broadcastMessage("The Orcsoberfest has begun! A tent south of Thais leads to the orgers' island: food, beer and games for everyone.", MESSAGE_EVENT_ADVANCE)
		log("started occurrence %s, ends %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs))
	end,
	onActive = function(ctx)
		-- Game.loadMap (overlay helper) runs on the dispatcher: clear and open once it is in
		addEvent(afterOverlay, 3000)
		log("active (%s)", ctx.boot and "boot" or tostring(ctx.reason))
	end,
	onInactive = function()
		removeTentTeleport()
		if O.onIslandClosed then
			O.onIslandClosed()
		end
	end,
	onEnd = function()
		removeTentTeleport()
		Game.broadcastMessage("The Orcsoberfest is over. The teleport on the island's pier still takes you back to Thais until the island vanishes at the next server save.", MESSAGE_EVENT_ADVANCE)
		log("ended")
	end,
})

AnnualEvents.register(BONUS_ID, {
	onStart = function()
		Game.broadcastMessage("Thanks to the Orcsoberfest, creatures of the demon class give 50% more experience this weekend!", MESSAGE_EVENT_ADVANCE)
	end,
	onActive = function(ctx)
		log("demon experience bonus active (%s)", ctx.boot and "boot" or tostring(ctx.reason))
	end,
})

local bonusLogin = CreatureEvent("OrcsoberfestBonusLogin")
function bonusLogin.onLogin(player)
	if EventsScheduler.isActive(BONUS_ID) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "Orcsoberfest world reward: creatures of the demon class give 50% more experience this weekend.")
	end
	return true
end
bonusLogin:register()

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.orcsoberfest = AnnualEvents.internals.orcsoberfest or {}
AnnualEvents.internals.orcsoberfest.main = {
	POS = POS,
	BOX = BOX,
	ATTRACTIONS = ATTRACTIONS,
	ST = ST,
	findTentTeleport = findTentTeleport,
}
