-- Orcsoberfest: the Sausage Eating Contest.
-- Uses the Orcsoberfest table of orcsoberfest.lua at run time.
--
-- Official behaviour:
--   * North-east of the games. At least 3 players, at most 5; once every 15 minutes; being hungry is highly
--     recommended. After the lever each character is sent to one of the tables with Competition Sausages;
--     use the plate to eat the sausage, after a few seconds a new sausage comes. Those who eat all their
--     sausages during the contest (5 rounds) win. Each sausage adds a different amount to the food timer;
--     full before the end = lost. 6 / 8 / 10 festive points for 3 / 4 / 5 players.
--   * Competition Sausage (32015-32019): 5 kinds that look the same, each with a different regeneration
--     duration. The appearances give 32014 (not usable) as the empty plate.
--   * A sausage not eaten in time -> disqualified and thrown out; an empty plate in front of you at the end
--     -> the points.
--   * Orcsoberfest Welcome: the eating contest counts even if there is a tie.
--   * Anywhere from one to seven minutes of regeneration time per bite. foods.lua refuses at 1200 s of
--     regeneration ("You are full.").
--
-- Map (✶ LuN's island): entry teleport 33876,31076 (west) -> the room 33878-33887 x 31076-31078 with the
-- lever 8911 at 33878,31076 and the exit teleport 33887,31078; five booths at (33878/80/82/84/86, 31073), a
-- counter north of each (x,31072), a teleport south of each (x,31074). The map has All Knowing Sausages 32064
-- (a 100-point prize at Xaver) on the counters: replaced by empty plates at island load.
--
-- Own defaults (not published): a round of 8 s (about 40 s for the five rounds), the five kinds 60 / 150 /
-- 240 / 330 / 420 s of regeneration (the "1 to 7 minutes" spread evenly), every player gets the same kind in
-- a round (luck lies in the hunger and the kinds), the winners' points by the number of players who started,
-- the landings and the lines.
local ID = "orcsoberfest"
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local PLATE = 32014
local KNOWING = 32064
local LEVER_UP, LEVER_DOWN = 8911, 8912
-- competition sausage -> regeneration seconds
local SAUSAGES = { [32015] = 60, [32016] = 150, [32017] = 240, [32018] = 330, [32019] = 420 }
local SAUSAGE_IDS = { 32015, 32016, 32017, 32018, 32019 }
local FULL = 1200

local P = {
	lever = Position(33878, 31076, 7),
	entry = Position(33876, 31076, 7),
	exit = Position(33887, 31078, 7),
	room = Position(33880, 31077, 7), -- landing of the entry teleport
	outside = Position(33889, 31078, 7), -- landing of the exit teleport
}
local ROOM = { fromX = 33878, toX = 33886, fromY = 31076, toY = 31078, z = 7 }
local BOOTHS = {}
for i, x in ipairs({ 33878, 33880, 33882, 33884, 33886 }) do
	BOOTHS[i] = { stand = Position(x, 31073, 7), plate = Position(x, 31072, 7), door = Position(x, 31074, 7), back = Position(x, 31077, 7) }
end

local SC = {
	minPlayers = 3,
	maxPlayers = 5,
	rounds = 5,
	roundSeconds = 8,
	cooldown = 15 * 60,
	points = { [3] = 6, [4] = 8, [5] = 10 },
}
O.SAUSAGE = SC

local function inBox(pos, b)
	return pos.z == b.z and pos.x >= b.fromX and pos.x <= b.toX and pos.y >= b.fromY and pos.y <= b.toY
end

local function kv(player)
	return player:kv():scoped(ID):scoped("sausage")
end

-- the running contest: { seq, round, kind, n, seats = { [i] = { guid, name, out } } }
ORCSOBERFEST_SAUSAGE = ORCSOBERFEST_SAUSAGE or { contest = nil, seq = 0 }
local S = ORCSOBERFEST_SAUSAGE

local function plateItem(pos)
	local tile = Tile(pos)
	if not tile then
		return nil
	end
	local item = tile:getItemById(PLATE)
	if item then
		return item
	end
	for _, id in ipairs(SAUSAGE_IDS) do
		item = tile:getItemById(id)
		if item then
			return item
		end
	end
	return nil
end

local function setPlate(i, id)
	local pos = BOOTHS[i].plate
	local tile = Tile(pos)
	if not tile then
		return false
	end
	local knowing = tile:getItemById(KNOWING)
	while knowing do
		knowing:remove()
		knowing = tile:getItemById(KNOWING)
	end
	local item = plateItem(pos)
	if item then
		if item:getId() ~= id then
			item:transform(id)
		end
	else
		Game.createItem(id, 1, pos)
	end
	return true
end

local function clearPlates()
	for i = 1, #BOOTHS do
		setPlate(i, PLATE)
	end
end

local function seatOf(player)
	local c = S.contest
	if not c then
		return nil
	end
	for i, s in pairs(c.seats) do
		if s.guid == player:getGuid() then
			return i, s
		end
	end
	return nil
end

local function throwOut(i, s, text)
	s.out = true
	local player = Player(s.name)
	if player then
		if player:getPosition() == BOOTHS[i].stand then
			player:teleportTo(BOOTHS[i].back)
			BOOTHS[i].back:sendMagicEffect(CONST_ME_TELEPORT)
		end
		if text then
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, text)
		end
	end
	setPlate(i, PLATE)
