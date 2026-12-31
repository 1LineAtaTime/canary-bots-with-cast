-- Orcsoberfest: The Feeding Grounds.
-- Uses the Orcsoberfest table of orcsoberfest.lua and Orcsoberfest.schnitzelPoints / schnitzelSpend
-- (orcsoberfest_schnitzel.lua), Orcsoberfest.welcomeMark (orcsoberfest_rewards.lua) and
-- Orcsoberfest.feastLobby (orcsoberfest_feast.lua), all at run time. The Orgers are
-- data-otservbr-global/monster/event_creatures/orger.lua, loricate_orger.lua, bellicose_orger.lua; their porker food
-- comes from orcsoberfest_porker.lua (an Orger think event).
--
-- Official behaviour:
--   * 10 Schnitzel Points open the Feeding Grounds for 2 hours; the Orgers inside drop the porker food.
--     Mopping Up Vomit: needs a Broom, once every 15 minutes, 1 festive point: the Orgers spawn Vomit
--     Puddles inside the Feeding Grounds; use a regular Broom on one to get the point. The feast: enter the
--     Feeding Grounds, go to the second floor and find the teleport on the west side of the cave. The
--     Feeding Grounds creatures are Orger, Loricate Orger, Bellicose Orger. Orcsoberfest Welcome: sweeping
--     Orger vomit once.
--   * The teleport just north of the island's entrance; a player may stay 2 hours, then is kicked out and
--     can only enter again with another 10 Schnitzel Points; the vomit can be repeated every 15 minutes.
--   * "Let's clean the scene! Earned 1 festive point."
--
-- The cave is not in LuN's map. It is the event map data-otservbr-global/world/annual_events/orcsoberfest/
-- feeding_grounds.otbm (README there; floor 8 -> z11, floor 9 -> z12, real + 54,7), loaded with the island at
-- a server start on an event day. The z7 teleport 33805,31081 is the way in.
--
-- Own defaults (not published): the grounds by minimap colour (grass), the rock walls, the holes over
-- ladders, the way out and the arrival tile; the Vomit Puddle is item 32022 (the client's unnamed 12.20 decal
-- next to the Orcsoberfest foods); 26 Orgers, 9 Loricate and 5 Bellicose Orgers at random cave tiles, a new
-- one 60 s after one dies, never within 7 tiles of a player or 10 tiles of the arrival and the feast
-- teleport's landing; every 30 s each Orger leaves a puddle with 15 % chance, at most 30 puddles, each for 10
-- minutes; the access check every 30 s; the lines.
local ID = "orcsoberfest"
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local VOMIT, BROOM, TELEPORT = 32022, 3454, 1949
local HOLE, LADDER = 385, 1948
-- the cave floor of feeding_grounds.otbm: rock soil 7880 and mossy floor 39369-39371
local FLOOR = { [7880] = true, [39369] = true, [39370] = true, [39371] = true }

local FG = {
	cost = 10,
	access = 2 * 60 * 60,
	checkSeconds = 30,
	orgers = { { "Orger", 26 }, { "Loricate Orger", 9 }, { "Bellicose Orger", 5 } },
	respawnSeconds = 60,
	spawnSafe = 7,
	entrySafe = 10,
	vomitEvery = 30,
	vomitChance = 15,
	vomitMax = 30,
	vomitSeconds = 10 * 60,
	vomitCooldown = 15 * 60,
}
O.FEEDING = FG

local P = {
	entry = Position(33805, 31081, 7), -- the z7 attraction teleport
	outside = Position(33805, 31083, 7),
	-- the cave's two teleports (feeding_grounds.otbm; build() checks them)
	exit = Position(33779, 31089, 11),
	feast = Position(33822, 31107, 12),
}
-- the cave's boxes (feeding_grounds.otbm; Canary z11/z12 hold nothing else there): the 2-hour check, the broom and
-- the closed-window login (orcsoberfest.lua) ask O.isFeedingTile
local BOXES = {
	[11] = { x1 = 33756, y1 = 31003, x2 = 33867, y2 = 31109 },
	[12] = { x1 = 33817, y1 = 31017, x2 = 33906, y2 = 31137 },
}

-- { built, walk = { positions }, exit, arrive, feast, feastBack, mobs = { [cid] = name }, vomit = { [key] = untilTs },
--   loop }
ORCSOBERFEST_FEEDING = ORCSOBERFEST_FEEDING or { mobs = {}, vomit = {}, loop = 0 }
local S = ORCSOBERFEST_FEEDING

