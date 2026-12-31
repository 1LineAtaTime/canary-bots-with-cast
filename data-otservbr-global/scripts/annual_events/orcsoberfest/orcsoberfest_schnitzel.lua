-- Orcsoberfest: The Great Schnitzel Hunt.
-- Uses the Orcsoberfest table of orcsoberfest.lua at run time; the creatures are
-- data-otservbr-global/monster/event_creatures/the_great_schnitzel.lua and spawn_of_the_schnitzel.lua.
--
-- Official behaviour:
--   * The gate (an Omnious Cauldron) can be near any of 17 towns; its location changes every 2 hours. All
--     Knowing Sausages (100 Festive Points at Xaver, not consumed, so they can be used as often as needed)
--     reveal it. Step on the cauldron to enter the lair; the creatures there do not deal any damage. Kill
--     the Spawns of the Schnitzel, pick up the Schnitzel Meat Grinders they drop and use them on The Great
--     Schnitzel: each Meat Grinder used grants 1 Schnitzel Point, up to 50 points at any time. The Meat
--     Grinders disappear 10 minutes after their Spawns appear, and the first few Spawns killed may be
--     empty. 10 Schnitzel Points open the Feeding Grounds for 2 hours (spent at the Feeding Grounds
--     teleport: O.schnitzelSpend, orcsoberfest_feeding.lua).
--   * The 17 cauldron spots below.
--   * The Great Schnitzel stands still in the middle of the room; the grinder can be used from a distance;
--     each grinder takes 250 hp until its life is very low, then only 1 hp; after a certain amount of
--     damage the Schnitzel is defeated, all participants are thrown out of the room and the boss is
--     relocated to another town, every 2 h from the moment its appearance was announced. The Welcome
--     achievement counts defeating The Great Schnitzel.
--   * The Great Schnitzel: 110000 hp; attacking him directly causes Drunkenness (Lemon Juice of Doom); 250
--     hp per grinder, 1 hp once in the black health bar.
--   * Omnious Cauldron 32042 ("Get tasty! Jump in!"), Schnitzel Meat Grinder 32093, All Knowing Sausages
--     32064.
--
-- Own defaults (not published): the lair (a 13x11 room on the empty z10 at 33830-33842 x 31090-31100, the
-- event map schnitzel_lair.otbm), the arrival and the exit teleport; the next town is drawn at random (never
-- the same twice in a row); the round's defeat = the 2-hour end, and everyone who used at least one grinder
-- in that round gets the Welcome mark `schnitzel`; the black bar below 4 % hp; the boss never dies (it stays
-- at 1 hp at least); 8 spawns at a time, a new one 10 s after one dies; the grinder is dropped on the spawn's
-- tile with the rest of its 10 minutes; drunk for 10 s per direct hit; the sausages name the town; the
-- 50-point refusal keeps the grinder; the lines.
local ID = "orcsoberfest"
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local CAULDRON, GRINDER, SAUSAGES, EXIT_TP = 32042, 32093, 32064, 1949

local SZ = {
	round = 2 * 60 * 60,
	maxPoints = 50,
	grinderDamage = 250,
	blackPct = 4,
	spawns = 8,
	respawnSeconds = 10,
	grinderSeconds = 10 * 60,
	drunkSeconds = 10,
}
O.SCHNITZEL = SZ

local TOWNS = {
	{ "Ab'Dendriel", Position(32605, 31721, 7) },
	{ "Ankrahmun", Position(33220, 32753, 7) },
	{ "Carlin", Position(32269, 31659, 7) },
	{ "Cormaya", Position(33331, 32034, 7) },
	{ "Darashia", Position(33246, 32345, 7) },
	{ "Edron", Position(33275, 31711, 7) },
	{ "Farmine", Position(33098, 31501, 7) },
	{ "Fibula", Position(32197, 32376, 7) },
	{ "Issavi", Position(33901, 31592, 7) },
	{ "Kazordoon", Position(32683, 31907, 7) },
	{ "Liberty Bay", Position(32255, 32725, 7) },
	{ "Port Hope", Position(32593, 32830, 7) },
	{ "Rathleton", Position(33567, 31951, 7) },
	{ "Svargrond", Position(32090, 31247, 7) },
	{ "Thais", Position(32241, 32292, 7) },
	{ "Venore", Position(32745, 32182, 7) },
	{ "Yalahar", Position(32833, 31164, 7) },
}

