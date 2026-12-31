--[[
	Nimmersatt's Lair (a world-quest raid every 6 months).

	Official behaviour:
	  * twice a year, about 6 months apart; premium, no level; the dragon Nimmersatt is distracted and its lair on
	    Banor's Eye (an Ice Island north-west of Carlin) can be breached.
	  * "The dragon Nimmersatt is distracted! Help to breach its lair! Join the heist at the coast north of Carlin!"
	    at the start and every 15 minutes until the wall is destroyed; then "Nimmersatts lair is opened! The heist
	    has ended!".
	  * Rascalio on the coast north of Carlin (32259,31642,7) brings players to the island: hi, passage, yes. The
	    hole in the island's frozen lake (32252,31588,7) leads down into the dragon cave.
	  * Snowballs are picked from the snow heaps at the north end of the cave (32244,31566 / 32243,31559 /
	    32238,31557, z8), one at a time, every 3 seconds, and last 60 seconds in the backpack ("You feel cold and
	    really cool for a while!"). Each one thrown at the Lava Wall near the entrance (32257,31586,8) damages it;
	    the raid is over when it falls.
	  * The cave holds only Dragon Brides (immortal, no damage, no loot), every 6 seconds an effect around them:
	    the green one (Dragon look) musical notes and fear, the red one (Dragon Lord look) fire, it burns the
	    snowball you carry, the blue one (Frost Dragon look) ice and root (other sources list fear, drunkenness and
	    frozen). The island surface has Silver Rabbits.
	  * The loot (into the reward chest) goes to the players who damaged the wall; the Bottled Dragon Breath (for the
	    Dragon Slayer outfit) goes to the top damage dealers. No achievements.

	The map (data-otservbr-global/world/annual_events/nimmersatt/README.md):
	  * Banor's Eye is on the world map all year (Mifuno's map). Without Rascalio nobody reaches it.
	  * The cave is the event map lair.otbm (README there), loaded at a server start on a day the event is on and
	    never removed. Without that boot the hole stays shut (a live start has no cave).
	  * The rewards use the reward-boss system: the Lava Wall is a reward boss whose `unique` loot (the bottle) only
	    the top score rolls; everybody who hit it finds their share in the reward chest (any depot, or the one in
	    Nimmersatt's lair once it is open).

	Own defaults (not published):
	  * WALL_HP 100000 and SNOWBALL_DAMAGE 100: a player deals about 5,300 damage with ~53 snowballs (100 each), and
	    20 players need ~30 minutes (~20 x 5,000);
	  * the wall stands at 32260,31586,8 (the blocked column x=32260, y 31582-31587; the published spot 32257,31586
	    is three tiles west of it); the column's other tiles are lava wall items (5011), the lair beyond is the east
	    room, opened when the wall falls, with a reward chest at 32266,31586,8 and two hoards of dragon gold;
	  * THROW_RANGE 6 (the snowball's range) with a clear line of sight; the snowball is thrown by "use with" on the
	    wall; only event snowballs (action id SNOWBALL_AID, from the heaps) count; every other damage to the wall is
	    dropped;
	  * BRIDES: 3 of each colour, passive (they walk around, never chase), BRIDE_RADIUS 2 around themselves;
	    fear 2 s, drunkenness 6 s (the red one), root 3 s;
	  * RABBITS: 4 Silver Rabbits on the island while the heist runs;
	  * the window: 1 day (data/json/eventscheduler/events.json); Rascalio on the coast rows only during the heist, the one on the
	    island rows back until the window ends; the ride is free; Rascalio's lines are own wording; the island
	    Rascalio stands at 32231,31584,7 (the published 32231,31586 is sea on this map);
	  * the brides vanish when the wall falls; the wall's remaining health is kept across a restart (the damage
	    shares are not);
	  * a player who logs in on the island or in the cave outside the event is moved to the coast north of Carlin;
	  * nothing else leads to the island.

	State: world KV `nimmersatt`/`world` = { occ, result (0 heist, 1 breached), wallHp, breachedAt, announcedAt }.
	Live creatures and NPCs are tracked in memory.
]]

local ID = "nimmersatt"
local DIR = DATA_DIRECTORY .. "/world/annual_events/nimmersatt/"

Nimmersatt = Nimmersatt or {}
local N = Nimmersatt

local WALL_HP = 100000
local SNOWBALL_DAMAGE = 100
local SNOWBALL_LIFE_MS = 60 * 1000
local HEAP_COOLDOWN_MS = 3000
local THROW_RANGE = 6
local BRIDE_EVERY_MS = 6000
local BRIDE_RADIUS = 2
local BRIDE_KINDS = {
	{ name = "Dragon Bride", count = 3, key = "green" },
	{ name = "Dragon Bride (Lord)", count = 3, key = "red" },
	{ name = "Dragon Bride (Frost)", count = 3, key = "blue" },
}
local RABBITS = 4
local ANNOUNCE_S = 15 * 60
local TICK_MS = 1000
local SAVE_EVERY_S = 30

local SNOWBALL = 2992
local SNOW_HEAP = 611
local HEAP_AID = 52301
local SNOWBALL_AID = 52302
local LAVA_WALL_ITEM = 5011
local LADDER = 1948
local HOLE = 385
local ICE = 800
local REWARD_CHEST = 19250
local HOARD = 21964
local WALL_CORPSE = 4285

local function P(x, y, z)
	return Position(x, y, z)
end

local POS = {
	carlin = P(32259, 31642, 7),
	carlinArrival = P(32259, 31643, 7),
	island = P(32231, 31584, 7),
	islandArrival = P(32232, 31584, 7),
	hole = P(32252, 31588, 7),
	ladder = P(32252, 31588, 8),
	caveArrival = P(32251, 31587, 8),
	wall = P(32260, 31586, 8),
	heap = P(32244, 31565, 8),
	lair = P(32264, 31586, 8),
	chest = P(32266, 31586, 8),
}
N.POS = POS
local WALL_ITEMS = { P(32260, 31582, 8), P(32260, 31583, 8), P(32260, 31584, 8), P(32260, 31585, 8), P(32260, 31587, 8) }
local HOARDS = { P(32267, 31579, 8), P(32266, 31591, 8) }
local ISLAND_BOX = { x1 = 32224, y1 = 31570, x2 = 32269, y2 = 31606, z1 = 7, z2 = 7 }
local CAVE_BOX = { x1 = 32215, y1 = 31552, x2 = 32272, y2 = 31598, z1 = 8, z2 = 8 }
local LAIR_ROOM = { x1 = 32261, y1 = 31576, x2 = 32270, y2 = 31596 }

local MSG = {
	raid = "The dragon Nimmersatt is distracted! Help to breach its lair! Join the heist at the coast north of Carlin!",
	opened = "Nimmersatts lair is opened! The heist has ended!",
	cool = "You feel cold and really cool for a while!",
	-- own wording (no source)
	oneOnly = "You can only carry one snowball at a time.",
	tooSoon = "The snow is still loose. Try again in a moment.",
	frozen = "The snow heap is frozen solid.",
	melted = "Your snowball has melted.",
	burnt = "The dragon bride's fiery breath melts your snowball!",
	notWall = "Throw it at the lava wall!",
	tooFar = "The lava wall is too far away.",
	noSight = "You cannot see the lava wall from here.",
}

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("nimmersatt: " .. fmt, ...))
end