-- in a box and on the cave's own ground (rock soil, moss, a hole, the mossy wall), or on no tile at all (a login
-- with the map not loaded); other maps' tiles inside the boxes are not the cave
local function inCave(pos)
	local b = BOXES[pos.z]
	if not (b ~= nil and pos.x >= b.x1 and pos.x <= b.x2 and pos.y >= b.y1 and pos.y <= b.y2) then
		return false
	end
	local tile = Tile(pos)
	local g = tile and tile:getGround()
	if not g then
		return true
	end
	local gid = g:getId()
	return FLOOR[gid] or gid == HOLE or (gid >= 15347 and gid <= 15350)
end
O.inFeedingGrounds = inCave
O.isFeedingTile = inCave

local function kv(player)
	return player:kv():scoped(ID):scoped("feeding")
end

local function accessLeft(player)
	return math.max(0, (tonumber(kv(player):get("until")) or 0) - os.time())
end
O.feedingAccessLeft = accessLeft

local function walkableNear(pos)
	for _, off in ipairs({ { 0, 1 }, { 1, 0 }, { -1, 0 }, { 0, -1 }, { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 } }) do
		local p = Position(pos.x + off[1], pos.y + off[2], pos.z)
		local tile = Tile(p)
		if tile and tile:getGround() and not tile:hasProperty(CONST_PROP_BLOCKSOLID) and not tile:hasFlag(TILESTATE_FLOORCHANGE) and not tile:getItemById(TELEPORT) then
			return p
		end
	end
	return pos
end