end

local function finish()
	local c = S.contest
	if not c then
		return
	end
	S.contest = nil
	local pts = SC.points[c.n] or SC.points[SC.minPlayers] or 0
	local winners = {}
	for i, s in pairs(c.seats) do
		if not s.out then
			winners[#winners + 1] = s.name
			local player = Player(s.name)
			if player then
				local k = kv(player)
				k:set("wins", (tonumber(k:get("wins")) or 0) + 1)
				if O.welcomeMark then
					O.welcomeMark(player, "sausage")
				end
				player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You ate all your sausages. You are a winner of the Sausage Eating Contest!")
				if EventsScheduler.isActive(ID) then
					O.addPoints(player, pts, "sausage eating contest")
					player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("Earned %d festive points.", pts))
				end
				if player:getPosition() == BOOTHS[i].stand then
					player:teleportTo(BOOTHS[i].back)
					BOOTHS[i].back:sendMagicEffect(CONST_ME_TELEPORT)
				end
			end
		end
	end
	clearPlates()
	log("sausage: contest over, players=%d winners=%d (%s) points=%d", c.n, #winners, table.concat(winners, ","), #winners > 0 and pts or 0)
end
O.sausageFinish = finish

local function roundEnd(seq)
	local c = S.contest
	if not c or c.seq ~= seq then
		return
	end
	-- a plate that still holds a sausage, or a player who left the booth: out
	local left = 0
	for i, s in pairs(c.seats) do
		if not s.out then
			local player = Player(s.name)
			local item = plateItem(BOOTHS[i].plate)
			if not player or player:getPosition() ~= BOOTHS[i].stand then
				throwOut(i, s, nil)
				log("sausage: %s left the booth in round %d: out", s.name, c.round)
			elseif item and item:getId() ~= PLATE then
				throwOut(i, s, "You did not finish your sausage in time. You are out of the contest!")
				log("sausage: %s did not eat in round %d: out", s.name, c.round)
			else
				left = left + 1
			end
		end
	end
	if c.round >= SC.rounds or left == 0 then
		finish()
		return
	end
	addEvent(function(sq)
		local cc = S.contest
		if not cc or cc.seq ~= sq then
			return
		end
		cc.round = cc.round + 1
		cc.kind = O.sausageKind and O.sausageKind(cc.round) or SAUSAGE_IDS[math.random(#SAUSAGE_IDS)]
		for i, s in pairs(cc.seats) do
			if not s.out then
				setPlate(i, cc.kind)
			end
		end
		log("sausage: round %d, sausage %d (%d s)", cc.round, cc.kind, SAUSAGES[cc.kind])
		addEvent(roundEnd, SC.roundSeconds * 1000, sq)
	end, 1000, seq)
end

local function start(players)
	S.seq = S.seq + 1
	local c = { seq = S.seq, round = 0, n = #players, seats = {} }
	S.contest = c
	local now = os.time()
	for i, player in ipairs(players) do
		c.seats[i] = { guid = player:getGuid(), name = player:getName(), out = false }
		kv(player):set("cooldown", now + SC.cooldown)
		player:teleportTo(BOOTHS[i].stand)
		BOOTHS[i].stand:sendMagicEffect(CONST_ME_TELEPORT)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("The Sausage Eating Contest begins! Eat the sausage on your plate in each of the %d rounds.", SC.rounds))
	end
	local names = {}
	for _, p in ipairs(players) do
		names[#names + 1] = p:getName()
	end
	log("sausage: contest started with %d players (%s)", #players, table.concat(names, ","))
	-- round 1 comes like the others: the round-end handler of "round 0" serves the first sausages
	c.round = 0
	addEvent(function(sq)
		local cc = S.contest
		if not cc or cc.seq ~= sq then
			return
		end
		cc.round = 1
		cc.kind = O.sausageKind and O.sausageKind(1) or SAUSAGE_IDS[math.random(#SAUSAGE_IDS)]
		for i in pairs(cc.seats) do
			setPlate(i, cc.kind)
		end
		log("sausage: round 1, sausage %d (%d s)", cc.kind, SAUSAGES[cc.kind])
		addEvent(roundEnd, SC.roundSeconds * 1000, sq)
	end, 1000, S.seq)
end

-- -----------------------------------------------------------------------------------------
-- The lever
-- -----------------------------------------------------------------------------------------
local function leverBack(pos)
	local tile = Tile(pos)
	local item = tile and tile:getItemById(LEVER_DOWN)
	if item then
		item:transform(LEVER_UP)
	end
end

local lever = Action()

function lever.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local id = item:getId()
	if (id ~= LEVER_UP and id ~= LEVER_DOWN) or not O.mapLoaded() then
		return false
	end
	if not inBox(player:getPosition(), ROOM) then
		return false
	end
	if S.contest then
		player:sendTextMessage(MESSAGE_FAILURE, "A contest is running. Wait until it is over.")
		log("sausage: %s at the lever: a contest is running", player:getName())
		return true
	end
	local now = os.time()
	local ready, waiting = {}, {}
	for _, c in ipairs(Game.getSpectators(Position(33882, 31077, 7), false, true, 5, 5, 2, 2)) do
		local p = c:getPlayer()
		if p and inBox(p:getPosition(), ROOM) then
			if (tonumber(kv(p):get("cooldown")) or 0) > now then
				waiting[#waiting + 1] = p
			else
				ready[#ready + 1] = p
			end
		end
	end
	-- the lever user first, then the others in the room
	table.sort(ready, function(a, b)
		if a == player or b == player then
			return a == player
		end
		return a:getGuid() < b:getGuid()
	end)
	for _, p in ipairs(waiting) do
		local left = math.ceil(((tonumber(kv(p):get("cooldown")) or 0) - now) / 60)
		p:sendTextMessage(MESSAGE_FAILURE, string.format("You have to wait %d minute%s before you can join the contest again.", left, left == 1 and "" or "s"))
	end
	local need = O.sausageMin or SC.minPlayers
	if #ready < need then
		player:sendTextMessage(MESSAGE_FAILURE, string.format("At least %d players who may compete must stand in this room.", need))
		log("sausage: %s at the lever: %d ready, %d waiting, need %d", player:getName(), #ready, #waiting, need)
		return true
	end
	while #ready > SC.maxPlayers do
		table.remove(ready)
	end
	if id == LEVER_UP then
		item:transform(LEVER_DOWN)
		addEvent(leverBack, 2000, Position(toPosition.x, toPosition.y, toPosition.z))
	end
	start(ready)
	return true
end

lever:position(P.lever)
lever:register()

-- -----------------------------------------------------------------------------------------
-- The plates
-- -----------------------------------------------------------------------------------------
local plate = Action()

function plate.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local id = item:getId()
	local i, s = seatOf(player)
	if not i or s.out or item:getPosition() ~= BOOTHS[i].plate then
		player:sendTextMessage(MESSAGE_FAILURE, "This is not your plate.")
		return true
	end
	if id == PLATE then
		player:sendTextMessage(MESSAGE_FAILURE, "Your plate is empty. Wait for the next sausage.")
		return true
	end
	local secs = SAUSAGES[id] or 0
	local cond = player:getCondition(CONDITION_REGENERATION, CONDITIONID_DEFAULT)
	local have = cond and math.floor(cond:getTicks() / 1000) or 0
	if have + secs >= FULL then
		player:sendTextMessage(MESSAGE_FAILURE, "You are full.")
		log("sausage: %s is full in round %d (%d + %d s)", player:getName(), S.contest.round, have, secs)
		return true
	end
	player:feed(secs)
	item:transform(PLATE)
	player:say("Mmmh.", TALKTYPE_MONSTER_SAY)
	log("sausage: %s ate sausage %d in round %d (%d + %d s)", player:getName(), id, S.contest.round, have, secs)
	return true
end

plate:id(PLATE, (table.unpack or unpack)(SAUSAGE_IDS))
plate:register()

-- -----------------------------------------------------------------------------------------
-- The teleports (entry, exit, the booth doors) through orcsoberfest.lua's attraction hook
-- -----------------------------------------------------------------------------------------
local prevStep = O.attractionStep

function O.attractionStep(player, a, pos, fromPos)
	if pos == P.entry then
		player:teleportTo(P.room)
		P.room:sendMagicEffect(CONST_ME_TELEPORT)
		log("sausage: %s entered the contest room", player:getName())
		return true
	end
	if pos == P.exit then
		player:teleportTo(P.outside)
		P.outside:sendMagicEffect(CONST_ME_TELEPORT)
		log("sausage: %s left the contest room", player:getName())
		return true
	end
	for i, b in ipairs(BOOTHS) do
		if pos == b.door then
			local si, s = seatOf(player)
			if si then
				throwOut(si, s, "You left the table. You are out of the contest!")
			end
			player:teleportTo(b.back)
			b.back:sendMagicEffect(CONST_ME_TELEPORT)
			log("sausage: %s left booth %d", player:getName(), i)
			return true
		end
	end
	return prevStep ~= nil and prevStep(player, a, pos, fromPos) or false
end

-- the booth doors and the exit are inert teleports of the map that orcsoberfest.lua does not
-- watch: a move event of their own, into the same handler
local doorStep = MoveEvent()

function doorStep.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not O.mapLoaded() then
		return true
	end
	O.attractionStep(player, nil, position, fromPosition)
	return true
end

doorStep:type("stepin")
for _, b in ipairs(BOOTHS) do
	doorStep:position(b.door)
end
doorStep:position(P.exit)
doorStep:register()

-- -----------------------------------------------------------------------------------------
-- Login in a booth without a contest -> the room
-- -----------------------------------------------------------------------------------------
local login = CreatureEvent("OrcsoberfestSausageLogin")

function login.onLogin(player)
	if not O.mapLoaded() then
		return true
	end
	local pos = player:getPosition()
	for _, b in ipairs(BOOTHS) do
		if pos == b.stand and not seatOf(player) then
			player:teleportTo(b.back)
			log("sausage: %s logged in at a table: moved to the room", player:getName())
			break
		end
	end
	return true
end

login:register()

local prevLoaded = O.onIslandLoaded
function O.onIslandLoaded()
	if prevLoaded then
		prevLoaded()
	end
	clearPlates()
	log("sausage: plates set on the %d tables", #BOOTHS)
end

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.orcsoberfest = AnnualEvents.internals.orcsoberfest or {}
AnnualEvents.internals.orcsoberfest.sausage = {
	SAUSAGES = SAUSAGES,
	BOOTHS = BOOTHS,
	SC = SC,
	kv = kv,
	S = S,
	plateItem = plateItem,
	throwOut = throwOut,
	finish = finish,
}