local LAIR = { x1 = 33830, x2 = 33842, y1 = 31090, y2 = 31100, z = 10 }
local P = {
	boss = Position(33836, 31095, 10),
	arrive = Position(33836, 31099, 10),
	exit = Position(33830, 31100, 10),
}

-- { town, cauldronPos, bossId, endsAt, endEvent, round, used = { [guid] = n }, names = { [guid] = name },
--   spawns = { [cid] = bornTs }, built }
ORCSOBERFEST_SCHNITZEL = ORCSOBERFEST_SCHNITZEL or { round = 0, used = {}, names = {}, spawns = {} }
local S = ORCSOBERFEST_SCHNITZEL

local function kv(player)
	return player:kv():scoped(ID):scoped("schnitzel")
end

function O.schnitzelPoints(player)
	return tonumber(kv(player):get("points")) or 0
end

local function setPoints(player, n)
	kv(player):set("points", math.max(0, math.min(SZ.maxPoints, n)))
end

-- spend n Schnitzel Points (the Feeding Grounds teleport, orcsoberfest_feeding.lua): true when the player had them
function O.schnitzelSpend(player, n)
	local have = O.schnitzelPoints(player)
	if have < n then
		return false
	end
	setPoints(player, have - n)
	log("schnitzel: %s spent %d schnitzel points (%d left)", player:getName(), n, have - n)
	return true
end

local function inLair(pos)
	return pos.z == LAIR.z and pos.x >= LAIR.x1 and pos.x <= LAIR.x2 and pos.y >= LAIR.y1 and pos.y <= LAIR.y2
end
O.inSchnitzelLair = inLair

-- the room is map content (schnitzel_lair.otbm, loaded with the island at a server start on an event day)
local function buildLair()
	if not S.built and Tile(P.exit) and Tile(P.exit):getItemById(EXIT_TP) then
		S.built = true
		log("schnitzel: lair on the map (exit teleport at %d,%d,%d)", P.exit.x, P.exit.y, P.exit.z)
	end
	return S.built == true
end

local function cauldronItem()
	local pos = S.cauldronPos
	local tile = pos and Tile(pos)
	return tile and tile:getItemById(CAULDRON)
end

local function outsidePos()
	if S.cauldronPos then
		local p = Position(S.cauldronPos.x, S.cauldronPos.y + 1, S.cauldronPos.z)
		local tile = Tile(p)
		if tile and tile:getGround() and not tile:hasProperty(CONST_PROP_BLOCKSOLID) then
			return p
		end
		return S.cauldronPos
	end
	return nil
end