-- -----------------------------------------------------------------------------------------
-- The cave
-- -----------------------------------------------------------------------------------------
-- the cave is map content (feeding_grounds.otbm, loaded with the island at a server start on an event day): read
-- the walkable floor, the holes, the ladders and the two teleports from it
local function build()
	if S.built then
		return true
	end
	if not O.mapLoaded() then
		return false
	end
	local walk, ladders, holes = {}, {}, 0
	S.exit, S.feast = nil, nil
	for z, b in pairs(BOXES) do
		for y = b.y1, b.y2 do
			for x = b.x1, b.x2 do
				local pos = Position(x, y, z)
				local tile = Tile(pos)
				local g = tile and tile:getGround()
				if g then
					local gid = g:getId()
					if gid == HOLE then
						holes = holes + 1
					elseif tile:getItemById(LADDER) then
						ladders[#ladders + 1] = pos
					elseif tile:getItemById(TELEPORT) then
						if z == 11 then
							S.exit = pos
						else
							S.feast = pos
						end
					elseif FLOOR[gid] and tile:getItemCount() == 0 then
						-- rock soil / mossy floor with nothing on it (the slope's stones and the mossy wall block;
						-- other maps' tiles inside the boxes are not the cave)
						walk[#walk + 1] = pos
					end
				end
			end
		end
	end
	if #walk == 0 then
		return false
	end
	S.walk = walk
	S.ladders = ladders
	if S.exit ~= P.exit or S.feast ~= P.feast then
		logger.warn("[Annual Events] {}", "orcsoberfest: feeding_grounds.otbm teleports moved: update P.exit / P.feast")
	end
	S.arrive = S.exit and walkableNear(S.exit)
	S.feastBack = S.feast and walkableNear(S.feast)
	S.built = true
	log("feeding: cave read from the map (%d walkable, %d holes, %d ladders, exit %s, feast %s)", #walk, holes, #ladders, S.exit and string.format("%d,%d,%d", S.exit.x, S.exit.y, S.exit.z) or "-", S.feast and string.format("%d,%d,%d", S.feast.x, S.feast.y, S.feast.z) or "-")
	return true
end

function O.feedingFeastReturn()
	return S.feastBack or O.POS.arrival
end

-- -----------------------------------------------------------------------------------------
-- The Orgers
-- -----------------------------------------------------------------------------------------
local function farFromPlayers(pos)
	for _, c in ipairs(Game.getSpectators(pos, false, true, FG.spawnSafe, FG.spawnSafe, FG.spawnSafe, FG.spawnSafe)) do
		if c:getPosition().z == pos.z then
			return false
		end
	end
	return true
end

local function nearEntry(pos)
	for _, e in ipairs({ S.arrive, S.feastBack }) do
		if e and e.z == pos.z and math.max(math.abs(e.x - pos.x), math.abs(e.y - pos.y)) <= FG.entrySafe then
			return true
		end
	end
	return false
end

local function spawnOne(name, safe)
	if not S.walk or #S.walk == 0 or not O.open() then
		return nil
	end
	for _ = 1, 20 do
		local pos = S.walk[math.random(#S.walk)]
		local tile = Tile(pos)
		if tile and not tile:getTopCreature() and not nearEntry(pos) and (not safe or farFromPlayers(pos)) then
			local m = Game.createMonster(name, pos, false, true)
			if m then
				m:registerEvent("OrcsoberfestFeedingDeath")
				S.mobs[m:getId()] = name
				return m
			end
		end
	end
	return nil
end

local function populate()
	local have = {}
	for cid, name in pairs(S.mobs) do
		if Creature(cid) then
			have[name] = (have[name] or 0) + 1
		else
			S.mobs[cid] = nil
		end
	end
	local made = 0
	for _, o in ipairs(FG.orgers) do
		for _ = (have[o[1]] or 0) + 1, o[2] do
			if spawnOne(o[1], false) then
				made = made + 1
			end
		end
	end
	log("feeding: %d orgers placed", made)
end

local orgerDeath = CreatureEvent("OrcsoberfestFeedingDeath")

function orgerDeath.onDeath(creature)
	local name = S.mobs[creature:getId()]
	if name then
		S.mobs[creature:getId()] = nil
		addEvent(function(n)
			if not spawnOne(n, true) then
				addEvent(function(n2)
					spawnOne(n2, false)
				end, FG.respawnSeconds * 1000, n)
			end
		end, FG.respawnSeconds * 1000, name)
	end
	return true
end

orgerDeath:register()

-- -----------------------------------------------------------------------------------------
-- The vomit
-- -----------------------------------------------------------------------------------------
local function key(pos)
	return string.format("%d,%d,%d", pos.x, pos.y, pos.z)
end

local function removeVomit(k)
	S.vomit[k] = nil
	local x, y, z = k:match("(%d+),(%d+),(%d+)")
	local tile = Tile(Position(tonumber(x), tonumber(y), tonumber(z)))
	local it = tile and tile:getItemById(VOMIT)
	if it then
		it:remove()
	end
end

local function vomitCount()
	local n = 0
	for _ in pairs(S.vomit) do
		n = n + 1
	end
	return n
end

local function placeVomit(pos)
	local k = key(pos)
	local tile = Tile(pos)
	if S.vomit[k] or not tile or tile:hasFlag(TILESTATE_FLOORCHANGE) or tile:getItemById(TELEPORT) then
		return false
	end
	Game.createItem(VOMIT, 1, pos)
	S.vomit[k] = os.time() + FG.vomitSeconds
	return true
end

local function vomitRound()
	local now = os.time()
	for k, untilTs in pairs(S.vomit) do
		if now >= untilTs then
			removeVomit(k)
		end
	end
	local made = 0
	for cid in pairs(S.mobs) do
		local m = Creature(cid)
		if m and vomitCount() < FG.vomitMax and math.random(100) <= FG.vomitChance then
			if placeVomit(m:getPosition()) then
				made = made + 1
			end
		end
	end
	if made > 0 then
		log("feeding: the orgers left %d vomit puddles (%d now)", made, vomitCount())
	end
end

local broom = Action()

function broom.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.getId or target:getId() ~= VOMIT then
		return false
	end
	if not O.open() or not inCave(toPosition) then
		return false
	end
	local k = kv(player)
	local wait = (tonumber(k:get("vomit")) or 0) - os.time()
	if wait > 0 then
		local m = math.ceil(wait / 60)
		player:sendTextMessage(MESSAGE_FAILURE, string.format("You have cleaned enough for now. Come back in %d minute%s.", m, m == 1 and "" or "s"))
		log("feeding: %s swept too soon (%d s)", player:getName(), wait)
		return true
	end
	removeVomit(key(toPosition))
	toPosition:sendMagicEffect(CONST_ME_POFF)
	k:set("vomit", os.time() + FG.vomitCooldown)
	player:say("Let's clean the scene!", TALKTYPE_MONSTER_SAY)
	O.addPoints(player, 1, "vomit")
	if O.welcomeMark then
		O.welcomeMark(player, "vomit")
	end
	log("feeding: %s swept a vomit puddle at %d,%d,%d", player:getName(), toPosition.x, toPosition.y, toPosition.z)
	return true
end

broom:id(BROOM)
broom:register()

-- -----------------------------------------------------------------------------------------
-- The way in (10 Schnitzel Points for 2 hours), the way out, the feast teleport, the 2-hour end
-- -----------------------------------------------------------------------------------------
local function enter(player)
	player:teleportTo(S.arrive)
	S.arrive:sendMagicEffect(CONST_ME_TELEPORT)
end

local prevStep = O.attractionStep

function O.attractionStep(player, a, pos, fromPos)
	if pos ~= P.entry then
		return prevStep ~= nil and prevStep(player, a, pos, fromPos) or false
	end
	if not S.built or not S.arrive then
		return false
	end
	local left = accessLeft(player)
	if left > 0 then
		enter(player)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("Welcome back to the Feeding Grounds. You may stay %d more minutes.", math.ceil(left / 60)))
		log("feeding: %s entered (%d s left)", player:getName(), left)
		return true
	end
	local points = O.schnitzelPoints and O.schnitzelPoints(player) or 0
	if not O.schnitzelSpend or not O.schnitzelSpend(player, FG.cost) then
		player:teleportTo(fromPos)
		player:sendTextMessage(MESSAGE_FAILURE, string.format("You need %d Schnitzel Points to enter the Feeding Grounds. You have %d.", FG.cost, points))
		log("feeding: %s refused (%d schnitzel points)", player:getName(), points)
		return true
	end
	kv(player):set("until", os.time() + FG.access)
	enter(player)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You spend %d Schnitzel Points. The Feeding Grounds are open to you for 2 hours.", FG.cost))
	log("feeding: %s paid %d schnitzel points: 2 hours", player:getName(), FG.cost)
	return true
end

local function leave(player, text)
	player:teleportTo(P.outside)
	P.outside:sendMagicEffect(CONST_ME_TELEPORT)
	if text then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, text)
	end
end

local tpStep = MoveEvent()

function tpStep.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not O.mapLoaded() or not inCave(position) then
		return true
	end
	if S.exit and position == S.exit then
		leave(player, nil)
		log("feeding: %s left the feeding grounds", player:getName())
	elseif S.feast and position == S.feast and O.feastLobby then
		O.feastLobby(player)
	end
	return true
end

tpStep:type("stepin")
tpStep:position(P.exit)
tpStep:position(P.feast)
tpStep:register()

local function checkLoop(n)
	if n ~= S.loop or not O.mapLoaded() then
		return
	end
	for _, p in ipairs(Game.getPlayers()) do
		if inCave(p:getPosition()) and accessLeft(p) <= 0 and not p:getGroup():getAccess() then
			leave(p, "Your time in the Feeding Grounds is over.")
			log("feeding: %s's 2 hours are over: thrown out", p:getName())
		end
	end
	S.tick = (S.tick or 0) + 1
	if S.tick % math.max(1, math.floor(FG.vomitEvery / FG.checkSeconds)) == 0 then
		vomitRound()
	end
	addEvent(checkLoop, FG.checkSeconds * 1000, n)
end

local prevLoaded = O.onIslandLoaded
function O.onIslandLoaded()
	if prevLoaded then
		prevLoaded()
	end
	if build() then
		populate()
		S.loop = S.loop + 1
		addEvent(checkLoop, FG.checkSeconds * 1000, S.loop)
	end
end

local prevClosed = O.onIslandClosed
function O.onIslandClosed()
	if prevClosed then
		prevClosed()
	end
	for cid in pairs(S.mobs) do
		local m = Creature(cid)
		if m then
			m:remove()
		end
	end
	S.mobs = {}
	for k in pairs(S.vomit) do
		removeVomit(k)
	end
	S.loop = S.loop + 1
end

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.orcsoberfest = AnnualEvents.internals.orcsoberfest or {}
AnnualEvents.internals.orcsoberfest.feeding = {
	FG = FG,
	P = P,
	S = S,
	inCave = inCave,
	kv = kv,
	accessLeft = accessLeft,
	walkableNear = walkableNear,
	vomitCount = vomitCount,
	placeVomit = placeVomit,
	checkLoop = checkLoop,
}
