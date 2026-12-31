-- Orcsoberfest: Do not Feed the Porker.
-- Uses the Orcsoberfest table of orcsoberfest.lua at run time; the Fat Porker is
-- data-otservbr-global/monster/event_creatures/fat_porker.lua.
--
-- Official behaviour:
--   * The small pigsty in the centre of the games area. Collect 300 items to feed the Meager Porker, make it
--     fat and then a killable creature (Fat Porker). The 300 are collective: everyone feeding counts.
--     Everyone who wants to win needs to feed the pig and attack the creature as well. The festive points
--     depend on how much food you fed it before attacking: between 2 and 25. The items (Addled Egg, Bread
--     Crust, Flaccid Salad, Old Meat, Potato Peelings, Rotten Tomatoes) are spawned by Orgers inside the
--     Feeding Grounds and vanish shortly after being picked up (you can carry about 5-10 before they start
--     disappearing).
--   * Repeatable every 30 minutes; three stages (the porker gets fatter at each); 300 feedings to become a
--     Fat Porker; only players who fed it enough get 25 points.
--   * Meager Porker (item 32023, not walkable): fed with 300 of the items above. Fat Porker: 20000 hp, does
--     not move nor attack. Orcsoberfest Welcome: help feeding before killing the Fat Porker (Welcome key
--     `porker`).
--
-- Map (✶ LuN's island): the sty 33871-33875 x 31101-31105 z7 (fence), the porker item 32023 at
-- 33873,31103; the sign "DO NOT FEED!" at 33874,31105.
--
-- Own defaults (not published): the stage items at 100 (32024) and 200 (32025) feedings; points = 2 + 23 *
-- (fed - 1) / 49, capped at 25 from 50 items fed by you; the 30-minute cooldown starts when the Fat Porker
-- dies; a Fat Porker not killed in 10 minutes shrinks back (count reset); an Orger drops one of the six
-- foods every 20-40 s while it lives on the island; a food item vanishes 180 s after it appeared (items.xml
-- duration); the food is used on the porker from outside the fence (the sty leaves no free tile next to
-- it); an Orger drops only while it is awake (a player near it); the lines.
local ID = "orcsoberfest"
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local FOODS = { 32026, 32027, 32028, 32029, 32030, 32031 }
local FOOD_SET = {}
for _, id in ipairs(FOODS) do
	FOOD_SET[id] = true
end
local MEAGER, STAGE2, STAGE3 = 32023, 32024, 32025
local STAGE_OF = { [MEAGER] = 1, [STAGE2] = 2, [STAGE3] = 3 }

local PK = {
	need = 300,
	stage2 = 100,
	stage3 = 200,
	cooldown = 30 * 60,
	fatSeconds = 10 * 60,
	fullPointsAt = 50,
	minPoints = 2,
	maxPoints = 25,
	dropMin = 20,
	dropMax = 40,
}
O.PORKER = PK

local P = {
	porker = Position(33873, 31103, 7),
}

-- { count, fed = { [guid] = n }, names = { [guid] = name }, fatId, fatUntil, fatEvent, round }
ORCSOBERFEST_PORKER = ORCSOBERFEST_PORKER or { count = 0, fed = {}, names = {}, round = 0 }
local S = ORCSOBERFEST_PORKER

local function kv(player)
	return player:kv():scoped(ID):scoped("porker")
end

local function pointsFor(fed)
	if fed <= 0 then
		return 0
	end
	local pts = PK.minPoints + math.floor((PK.maxPoints - PK.minPoints) * (fed - 1) / (PK.fullPointsAt - 1))
	return math.min(PK.maxPoints, pts)
end
O.porkerPointsFor = pointsFor

local function porkerItem()
	local tile = Tile(P.porker)
	if not tile then
		return nil
	end
	for _, id in ipairs({ MEAGER, STAGE2, STAGE3 }) do
		local it = tile:getItemById(id)
		if it then
			return it
		end
	end
	return nil
end

local function stageFor(count)
	if count >= PK.stage3 then
		return STAGE3
	elseif count >= PK.stage2 then
		return STAGE2
	end
	return MEAGER
end

-- back to a meager porker with nobody's food in it
local function resetSty(why)
	if S.fatEvent then
		stopEvent(S.fatEvent)
		S.fatEvent = nil
	end
	if S.fatId then
		local fat = Creature(S.fatId)
		if fat then
			fat:remove()
		end
		S.fatId = nil
	end
	S.count, S.fed, S.names, S.fatUntil = 0, {}, {}, nil
	local it = porkerItem()
	if it then
		if it:getId() ~= MEAGER then
			it:transform(MEAGER)
		end
	elseif O.mapLoaded() then
		Game.createItem(MEAGER, 1, P.porker)
	end
	log("porker: sty reset (%s)", why or "?")
end
O.porkerReset = resetSty

local function fatTimeout(round)
	S.fatEvent = nil
	if S.round ~= round or not S.fatId then
		return
	end
	P.porker:sendMagicEffect(CONST_ME_POFF)
	log("porker: the Fat Porker was not slaughtered in time, it shrinks back")
	resetSty("timeout")
end

local function makeFat()
	local it = porkerItem()
	if it then
		it:remove()
	end
	local fat = Game.createMonster("Fat Porker", P.porker, false, true)
	if not fat then
		log("porker: could not place the Fat Porker")
		resetSty("no place")
		return
	end
	S.round = S.round + 1
	S.fatId = fat:getId()
	S.fatUntil = os.time() + PK.fatSeconds
	S.fatEvent = addEvent(fatTimeout, PK.fatSeconds * 1000, S.round)
	P.porker:sendMagicEffect(CONST_ME_MAGIC_GREEN)
	local feeders = 0
	for _ in pairs(S.fed) do
		feeders = feeders + 1
	end
	log("porker: fed %d times by %d player(s): the Fat Porker is here", S.count, feeders)
	for _, spec in ipairs(Game.getSpectators(P.porker, false, true, 8, 8, 6, 6)) do
		spec:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The porker is fat now. Slaughter it!")
	end
end

-- feed one item: true when it was eaten
function O.porkerFeed(player, n)
	n = n or 1
	if S.fatId then
		player:sendTextMessage(MESSAGE_FAILURE, "The porker is fat enough. Slaughter it!")
		return false
	end
	local now = os.time()
	local untilTs = tonumber(kv(player):get("cooldown")) or 0
	if untilTs > now then
		local left = math.ceil((untilTs - now) / 60)
		player:sendTextMessage(MESSAGE_FAILURE, string.format("The porker does not want any more food from you. Come back in %d minute%s.", left, left == 1 and "" or "s"))
		log("porker: %s refused: cooldown %d min", player:getName(), left)
		return false
	end
	local guid = player:getGuid()
	S.fed[guid] = (S.fed[guid] or 0) + n
	S.names[guid] = player:getName()
	S.count = math.min(PK.need, S.count + n)
	log("porker: %s fed it (%d by them, %d/%d)", player:getName(), S.fed[guid], S.count, PK.need)
	if S.count >= PK.need then
		makeFat()
		return true
	end
	local it = porkerItem()
	local want = stageFor(S.count)
	if it and it:getId() ~= want then
		it:transform(want)
		P.porker:sendMagicEffect(CONST_ME_MAGIC_GREEN)
		log("porker: stage %d at %d feedings", STAGE_OF[want], S.count)
	end
	return true
end

-- -----------------------------------------------------------------------------------------
-- Feeding: one of the six foods used on the porker
-- -----------------------------------------------------------------------------------------
local food = Action()

function food.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.getId or not STAGE_OF[target:getId()] then
		return false
	end
	if not O.mapLoaded() or target:getPosition() ~= P.porker then
		return false
	end
	if O.porkerFeed(player, 1) then
		item:remove(1)
		P.porker:sendMagicEffect(CONST_ME_HEARTS)
	end
	return true
end

for _, id in ipairs(FOODS) do
	food:id(id)
end
-- the porker stands inside the sty's fence ring: nobody can stand next to it, so the food is used from
-- outside the fence (own default: any distance in sight, like the Schnitzel Meat Grinder)
food:allowFarUse(true)
food:register()

-- -----------------------------------------------------------------------------------------
-- The slaughter: every player who fed it AND damaged the Fat Porker is rewarded
-- -----------------------------------------------------------------------------------------
local death = CreatureEvent("OrcsoberfestFatPorkerDeath")

function death.onDeath(creature, corpse, killer, mostDamageKiller, lastHitUnjustified, mostDamageUnjustified)
	if S.fatId ~= creature:getId() then
		return true
	end
	local now = os.time()
	local rewarded = {}
	for cid, _ in pairs(creature:getDamageMap() or {}) do
		local p = Player(cid)
		if p then
			local guid = p:getGuid()
			local fed = S.fed[guid] or 0
			if fed > 0 then
				local pts = pointsFor(fed)
				kv(p):set("cooldown", now + PK.cooldown)
				kv(p):set("wins", (tonumber(kv(p):get("wins")) or 0) + 1)
				if O.welcomeMark then
					O.welcomeMark(p, "porker")
				end
				if EventsScheduler.isActive(ID) then
					O.addPoints(p, pts, "do not feed the porker")
				end
				rewarded[#rewarded + 1] = string.format("%s fed=%d points=%d", p:getName(), fed, pts)
			else
				p:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You did not feed the porker, so you get nothing.")
				rewarded[#rewarded + 1] = string.format("%s fed=0 points=0", p:getName())
			end
		end
	end
	log("porker: the Fat Porker was slaughtered: %s", #rewarded > 0 and table.concat(rewarded, ", ") or "nobody")
	S.fatId = nil
	addEvent(resetSty, 2000, "slaughtered")
	return true
end

death:register()

-- -----------------------------------------------------------------------------------------
-- The Orgers drop the food (registered by the three Orger monster files)
-- -----------------------------------------------------------------------------------------
ORCSOBERFEST_ORGER_DROP = ORCSOBERFEST_ORGER_DROP or {}
local DROP = ORCSOBERFEST_ORGER_DROP

local orgerThink = CreatureEvent("OrcsoberfestOrgerThink")

function orgerThink.onThink(creature, interval)
	local here = creature:getPosition()
	if not O.mapLoaded() or not (O.inBox(here) or (O.inFeedingGrounds ~= nil and O.inFeedingGrounds(here))) then
		return true
	end
	local cid = creature:getId()
	local now = os.time()
	local nextTs = DROP[cid]
	if not nextTs then
		DROP[cid] = now + math.random(PK.dropMin, PK.dropMax)
		return true
	end
	if now < nextTs then
		return true
	end
	DROP[cid] = now + math.random(PK.dropMin, PK.dropMax)
	local pos = creature:getPosition()
	local tile = Tile(pos)
	if not tile or tile:hasFlag(TILESTATE_PROTECTIONZONE) then
		return true
	end
	local it = Game.createItem(FOODS[math.random(#FOODS)], 1, pos)
	if it then
		it:decay()
		log("porker: %s dropped %s at %d,%d,%d", creature:getName(), ItemType(it:getId()):getName(), pos.x, pos.y, pos.z)
	end
	return true
end

orgerThink:register()

local orgerDeath = CreatureEvent("OrcsoberfestOrgerDropClear")
function orgerDeath.onDeath(creature)
	DROP[creature:getId()] = nil
	return true
end
orgerDeath:register()

-- island loaded at boot: a meager porker in the sty
local prevLoaded = O.onIslandLoaded
function O.onIslandLoaded()
	if prevLoaded then
		prevLoaded()
	end
	resetSty("island loaded")
end

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.orcsoberfest = AnnualEvents.internals.orcsoberfest or {}
AnnualEvents.internals.orcsoberfest.porker = {
	FOODS = FOODS,
	FOOD_SET = FOOD_SET,
	PK = PK,
	S = S,
	kv = kv,
	pointsFor = pointsFor,
	porkerItem = porkerItem,
	resetSty = resetSty,
}