local function lairPlayers()
	local out = {}
	for _, spec in ipairs(Game.getSpectators(P.boss, false, true, 8, 8, 7, 7)) do
		if inLair(spec:getPosition()) then
			out[#out + 1] = spec
		end
	end
	return out
end

local function randomLairPos()
	for _ = 1, 20 do
		local pos = Position(math.random(LAIR.x1, LAIR.x2), math.random(LAIR.y1, LAIR.y2), LAIR.z)
		if pos:getDistance(P.boss) > 1 and pos ~= P.exit and pos ~= P.arrive then
			local tile = Tile(pos)
			if tile and not tile:getTopCreature() then
				return pos
			end
		end
	end
	return nil
end

local function spawnOne(round)
	if round and round ~= S.round then
		return
	end
	if not S.town then
		return
	end
	local n = 0
	for _ in pairs(S.spawns) do
		n = n + 1
	end
	if n >= SZ.spawns then
		return
	end
	local pos = randomLairPos()
	local m = pos and Game.createMonster("Spawn of the Schnitzel", pos, false, true)
	if m then
		S.spawns[m:getId()] = os.time()
	end
end

local function clearLair()
	for cid in pairs(S.spawns) do
		local m = Creature(cid)
		if m then
			m:remove()
		end
	end
	S.spawns = {}
	for x = LAIR.x1, LAIR.x2 do
		for y = LAIR.y1, LAIR.y2 do
			local tile = Tile(Position(x, y, LAIR.z))
			local it = tile and tile:getItemById(GRINDER)
			while it do
				it:remove()
				it = tile:getItemById(GRINDER)
			end
		end
	end
end

local function bossCreature()
	return S.bossId and Creature(S.bossId)
end

local function placeBoss()
	local boss = bossCreature()
	if boss then
		boss:addHealth(boss:getMaxHealth())
		return boss
	end
	boss = Game.createMonster("The Great Schnitzel", P.boss, false, true)
	S.bossId = boss and boss:getId() or nil
	return boss
end

-- the published spot, else the nearest free tile (this map is not today's Tibia map everywhere)
local function free(pos)
	local tile = Tile(pos)
	if not tile or not tile:getGround() or tile:getTopCreature() then
		return false
	end
	if tile:hasProperty(CONST_PROP_BLOCKSOLID) or tile:hasProperty(CONST_PROP_IMMOVABLEBLOCKSOLID) or tile:hasFlag(TILESTATE_FLOORCHANGE) then
		return false
	end
	return not tile:hasFlag(TILESTATE_PROTECTIONZONE) and not tile:getHouse() and not tile:hasFlag(TILESTATE_TELEPORT)
end

local function freeSpot(pos)
	for r = 0, 4 do
		for dx = -r, r do
			for dy = -r, r do
				if math.max(math.abs(dx), math.abs(dy)) == r then
					local p = Position(pos.x + dx, pos.y + dy, pos.z)
					if free(p) then
						-- room for the player to stand south of it (the way out)
						local s = Position(p.x, p.y + 1, p.z)
						if free(s) then
							return p
						end
					end
				end
			end
		end
	end
	return nil
end

local startRound

-- the 2-hour end: the Great Schnitzel is defeated, everyone in the lair is thrown out, it moves on
local function endRound(why, restart)
	if S.endEvent then
		stopEvent(S.endEvent)
		S.endEvent = nil
	end
	if not S.town then
		return
	end
	local winners = {}
	for guid, n in pairs(S.used) do
		local p = Player(S.names[guid] or "")
		if p and n > 0 then
			if O.welcomeMark then
				O.welcomeMark(p, "schnitzel")
			end
			p:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The Great Schnitzel is defeated! It will rise again somewhere else.")
		end
		winners[#winners + 1] = string.format("%s=%d", S.names[guid] or tostring(guid), n)
	end
	local out = outsidePos()
	local kicked = 0
	for _, p in ipairs(lairPlayers()) do
		local to = out or p:getTown():getTemplePosition()
		p:teleportTo(to)
		to:sendMagicEffect(CONST_ME_TELEPORT)
		kicked = kicked + 1
	end
	local boss = bossCreature()
	local hp = boss and boss:getHealth() or 0
	clearLair()
	local it = cauldronItem()
	if it then
		it:remove()
	end
	log("schnitzel: round %d at %s over (%s): hp=%d grinders by %s, %d thrown out", S.round, S.town, why or "?", hp, #winners > 0 and table.concat(winners, ",") or "nobody", kicked)
	S.town, S.cauldronPos, S.endsAt = nil, nil, nil
	S.used, S.names = {}, {}
	if restart and O.open() then
		startRound(nil, "next")
	end
end
O.schnitzelEnd = endRound

startRound = function(townIdx, why)
	if not O.open() then
		return false
	end
	buildLair()
	if not townIdx then
		repeat
			townIdx = math.random(#TOWNS)
		until #TOWNS < 2 or TOWNS[townIdx][1] ~= S.lastTown
	end
	local t = TOWNS[townIdx]
	local spot = freeSpot(t[2])
	if not spot then
		log("schnitzel: no free tile near the %s spot %d,%d,%d", t[1], t[2].x, t[2].y, t[2].z)
		return false
	end
	if not Tile(spot):getItemById(CAULDRON) then
		Game.createItem(CAULDRON, 1, spot)
	end
	S.round = S.round + 1
	S.town, S.lastTown, S.cauldronPos = t[1], t[1], spot
	S.used, S.names = {}, {}
	S.endsAt = os.time() + SZ.round
	S.endEvent = addEvent(endRound, SZ.round * 1000, "relocation", true)
	placeBoss()
	for _ = 1, SZ.spawns do
		spawnOne(S.round)
	end
	Game.broadcastMessage("The hunt for the Great Schnitzel is on! An omnious cauldron has appeared somewhere in Tibia.", MESSAGE_EVENT_ADVANCE)
	log("schnitzel: round %d: the cauldron is near %s at %d,%d,%d (%s; the listed spot %d,%d)", S.round, t[1], spot.x, spot.y, spot.z, why or "?", t[2].x, t[2].y)
	return true
end

-- -----------------------------------------------------------------------------------------
-- The cauldron and the exit
-- -----------------------------------------------------------------------------------------
local cauldronStep = MoveEvent()

function cauldronStep.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end
	if not O.open() or not S.town or position ~= S.cauldronPos then
		return true
	end
	player:teleportTo(P.arrive)
	P.arrive:sendMagicEffect(CONST_ME_TELEPORT)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You jump into the cauldron. Grind the Great Schnitzel with the meat grinders of its spawn!")
	log("schnitzel: %s entered the lair from %s", player:getName(), S.town)
	return true
end

cauldronStep:type("stepin")
cauldronStep:id(CAULDRON)
cauldronStep:register()

local exitStep = MoveEvent()

function exitStep.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end
	local to = outsidePos() or player:getTown():getTemplePosition()
	player:teleportTo(to)
	to:sendMagicEffect(CONST_ME_TELEPORT)
	log("schnitzel: %s left the lair", player:getName())
	return true
end

exitStep:type("stepin")
exitStep:position(P.exit)
exitStep:register()

-- -----------------------------------------------------------------------------------------
-- The grinder: used on the Great Schnitzel (from a distance too)
-- -----------------------------------------------------------------------------------------
local function grind(player, item)
	local boss = bossCreature()
	if not boss then
		return false
	end
	local have = O.schnitzelPoints(player)
	if have >= SZ.maxPoints then
		player:sendTextMessage(MESSAGE_FAILURE, string.format("You already have earned %d points, let others have their chance.", SZ.maxPoints))
		log("schnitzel: %s refused: %d points", player:getName(), have)
		return true
	end
	local hp, maxHp = boss:getHealth(), boss:getMaxHealth()
	local dmg = hp * 100 > maxHp * SZ.blackPct and SZ.grinderDamage or 1
	dmg = math.min(dmg, hp - 1)
	if dmg > 0 then
		boss:addHealth(-dmg)
	end
	if item then
		item:remove(1)
	end
	setPoints(player, have + 1)
	local guid = player:getGuid()
	S.used[guid] = (S.used[guid] or 0) + 1
	S.names[guid] = player:getName()
	boss:getPosition():sendMagicEffect(CONST_ME_DRAWBLOOD)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You grind the Great Schnitzel. You have %d Schnitzel Point%s.", have + 1, have + 1 == 1 and "" or "s"))
	log("schnitzel: %s ground it -%d (hp %d/%d), points %d", player:getName(), dmg, boss:getHealth(), maxHp, have + 1)
	return true
end
O.schnitzelGrind = grind

local grinder = Action()

function grinder.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.isCreature or not target:isCreature() then
		return false
	end
	if not S.bossId or target:getId() ~= S.bossId then
		return false
	end
	return grind(player, item)
end

grinder:id(GRINDER)
grinder:allowFarUse(true)
grinder:register()

-- -----------------------------------------------------------------------------------------
-- The All Knowing Sausages: where is the cauldron?
-- -----------------------------------------------------------------------------------------
local sausages = Action()

function sausages.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not O.open() or not S.town then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The all knowing sausages are silent. There is no schnitzel to be found now.")
		return true
	end
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("The all knowing sausages whisper: the omnious cauldron is near %s!", S.town))
	log("schnitzel: %s asked the sausages: %s", player:getName(), S.town)
	return true
end

sausages:id(SAUSAGES)
sausages:register()

-- -----------------------------------------------------------------------------------------
-- The creatures: direct hits make drunk and do nothing; a dead spawn leaves its grinder (if still young)
-- -----------------------------------------------------------------------------------------
local function lemon(boss, p)
	local c = Condition(CONDITION_DRUNK)
	c:setParameter(CONDITION_PARAM_TICKS, SZ.drunkSeconds * 1000)
	p:addCondition(c)
	boss:say("Lemon Juice of Doom!", TALKTYPE_MONSTER_SAY)
	log("schnitzel: %s attacked the Great Schnitzel: drunk", p:getName())
end

local hit = CreatureEvent("OrcsoberfestSchnitzelHit")

function hit.onHealthChange(creature, attacker, primaryDamage, primaryType, secondaryDamage, secondaryType, origin)
	if not attacker then
		return primaryDamage, primaryType, secondaryDamage, secondaryType -- the grinder (addHealth) and the reset
	end
	local p = attacker:getPlayer()
	if p then
		lemon(creature, p)
	end
	return 0, primaryType, 0, secondaryType
end

hit:register()

-- targeting it is attacking it (a hit that misses or is blocked never reaches healthchange)
local LEMON = {}
local think = CreatureEvent("OrcsoberfestSchnitzelThink")

function think.onThink(creature, interval)
	local now = os.time()
	for _, spec in ipairs(Game.getSpectators(creature:getPosition(), false, true, 8, 8, 7, 7)) do
		local t = spec:getTarget()
		if t and t:getId() == creature:getId() and (LEMON[spec:getId()] or 0) <= now then
			LEMON[spec:getId()] = now + SZ.drunkSeconds
			lemon(creature, spec)
		end
	end
	return true
end

think:register()

local spawnDeath = CreatureEvent("OrcsoberfestSpawnDeath")

function spawnDeath.onDeath(creature)
	local cid = creature:getId()
	local born = S.spawns[cid]
	S.spawns[cid] = nil
	if not born then
		return true
	end
	local pos = creature:getPosition()
	local left = SZ.grinderSeconds - (os.time() - born)
	if left > 0 then
		local it = Game.createItem(GRINDER, 1, pos)
		if it then
			it:setDuration(left, left)
			it:decay()
		end
		log("schnitzel: a spawn died at %d,%d,%d: grinder (%d s left)", pos.x, pos.y, pos.z, left)
	else
		log("schnitzel: a spawn died at %d,%d,%d: empty", pos.x, pos.y, pos.z)
	end
	addEvent(spawnOne, SZ.respawnSeconds * 1000, S.round)
	return true
end

spawnDeath:register()

-- -----------------------------------------------------------------------------------------
-- Island lifecycle
-- -----------------------------------------------------------------------------------------
local prevLoaded = O.onIslandLoaded
function O.onIslandLoaded()
	if prevLoaded then
		prevLoaded()
	end
	if not S.town then
		startRound(nil, "island loaded")
	end
end

local prevClosed = O.onIslandClosed
function O.onIslandClosed()
	if prevClosed then
		prevClosed()
	end
	endRound("island closed", false)
	local boss = bossCreature()
	if boss then
		boss:remove()
	end
	S.bossId = nil
end

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.orcsoberfest = AnnualEvents.internals.orcsoberfest or {}
AnnualEvents.internals.orcsoberfest.schnitzel = {
	GRINDER = GRINDER,
	SZ = SZ,
	TOWNS = TOWNS,
	S = S,
	setPoints = setPoints,
	bossCreature = bossCreature,
	startRound = startRound,
	endRound = endRound,
}