-- N.staysOut(player), optional: true for a player who does not take part (Rascalio does not row them, no raid
-- message at login)
local function staysOut(player)
	return N.staysOut ~= nil and N.staysOut(player) == true
end

local function inBox(pos, b)
	return pos and pos.x >= b.x1 and pos.x <= b.x2 and pos.y >= b.y1 and pos.y <= b.y2 and pos.z >= b.z1 and pos.z <= b.z2
end

local function fmtPos(p)
	return p and string.format("%d,%d,%d", p.x, p.y, p.z) or "-"
end

-- -----------------------------------------------------------------------------------------
-- World state
-- -----------------------------------------------------------------------------------------
local function currentOcc()
	local w = AnnualEvents.window(ID)
	return w and w.occ or 0
end

local function freshWorld(occ)
	return { occ = occ, result = 0, wallHp = WALL_HP, breachedAt = 0, announcedAt = 0 }
end

local function getWorld()
	local w = kv.scoped(ID):get("world")
	if type(w) ~= "table" then
		w = freshWorld(0)
	end
	for k, v in pairs(freshWorld(0)) do
		if w[k] == nil then
			w[k] = v
		end
	end
	return w
end

local function setWorld(w)
	local k = kv.scoped(ID)
	k:set("world", w)
	if k.persist then
		k:persist("world")
	end
end

local function runningWorld()
	local w = getWorld()
	local occ = currentOcc()
	if occ ~= 0 and w.occ ~= occ and EventsScheduler.isActive(ID) then
		w = freshWorld(occ)
		setWorld(w)
		log("new occurrence %s: heist", AnnualEvents.formatTime(occ))
	end
	return w
end

-- -----------------------------------------------------------------------------------------
-- Live state (this process)
-- -----------------------------------------------------------------------------------------
NIMMERSATT_LIVE = NIMMERSATT_LIVE or { built = false, gen = 0, brides = {}, rabbits = {}, npcs = {}, carry = {}, lastHeap = {}, hits = {} }
local LIVE = NIMMERSATT_LIVE

-- The cave is map content (lair.otbm, loaded at a server start on a day the event is on): the walkable cave tiles
-- (for the brides) are read from the loaded map.
local CAVE_WALK = {}
local function scanCave()
	if LIVE.built then
		return true
	end
	if not AnnualEvents.overlayLoaded(ID) or not Tile(POS.ladder) then
		return false
	end
	local walk, heaps = {}, 0
	for y = CAVE_BOX.y1, CAVE_BOX.y2 do
		for x = CAVE_BOX.x1, CAVE_BOX.x2 do
			local tile = Tile(P(x, y, 8))
			if tile and tile:getGround() then
				if tile:getItemById(SNOW_HEAP) then
					heaps = heaps + 1
				elseif not tile:hasFlag(TILESTATE_BLOCKSOLID) and not tile:hasFlag(TILESTATE_FLOORCHANGE) then
					walk[#walk + 1] = { x, y, 8 }
				end
			end
		end
	end
	CAVE_WALK = walk
	LIVE.built = true
	log("cave read from the map: %d walkable tiles, %d snow heaps", #CAVE_WALK, heaps)
	return true
end

local function openHole()
	local tile = Tile(POS.hole)
	local g = tile and tile:getGround()
	if g and g:getId() ~= HOLE then
		g:transform(HOLE)
	end
end

local function closeHole()
	local tile = Tile(POS.hole)
	local g = tile and tile:getGround()
	if g and g:getId() == HOLE then
		g:transform(ICE)
	end
end

local function holeOpen()
	local tile = Tile(POS.hole)
	local g = tile and tile:getGround()
	return g ~= nil and g:getId() == HOLE
end

local function placeItem(pos, id)
	local tile = Tile(pos)
	if tile and not tile:getItemById(id) then
		return Game.createItem(id, 1, pos)
	end
	return tile and tile:getItemById(id)
end

local function removeItem(pos, id)
	local tile = Tile(pos)
	local it = tile and tile:getItemById(id)
	if it then
		it:remove()
		return true
	end
	return false
end

local function closeLair()
	for _, p in ipairs(WALL_ITEMS) do
		placeItem(p, LAVA_WALL_ITEM)
	end
	removeItem(POS.chest, REWARD_CHEST)
	for _, p in ipairs(HOARDS) do
		removeItem(p, HOARD)
	end
end

local function openLair()
	for _, p in ipairs(WALL_ITEMS) do
		removeItem(p, LAVA_WALL_ITEM)
		p:sendMagicEffect(CONST_ME_FIREAREA)
	end
	placeItem(POS.chest, REWARD_CHEST)
	for _, p in ipairs(HOARDS) do
		placeItem(p, HOARD)
	end
end

local function lairOpen()
	local tile = Tile(WALL_ITEMS[1])
	return tile ~= nil and tile:getItemById(LAVA_WALL_ITEM) == nil
end

-- -----------------------------------------------------------------------------------------
-- NPCs, creatures
-- -----------------------------------------------------------------------------------------
local function placeNpc(key, pos)
	local cid = LIVE.npcs[key]
	if cid and Npc(cid) then
		return
	end
	local npc = Game.createNpc("Rascalio", pos, false, true)
	if npc then
		npc:setMasterPos(pos)
		LIVE.npcs[key] = npc:getId()
		log("Rascalio placed at %s (%s)", fmtPos(pos), key)
	else
		logger.warn("[Annual Events] {}", string.format("nimmersatt: could not place Rascalio at %s", fmtPos(pos)))
	end
end

local function removeNpc(key)
	local cid = LIVE.npcs[key]
	if cid and Npc(cid) then
		Npc(cid):remove()
	end
	LIVE.npcs[key] = nil
end

local function npcUp(key)
	local cid = LIVE.npcs[key]
	return cid ~= nil and Npc(cid) ~= nil
end

local function wallMonster()
	return LIVE.wall and Monster(LIVE.wall) or nil
end

local function aliveList(list)
	local out = {}
	for _, e in ipairs(list) do
		if Creature(e.cid) then
			out[#out + 1] = e
		end
	end
	return out
end

local function randomCaveTile(minFromLadder)
	if #CAVE_WALK == 0 then
		return nil
	end
	for _ = 1, 80 do
		local t = CAVE_WALK[math.random(#CAVE_WALK)]
		local pos = P(t[1], t[2], t[3])
		local tile = Tile(pos)
		if t[1] < LAIR_ROOM.x1 and pos:getDistance(POS.ladder) >= (minFromLadder or 4) and tile and tile:getCreatureCount() == 0 and not tile:hasFlag(TILESTATE_BLOCKSOLID) then
			return pos
		end
	end
	return nil
end

local function randomIslandTile()
	for _ = 1, 80 do
		local pos = P(math.random(ISLAND_BOX.x1, ISLAND_BOX.x2), math.random(ISLAND_BOX.y1, ISLAND_BOX.y2), 7)
		local tile = Tile(pos)
		local g = tile and tile:getGround()
		if g and g:getId() == 799 and tile:getItemCount() == 0 and tile:getCreatureCount() == 0 and pos:getDistance(POS.island) > 3 then
			return pos
		end
	end
	return nil
end

local function spawnBrides()
	LIVE.brides = aliveList(LIVE.brides)
	local have = {}
	for _, e in ipairs(LIVE.brides) do
		have[e.kind] = (have[e.kind] or 0) + 1
	end
	local made = 0
	for _, kind in ipairs(BRIDE_KINDS) do
		for _ = (have[kind.key] or 0) + 1, kind.count do
			local pos = randomCaveTile(5)
			local m = pos and Game.createMonster(kind.name, pos, false, true)
			if m then
				LIVE.brides[#LIVE.brides + 1] = { cid = m:getId(), kind = kind.key, next = systemTime() + math.random(0, BRIDE_EVERY_MS) }
				made = made + 1
			end
		end
	end
	return made
end

local function removeList(list)
	for _, e in ipairs(list) do
		local c = Creature(e.cid)
		if c then
			c:getPosition():sendMagicEffect(CONST_ME_POFF)
			c:remove()
		end
	end
end

local function spawnRabbits()
	LIVE.rabbits = aliveList(LIVE.rabbits)
	for _ = #LIVE.rabbits + 1, RABBITS do
		local pos = randomIslandTile()
		local m = pos and Game.createMonster("Silver Rabbit", pos, false, true)
		if m then
			LIVE.rabbits[#LIVE.rabbits + 1] = { cid = m:getId() }
		end
	end
end

local function spawnWall(w)
	local m = wallMonster()
	if m then
		return m
	end
	m = Game.createMonster("Lava Wall", POS.wall, false, true)
	if not m then
		logger.warn("[Annual Events] {}", string.format("nimmersatt: could not place the Lava Wall at %s", fmtPos(POS.wall)))
		return nil
	end
	if _G.GlobalBosses and not _G.GlobalBosses[m:getId()] then
		m:setReward(true)
	end
	m:registerEvent("NimmersattWallHealth")
	m:registerEvent("NimmersattWallDeath")
	local hp = math.max(1, math.min(WALL_HP, tonumber(w.wallHp) or WALL_HP))
	if hp < m:getHealth() then
		LIVE.allowHit = true
		m:addHealth(hp - m:getHealth())
		LIVE.allowHit = false
	end
	LIVE.wall = m:getId()
	LIVE.hits = {}
	log("the Lava Wall stands at %s (%d/%d)", fmtPos(POS.wall), m:getHealth(), m:getMaxHealth())
	return m
end

local function removeWall()
	local m = wallMonster()
	if m then
		m:remove()
	end
	LIVE.wall = nil
end

local function playersIn(box)
	local out = {}
	for _, p in ipairs(Game.getPlayers()) do
		if inBox(p:getPosition(), box) then
			out[#out + 1] = p
		end
	end
	return out
end

-- -----------------------------------------------------------------------------------------
-- Snowballs
-- -----------------------------------------------------------------------------------------
local function findSnowball(player)
	for slot = CONST_SLOT_FIRST, CONST_SLOT_LAST do
		local it = player:getSlotItem(slot)
		if it then
			if it:getId() == SNOWBALL and it:getActionId() == SNOWBALL_AID then
				return it
			end
			local c = it:isContainer() and Container(it:getUniqueId()) or nil
			if c then
				for _, sub in ipairs(c:getItems(true)) do
					if sub:getId() == SNOWBALL and sub:getActionId() == SNOWBALL_AID then
						return sub
					end
				end
			end
		end
	end
	return nil
end
N.findSnowball = findSnowball

local function dropSnowball(player, text)
	local it = findSnowball(player)
	LIVE.carry[player:getId()] = nil
	if it then
		it:remove()
		if text then
			player:sendTextMessage(MESSAGE_STATUS, text)
		end
		return true
	end
	return false
end

local function giveSnowball(player)
	local item = Game.createItem(SNOWBALL, 1)
	if not item then
		return false
	end
	item:setActionId(SNOWBALL_AID)
	if player:addItemEx(item) ~= RETURNVALUE_NOERROR then
		item:remove()
		return false
	end
	local pid = player:getId()
	local token = (LIVE.carry[pid] or 0) + 1
	LIVE.carry[pid] = token
	addEvent(function()
		local p = Player(pid)
		if p and LIVE.carry[pid] == token then
			if dropSnowball(p, MSG.melted) then
				log("%s's snowball melted", p:getName())
			end
		end
	end, SNOWBALL_LIFE_MS)
	return true
end

local function heistRunning()
	return EventsScheduler.isActive(ID) and getWorld().result == 0
end

local heap = Action()
function heap.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not heistRunning() then
		player:sendTextMessage(MESSAGE_FAILURE, MSG.frozen)
		return true
	end
	if findSnowball(player) then
		player:sendTextMessage(MESSAGE_FAILURE, MSG.oneOnly)
		log("%s: already carries a snowball", player:getName())
		return true
	end
	local now = systemTime()
	local last = LIVE.lastHeap[player:getId()] or 0
	if now - last < HEAP_COOLDOWN_MS then
		player:sendTextMessage(MESSAGE_FAILURE, MSG.tooSoon)
		return true
	end
	LIVE.lastHeap[player:getId()] = now
	if giveSnowball(player) then
		fromPosition:sendMagicEffect(CONST_ME_POFF)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.cool)
		log("%s picked a snowball at %s", player:getName(), fmtPos(fromPosition))
	end
	return true
end
heap:aid(HEAP_AID)
heap:register()

local function throwAt(player, item, wall)
	local from, to = player:getPosition(), wall:getPosition()
	if from.z ~= to.z or from:getDistance(to) > THROW_RANGE then
		player:sendTextMessage(MESSAGE_FAILURE, MSG.tooFar)
		log("%s: the wall is too far (%d)", player:getName(), from:getDistance(to))
		return true
	end
	if not from:isSightClear(to) then
		player:sendTextMessage(MESSAGE_FAILURE, MSG.noSight)
		return true
	end
	item:remove(1)
	LIVE.carry[player:getId()] = nil
	from:sendDistanceEffect(to, CONST_ANI_SNOWBALL)
	if GetPlayerStats and _G.GlobalBosses and _G.GlobalBosses[wall:getId()] then
		local stats = GetPlayerStats(wall:getId(), player:getGuid(), true)
		stats.playerId = player:getId()
		stats.active = true
	end
	local guid = player:getGuid()
	LIVE.hits[guid] = (LIVE.hits[guid] or 0) + 1
	LIVE.allowHit = true
	doTargetCombatHealth(player, wall, COMBAT_ICEDAMAGE, -SNOWBALL_DAMAGE, -SNOWBALL_DAMAGE, CONST_ME_ICEAREA)
	LIVE.allowHit = false
	local m = wallMonster()
	log("%s hit the Lava Wall (%d throws): %d/%d", player:getName(), LIVE.hits[guid], m and m:getHealth() or 0, m and m:getMaxHealth() or WALL_HP)
	return true
end

local snowball = Action()
function snowball.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local wall = wallMonster()
	local isWall = wall and target and type(target) == "userdata" and target.isCreature and target:isCreature() and target:getId() == wall:getId()
	if not isWall then
		-- the event snowball keeps the stock snowball behaviour for anything else (the Percht snowman)
		if target and type(target) == "userdata" and target.isItem and target:isItem() then
			return false
		end
		player:sendTextMessage(MESSAGE_FAILURE, MSG.notWall)
		return true
	end
	if not heistRunning() then
		return false
	end
	return throwAt(player, item, wall)
end
snowball:aid(SNOWBALL_AID)
snowball:register()

-- only snowballs hurt the wall
local wallHealth = CreatureEvent("NimmersattWallHealth")
function wallHealth.onHealthChange(creature, attacker, primaryDamage, primaryType, secondaryDamage, secondaryType, origin)
	if LIVE.allowHit then
		return primaryDamage, primaryType, secondaryDamage, secondaryType
	end
	return 0, primaryType, 0, secondaryType
end
wallHealth:register()

-- -----------------------------------------------------------------------------------------
-- Brides
-- -----------------------------------------------------------------------------------------
local function condCombat(effect, ctype, ms)
	local combat = Combat()
	combat:setParameter(COMBAT_PARAM_EFFECT, effect)
	combat:setParameter(COMBAT_PARAM_AGGRESSIVE, false)
	combat:setArea(createCombatArea(AREA_CIRCLE2X2))
	local c = Condition(ctype)
	c:setParameter(CONDITION_PARAM_TICKS, ms)
	combat:addCondition(c)
	return combat
end

local BRIDE_COMBAT = {
	green = condCombat(CONST_ME_SOUND_GREEN, CONDITION_FEARED, 2000),
	red = condCombat(CONST_ME_FIREAREA, CONDITION_DRUNK, 6000),
	blue = condCombat(CONST_ME_ICEAREA, CONDITION_ROOTED, 3000),
}

local function brideCast(e, m)
	local pos = m:getPosition()
	local targets = {}
	for _, c in ipairs(Game.getSpectators(pos, false, true, BRIDE_RADIUS, BRIDE_RADIUS, BRIDE_RADIUS, BRIDE_RADIUS)) do
		local p = c:getPosition()
		if p.z == pos.z then
			targets[#targets + 1] = c
		end
	end
	if #targets == 0 then
		return 0
	end
	BRIDE_COMBAT[e.kind]:execute(m, Variant(pos))
	if e.kind == "red" then
		for _, p in ipairs(targets) do
			if dropSnowball(p, MSG.burnt) then
				log("a red dragon bride burnt %s's snowball", p:getName())
			end
		end
	end
	LIVE.casts = (LIVE.casts or 0) + 1
	return #targets
end

local function bridesThink(force)
	local now = systemTime()
	local hit = 0
	for _, e in ipairs(LIVE.brides) do
		local m = Monster(e.cid)
		if m and (force or now >= e.next) then
			e.next = now + BRIDE_EVERY_MS
			hit = hit + brideCast(e, m)
		end
	end
	return hit
end

-- -----------------------------------------------------------------------------------------
-- Heist
-- -----------------------------------------------------------------------------------------
local function announce(w)
	Game.broadcastMessage(MSG.raid, MESSAGE_EVENT_ADVANCE)
	w.announcedAt = os.time()
	setWorld(w)
	log("raid message")
end

local function materialise(w, tries)
	placeNpc("island", POS.island)
	if not scanCave() then
		-- no cave in this process (no boot inside the window), or Game.loadMap still running on the dispatcher
		closeHole()
		removeNpc("carlin")
		local loaded = AnnualEvents.overlayLoaded(ID)
		log("cave map %s: the hole stays shut", loaded and "still loading" or "not in this process (no boot on an event day)")
		if loaded and (tries or 0) < 10 then
			addEvent(function()
				if EventsScheduler.isActive(ID) then
					materialise(getWorld(), (tries or 0) + 1)
				end
			end, 3000)
		end
		return
	end
	openHole()
	if w.result == 0 then
		placeNpc("carlin", POS.carlin)
		closeLair()
		spawnWall(w)
		local b = spawnBrides()
		spawnRabbits()
		log("heist: %d brides placed, %d alive, %d rabbits", b, #LIVE.brides, #aliveList(LIVE.rabbits))
	else
		removeNpc("carlin")
		removeWall()
		removeList(LIVE.brides)
		LIVE.brides = {}
		openLair()
	end
end

local function teardown()
	LIVE.gen = LIVE.gen + 1
	removeNpc("carlin")
	removeNpc("island")
	removeWall()
	removeList(LIVE.brides)
	removeList(LIVE.rabbits)
	LIVE.brides, LIVE.rabbits = {}, {}
	closeHole()
	closeLair()
	local n = 0
	for _, box in ipairs({ CAVE_BOX, ISLAND_BOX }) do
		for _, p in ipairs(playersIn(box)) do
			dropSnowball(p)
			p:teleportTo(POS.carlinArrival)
			n = n + 1
		end
	end
	POS.carlinArrival:sendMagicEffect(CONST_ME_TELEPORT)
	log("closed: hole shut, %d player(s) brought back to Carlin", n)
end

local function breach(w, why)
	if w.result ~= 0 then
		return false
	end
	w.result, w.breachedAt, w.wallHp = 1, os.time(), 0
	setWorld(w)
	Game.broadcastMessage(MSG.opened, MESSAGE_EVENT_ADVANCE)
	removeNpc("carlin")
	removeList(LIVE.brides)
	LIVE.brides = {}
	openLair()
	log("the Lava Wall fell (%s): the lair is open, the heist has ended", why or "?")
	return true
end
N.breach = breach

local wallDeath = CreatureEvent("NimmersattWallDeath")
function wallDeath.onDeath(creature, corpse, killer, mostDamageKiller)
	local list = {}
	for cid, d in pairs(creature:getDamageMap() or {}) do
		local p = Player(cid)
		list[#list + 1] = { name = p and p:getName() or tostring(cid), total = d.total or 0 }
	end
	table.sort(list, function(a, b)
		return a.total > b.total
	end)
	local top = {}
	for i = 1, math.min(3, #list) do
		top[#top + 1] = string.format("%s %d", list[i].name, list[i].total)
	end
	log("the Lava Wall died (%d contributor(s); top: %s)", #list, #top > 0 and table.concat(top, ", ") or "-")
	LIVE.wall = nil
	local pos = creature:getPosition()
	addEvent(function()
		removeItem(pos, WALL_CORPSE)
	end, 500)
	breach(getWorld(), "destroyed")
	return true
end
wallDeath:register()

local function tick(gen)
	if gen ~= LIVE.gen or not EventsScheduler.isActive(ID) then
		return
	end
	local ok, err = pcall(function()
		local w = getWorld()
		if not LIVE.built then
			return
		end
		if w.result == 0 then
			local m = wallMonster()
			if not m then
				spawnWall(w)
			else
				local hp = m:getHealth()
				if hp ~= w.wallHp and os.time() - (LIVE.savedAt or 0) >= SAVE_EVERY_S then
					w.wallHp, LIVE.savedAt = hp, os.time()
					setWorld(w)
				end
			end
			if os.time() - (tonumber(w.announcedAt) or 0) >= ANNOUNCE_S then
				announce(w)
			end
			bridesThink(false)
			LIVE.tickN = (LIVE.tickN or 0) + 1
			if LIVE.tickN % 60 == 0 then
				spawnBrides()
				spawnRabbits()
			end
		end
	end)
	if not ok then
		logger.warn("[Annual Events] {}", string.format("nimmersatt: tick failed: %s", tostring(err)))
	end
	addEvent(tick, TICK_MS, gen)
end

local function startTick()
	LIVE.gen = LIVE.gen + 1
	addEvent(tick, TICK_MS, LIVE.gen)
end

-- -----------------------------------------------------------------------------------------
-- Rascalio
-- -----------------------------------------------------------------------------------------
local function rascalioWhere(npc)
	return npc:getPosition().y >= 31620 and "carlin" or "island"
end

function N.rascalioOffer(npc, player)
	if staysOut(player) then
		return "Sorry, my boat is full.", false
	end
	if not EventsScheduler.isActive(ID) then
		return "I'm not going anywhere right now.", false
	end
	if rascalioWhere(npc) == "carlin" then
		if not player:isPremium() then
			return "Only premium adventurers may join the heist.", false
		end
		if getWorld().result ~= 0 then
			return "The heist is over, friend. Nimmersatt's lair has been opened already.", false
		end
		return "Nimmersatt is distracted! Shall I row you over to its lair on Banor's Eye? It's free - the hoard is the payment.", true
	end
	return "Had enough of the cold? Shall I row you back to the coast north of Carlin?", true
end

function N.rascalioTravel(npc, player)
	local where = rascalioWhere(npc)
	local text, to, label
	if where == "carlin" then
		if staysOut(player) or not heistRunning() then
			return "Not now."
		end
		text, to, label = "Off we go! Down the hole in the frozen lake, and mind the brides.", POS.islandArrival, "to the island"
	else
		text, to, label = "Back to the mainland it is.", POS.carlinArrival, "back to Carlin"
	end
	local pid = player:getId()
	addEvent(function()
		local p = Player(pid)
		if p then
			p:getPosition():sendMagicEffect(CONST_ME_POFF)
			p:teleportTo(to)
			to:sendMagicEffect(CONST_ME_WATERSPLASH)
			log("%s rowed %s", p:getName(), label)
		end
	end, 500)
	return text
end

-- -----------------------------------------------------------------------------------------
-- Login: stranded on the island or in the cave outside the event
-- -----------------------------------------------------------------------------------------
local login = CreatureEvent("NimmersattLogin")
function login.onLogin(player)
	local pos = player:getPosition()
	if (inBox(pos, ISLAND_BOX) or inBox(pos, CAVE_BOX)) and not EventsScheduler.isActive(ID) then
		player:teleportTo(POS.carlinArrival)
		log("%s logged in at %s outside the event: moved to %s", player:getName(), fmtPos(pos), fmtPos(POS.carlinArrival))
	elseif EventsScheduler.isActive(ID) and getWorld().result == 0 and not staysOut(player) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.raid)
	end
	return true
end
login:register()

-- -----------------------------------------------------------------------------------------
-- Calendar hooks
-- -----------------------------------------------------------------------------------------
AnnualEvents.register(ID, {
	-- the event map: loaded at a server start on a day the event is on, never removed (AnnualEvents overlay)
	overlay = {
		area = "nimmersatt",
		map = DIR .. "lair.otbm",
	},
	onStart = function(ctx)
		local w = freshWorld(ctx.occ)
		setWorld(w)
		log("started occurrence %s, ends %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs))
	end,
	onActive = function(ctx)
		local w = runningWorld()
		materialise(w)
		startTick()
		addEvent(function()
			local ww = getWorld()
			log("active (%s): %s, wall %d/%d, cave %s, hole %s", ctx.boot and "boot" or tostring(ctx.reason), ww.result == 0 and "heist" or "breached", tonumber(ww.wallHp) or 0, WALL_HP, LIVE.built and "built" or "missing", holeOpen() and "open" or "shut")
		end, 3000)
	end,
	onInactive = function()
		teardown()
	end,
	onEnd = function(ctx)
		local w = getWorld()
		teardown()
		log("ended: %s", w.result == 1 and "breached" or "the wall held")
	end,
})

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.nimmersatt = {
	runningWorld = runningWorld,
	wallMonster = wallMonster,
	findSnowball = findSnowball,
	LIVE = LIVE,
	fmtPos = fmtPos,
	aliveList = aliveList,
	npcUp = npcUp,
	holeOpen = holeOpen,
	lairOpen = lairOpen,
	POS = POS,
	ISLAND_BOX = ISLAND_BOX,
	caveWalk = function()
		return CAVE_WALK
	end,
	setWorld = setWorld,
	freshWorld = freshWorld,
	currentOcc = currentOcc,
	removeWall = removeWall,
	materialise = materialise,
	giveSnowball = giveSnowball,
	P = P,
	BRIDE_EVERY_MS = BRIDE_EVERY_MS,
	brideCast = brideCast,
}
