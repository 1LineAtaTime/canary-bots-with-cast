--[[
	Winterlight Solstice: the Percht Queen quest.

	The monsters, items and Frosty already exist in the datapack; this adds the quest itself.
	Positions are the island overlay's (island.otbm).

	Everything only works while the island overlay is loaded in this process (boot inside the
	Winterlight window, see winterlight.lua); outside it the island's items are not on the map.

	Path on the island overlay:
	  z7 ramp 33800,31069 -> z8 ramp 33844,31029 -> z9 disguise teleport 33807,31090
	  -> lever room (lever 33790,31097,9, five stone tiles 33790,31098..31102)
	  -> bonfire room z8 (warm bonfire 33743,31061, vortex of nature 33745,31059)
	  -> stairs 33746,31062 -> throne room z9 (frozen queen 33758,31050, bonfire 33758,31074)

	Steps:
	  disguise   Soft Hammer (Barrel Filled with Hammers) on a Bonny Bunny -> Stunned Bunny ->
	             Frozen Carrot (may fail); Snowball on a Snowball (Snow Heaps give them) -> Large
	             Snowball; Frozen Carrot on it -> Animated Snowman (island only, 1 per 5 min, may
	             fail) -> Twig Arms. Broken Bell + Percht Horns drop from Perchts and Schiachs.
	             Use one of the three on another -> percht disguise (kept until you fight).
	  queen      up to 5 players, once per 20 h (BossLever). Warm Bonfire -> Percht-Warding Torch
	             (40 s). Vortex of Nature -> Leaf Golem. Near the east wall a Rush Wood appears for a
	             Leaf Golem: 5 Branches each. Torch on the Burn Out Bonfire -> Smoldering; 20
	             Branches -> Blazing + a Warm Fire, then it burns out again. Torch it, use it ->
	             Burning Man. Lure the Warm Fire north past the Percht Minions and the ice beams;
	             it explodes at the queen. 4 Warm Fires thaw her. North of the room without
	             burning = frozen and expelled; away from a fire too long = "You are cold."
	             Loot only for players who dealt elemental damage.
	  rewards    Percht Raider outfit on the first kill, addon 1 at 2 participations, addon 2 +
	             Raider in the Dark at 3. Participation counts once per Winterlight (the player
	             KV keeps the start of the Winterlight it was counted in, so it resets every
	             year). Frosty's sleighs read the same count.

	Tunable (TUNE below): the carrot chance (35 %),
	the snowman chance (70 %), Leaf Golem / Burning Man durations (60 s), when "cold" starts
	(120 s away from a fire) and its damage, the ice-beam interval/damage, how many minions,
	and the wording of the status lines.
]]

local KV_SCOPE = "winterlight-percht"

PerchtQueen = PerchtQueen or {}
local PQ = PerchtQueen

-- ---------------------------------------------------------------------------------------------
-- Map data (island.otbm)
-- ---------------------------------------------------------------------------------------------
local ISLAND = { from = Position(33740, 30980, 5), to = Position(33920, 31145, 9) }

local POS = {
	disguiseTeleport = Position(33807, 31090, 9),
	outside = Position(33809, 31090, 9), -- next to the disguise teleport (exit of the quest)
	lever = Position(33790, 31097, 9),
	leverRoomEntry = Position(33790, 31104, 9),
	leverRoomExitTp = Position(33790, 31106, 9),
	bonfireRoomEntry = Position(33744, 31063, 8),
	bonfireRoomExitTp = Position(33744, 31065, 8),
	warmBonfire = Position(33743, 31061, 8),
	torchSpot = Position(33744, 31061, 8),
	vortex = Position(33745, 31059, 8),
	queen = Position(33758, 31050, 9),
	arenaBonfire = Position(33758, 31074, 9),
	warmFireSpawn = Position(33758, 31072, 9),
	rushWood = Position(33769, 31062, 9),
	branchSpot = Position(33768, 31062, 9),
}
local LEVER_TILES = {}
for y = 31098, 31102 do
	LEVER_TILES[#LEVER_TILES + 1] = Position(33790, y, 9)
end
local ARENA = { from = Position(33746, 31049, 9), to = Position(33771, 31075, 9) }
local BONFIRE_ROOM = { from = Position(33742, 31058, 8), to = Position(33746, 31065, 8) }
local NORTH_MAX_Y = 31056 -- throne side of the room: burning men only
local MINION_SPAWNS = { Position(33754, 31054, 9), Position(33762, 31054, 9), Position(33758, 31056, 9) }

-- ---------------------------------------------------------------------------------------------
-- Items / looks
-- ---------------------------------------------------------------------------------------------
local ITEM = {
	snowHeap = 611,
	snowball = 2992,
	largeSnowball = 30219,
	frozenCarrot = 30193,
	softHammer = 30194,
	hammerBarrel = 30304,
	stunnedBunny = 30302,
	twigArms = 30337,
	brokenBell = 30185,
	perchtHorns = 30186,
	torch = 30214,
	branch = 30226,
	rushWood = 30224,
	vortex = 30223,
	warmBonfireA = 30250,
	warmBonfireB = 30251,
	-- ids from the client's appearances.dat (30252 has no light and is not usable; 30253/30254
	-- give light and are usable). items.xml had the three names shifted.
	burnOut = 30252,
	smoldering = 30253,
	blazing = 30254,
	frozenQueen = 30340,
	thawedQueen = 30341,
}

local LOOK = { leafGolem = 567, burningMan = 243, percht = 1161 }
local SUB = { leafGolem = 52210, burningMan = 52211, disguise = 52212 }

local TUNE = {
	carrotChance = 35,
	snowmanChance = 70,
	snowmanCooldown = 5 * 60,
	transformMs = 60 * 1000,
	disguiseLookMs = 60 * 60 * 1000,
	branchesPerFire = 20,
	branchesPerTree = 5,
	firesToThaw = 4,
	coldAfter = 120,
	coldEvery = 6,
	beamEvery = 3,
	maxMinions = 4,
	minionHit = 10, -- a minion next to a warm fire hits it for minionHit/2..minionHit a second (fire: 200 hp)
	warmFireReach = 2, -- tiles from the queen at which a Warm Fire explodes
}

PQ.POS, PQ.ITEM, PQ.TUNE, PQ.KV_SCOPE = POS, ITEM, TUNE, KV_SCOPE
PQ.ISLAND, PQ.ARENA, PQ.BONFIRE_ROOM = ISLAND, ARENA, BONFIRE_ROOM

-- ---------------------------------------------------------------------------------------------
-- Helpers
-- ---------------------------------------------------------------------------------------------
local function inBox(pos, box)
	return pos.x >= box.from.x and pos.x <= box.to.x and pos.y >= box.from.y and pos.y <= box.to.y and pos.z >= box.from.z and pos.z <= box.to.z
end

function PQ.islandLoaded()
	return EventsScheduler.isActive("winterlight") and AnnualEvents.overlayLoaded("winterlight")
end

local function onIsland(pos)
	return PQ.islandLoaded() and inBox(pos, ISLAND)
end

-- The start of the Winterlight that is running or still in its reward days, else 0: the
-- per-player keys (disguise, participation) hold it, so they reset every Winterlight.
local function occ()
	local event = EventsScheduler.getEvent("winterlight")
	local now = os.time()
	if event and event.startTime > 0 and event.startTime <= now and now <= math.max(event.endTime, event.rewardUntil) then
		return event.startTime
	end
	return 0
end
PQ.occ = occ

local function pkv(player)
	return player:kv():scoped(KV_SCOPE)
end

function PQ.hasDisguise(player)
	local o = occ()
	return o ~= 0 and pkv(player):get("disguise") == o
end

function PQ.years(player)
	return pkv(player):get("years") or 0
end

local function hasLook(player, sub)
	return player:getCondition(CONDITION_OUTFIT, CONDITIONID_COMBAT, sub) ~= nil
end

local function transform(player, sub, look, ms)
	for _, s in pairs(SUB) do
		player:removeCondition(CONDITION_OUTFIT, CONDITIONID_COMBAT, s)
	end
	local c = Condition(CONDITION_OUTFIT, CONDITIONID_COMBAT, sub)
	c:setTicks(ms)
	c:setOutfit({ lookType = look })
	player:addCondition(c)
end

local function topItem(pos, id)
	local tile = Tile(pos)
	return tile and tile:getItemById(id) or nil
end

local function log(fmt, ...)
	logger.info("[PERCHT] " .. string.format(fmt, ...))
end
PQ.log = log

-- ---------------------------------------------------------------------------------------------
-- Disguise ingredients: snow heap, snowballs, hammer, bunny, carrot, snowman
-- ---------------------------------------------------------------------------------------------
local snowHeap = Action()
function snowHeap.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	player:addItem(ITEM.snowball, 1)
	fromPosition:sendMagicEffect(CONST_ME_POFF)
	return true
end
snowHeap:id(ITEM.snowHeap)
snowHeap:register()

local snowball = Action()
function snowball.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.isItem or not target:isItem() or target:getId() ~= ITEM.snowball then
		return false
	end
	if toPosition.x == CONTAINER_POSITION then
		player:sendTextMessage(MESSAGE_FAILURE, "Put the other snowball on the ground first.")
		return true
	end
	if target == item and item:getCount() < 2 then
		return false
	end
	local pos = Position(toPosition)
	target:remove(1)
	if target ~= item then
		item:remove(1)
	end
	local big = Game.createItem(ITEM.largeSnowball, 1, pos)
	pos:sendMagicEffect(CONST_ME_ICEAREA)
	return big ~= nil
end
snowball:id(ITEM.snowball)
snowball:register()

local hammerBarrel = Action()
function hammerBarrel.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if player:getItemCount(ITEM.softHammer) > 0 then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You already have a soft hammer.")
		return true
	end
	player:addItem(ITEM.softHammer, 1)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You take a soft hammer out of the barrel.")
	return true
end
hammerBarrel:id(ITEM.hammerBarrel)
hammerBarrel:register()

local function wakeBunny(pos)
	local stunned = topItem(pos, ITEM.stunnedBunny)
	if stunned then
		stunned:remove()
		pos:sendMagicEffect(CONST_ME_POFF)
	end
end

local softHammer = Action()
function softHammer.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.isCreature or not target:isCreature() then
		return false
	end
	if not target:isMonster() or target:getName():lower() ~= "bonny bunny" then
		player:sendTextMessage(MESSAGE_FAILURE, "Nothing happens.")
		return true
	end
	local pos = target:getPosition()
	target:remove() -- the island spawn loop brings a new bunny after its spawn time
	local stunned = Game.createItem(ITEM.stunnedBunny, 1, pos)
	pos:sendMagicEffect(CONST_ME_STUN)
	if stunned then
		addEvent(wakeBunny, 20000, pos)
	end
	return true
end
softHammer:id(ITEM.softHammer)
softHammer:register()

local stunnedBunny = Action()
function stunnedBunny.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local pos = item:getPosition()
	item:remove()
	pos:sendMagicEffect(CONST_ME_POFF)
	if math.random(100) <= TUNE.carrotChance then
		Game.createItem(ITEM.frozenCarrot, 1, pos)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "As soon as you reach out for the stunned rabbit it comes to its senses and flees. It seems to have left something!")
	else
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "As soon as you reach out for the stunned rabbit it comes to its senses and flees.")
	end
	return true
end
stunnedBunny:id(ITEM.stunnedBunny)
stunnedBunny:register()

local frozenCarrot = Action()
function frozenCarrot.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.isItem or not target:isItem() or target:getId() ~= ITEM.largeSnowball then
		return false
	end
	local spot = toPosition.x == CONTAINER_POSITION and player:getPosition() or Position(toPosition)
	if not onIsland(spot) then
		player:sendTextMessage(MESSAGE_FAILURE, "Nothing happens.")
		return true
	end
	local kv = pkv(player)
	local last = kv:get("snowman") or 0
	if os.time() - last < TUNE.snowmanCooldown then
		player:sendTextMessage(MESSAGE_FAILURE, "You're still exhausted from building your previous snowman.")
		return true
	end
	kv:set("snowman", os.time())
	item:remove(1)
	target:remove(1)
	if math.random(100) > TUNE.snowmanChance then
		player:say("A gust of wind blows your snowman away. Unlucky!", TALKTYPE_MONSTER_SAY)
		spot:sendMagicEffect(CONST_ME_ICETORNADO)
		return true
	end
	local snowman = Game.createMonster("Animated Snowman", spot, true, true)
	spot:sendMagicEffect(CONST_ME_ICEAREA)
	log("%s built an animated snowman at %s (%s)", player:getName(), spot:toString(), snowman and "ok" or "spawn failed")
	return true
end
frozenCarrot:id(ITEM.frozenCarrot)
frozenCarrot:register()

-- Percht disguise: use one remains item on another, with all three in the inventory
local REMAINS = { ITEM.twigArms, ITEM.brokenBell, ITEM.perchtHorns }
local isRemains = { [ITEM.twigArms] = true, [ITEM.brokenBell] = true, [ITEM.perchtHorns] = true }

local disguise = Action()
function disguise.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.isItem or not target:isItem() or not isRemains[target:getId()] or target:getId() == item:getId() then
		return false
	end
	if PQ.hasDisguise(player) then
		player:sendTextMessage(MESSAGE_FAILURE, "You are already disguised as a percht.")
		return true
	end
	for _, id in ipairs(REMAINS) do
		if player:getItemCount(id) < 1 then
			player:sendTextMessage(MESSAGE_FAILURE, "Nothing happens.")
			return true
		end
	end
	if occ() == 0 then
		player:sendTextMessage(MESSAGE_FAILURE, "Nothing happens.")
		return true
	end
	for _, id in ipairs(REMAINS) do
		player:removeItem(id, 1)
	end
	pkv(player):set("disguise", occ())
	transform(player, SUB.disguise, LOOK.percht, TUNE.disguiseLookMs)
	player:getPosition():sendMagicEffect(CONST_ME_MAGIC_GREEN)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You managed to create a convincing disguise by combining various remains from the percht.")
	log("%s made a percht disguise (occ %d)", player:getName(), occ())
	return true
end
disguise:id(ITEM.twigArms, ITEM.brokenBell, ITEM.perchtHorns)
disguise:register()

-- ---------------------------------------------------------------------------------------------
-- Teleports: the disguise gate (scripted), and the two exits (pointed at the outside)
-- ---------------------------------------------------------------------------------------------
local function setTeleport(pos, dest)
	local tile = Tile(pos)
	local tp = tile and tile:getItemById(1949)
	if tp and tp:isTeleport() then
		tp:setDestination(dest)
		return true
	end
	return false
end

-- called by winterlight.lua once the island overlay is in place
function PQ.onIslandLoaded()
	if not PQ.islandLoaded() then
		return
	end
	-- the mappers left these at 0,0,0 or at junk coordinates (one points into the base map)
	local a = setTeleport(POS.disguiseTeleport, Position(0, 0, 0)) -- scripted below
	local b = setTeleport(POS.leverRoomExitTp, POS.outside)
	local c = setTeleport(POS.bonfireRoomExitTp, POS.outside)
	PQ.resetArena()
	log("island quest ready (disguise gate %s, lever-room exit %s, bonfire-room exit %s)", tostring(a), tostring(b), tostring(c))
end

local gate = MoveEvent()
function gate.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not PQ.islandLoaded() then
		return true
	end
	if PQ.hasDisguise(player) or player:getGroup():getId() >= GROUP_TYPE_GOD then
		player:teleportTo(POS.leverRoomEntry)
		POS.leverRoomEntry:sendMagicEffect(CONST_ME_TELEPORT)
		return true
	end
	local back = (fromPosition and fromPosition ~= position and fromPosition.x ~= 0) and fromPosition or POS.outside
	player:teleportTo(back, true)
	back:sendMagicEffect(CONST_ME_POFF)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "Only a percht may pass. You need a convincing disguise.")
	return true
end
gate:position(POS.disguiseTeleport)
gate:register()

-- ---------------------------------------------------------------------------------------------
-- Bonfire room: torch and leaf golem
-- ---------------------------------------------------------------------------------------------
local warmBonfire = Action()
function warmBonfire.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not inBox(item:getPosition(), BONFIRE_ROOM) then
		return false
	end
	if topItem(POS.torchSpot, ITEM.torch) then
		player:sendTextMessage(MESSAGE_FAILURE, "There is already a torch in front of the bonfire.")
		return true
	end
	local torch = Game.createItem(ITEM.torch, 1, POS.torchSpot)
	if torch then
		torch:decay()
		POS.torchSpot:sendMagicEffect(CONST_ME_HITBYFIRE)
	end
	return true
end
warmBonfire:id(ITEM.warmBonfireA, ITEM.warmBonfireB)
warmBonfire:register()

local vortex = MoveEvent()
function vortex.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end
	transform(player, SUB.leafGolem, LOOK.leafGolem, TUNE.transformMs)
	position:sendMagicEffect(CONST_ME_PLANTATTACK)
	return true
end
vortex:type("stepin")
vortex:id(ITEM.vortex)
vortex:register()

-- ---------------------------------------------------------------------------------------------
-- Throne room state
-- ---------------------------------------------------------------------------------------------
PQ.fight = PQ.fight or nil

local function bossZone()
	return Zone("boss." .. toKey("the percht queen"))
end

local function clearItems(box, ids)
	for x = box.from.x, box.to.x do
		for y = box.from.y, box.to.y do
			for z = box.from.z, box.to.z do
				local tile = Tile(Position(x, y, z))
				if tile then
					for _, id in ipairs(ids) do
						local it = tile:getItemById(id)
						while it do
							it:remove()
							it = tile:getItemById(id)
						end
					end
				end
			end
		end
	end
end

local function setArenaBonfire(id)
	local tile = Tile(POS.arenaBonfire)
	if not tile then
		return nil
	end
	for _, old in ipairs({ ITEM.warmBonfireB, ITEM.warmBonfireA, ITEM.burnOut, ITEM.smoldering, ITEM.blazing }) do
		local it = tile:getItemById(old)
		if it then
			if old ~= id then
				it:transform(id)
			end
			return tile:getItemById(id)
		end
	end
	return Game.createItem(id, 1, POS.arenaBonfire)
end

-- back to the map's own state (no fight running)
function PQ.resetArena()
	if PQ.fight and PQ.fight.tick then
		stopEvent(PQ.fight.tick)
	end
	PQ.fight = nil
	if not PQ.islandLoaded() then
		return
	end
	clearItems(ARENA, { ITEM.branch, ITEM.torch, ITEM.rushWood })
	clearItems(BONFIRE_ROOM, { ITEM.torch, ITEM.branch })
	setArenaBonfire(ITEM.warmBonfireB)
	if not topItem(POS.queen, ITEM.frozenQueen) then
		local tile = Tile(POS.queen)
		local creature = tile and tile:getTopCreature()
		if not (creature and creature:isMonster()) then
			Game.createItem(ITEM.frozenQueen, 1, POS.queen)
		end
	end
end

local function aliveList(list)
	local out = {}
	for _, cid in ipairs(list) do
		local c = Creature(cid)
		if c then
			out[#out + 1] = c
		end
	end
	return out
end

local function spawnWarmFire()
	local f = PQ.fight
	local fire = Game.createMonster("Warm Fire", POS.warmFireSpawn, true, true)
	if fire then
		f.fires[#f.fires + 1] = fire:getId()
	end
	local alive = aliveList(f.minions)
	for i = 1, #MINION_SPAWNS do
		if #alive >= TUNE.maxMinions then
			break
		end
		local m = Game.createMonster("Percht Minion", MINION_SPAWNS[i], true, true)
		if m then
			alive[#alive + 1] = m
			f.minions[#f.minions + 1] = m:getId()
		end
	end
	bossZone():sendTextMessage(MESSAGE_EVENT_ADVANCE, "A warm fire springs from the blazing bonfire!")
	log("warm fire %d spawned (minions %d)", f.thaw + 1, #alive)
end

-- ---------------------------------------------------------------------------------------------
-- Throne room: torch / branches / bonfire / rush wood
-- ---------------------------------------------------------------------------------------------
local torch = Action()
function torch.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.isItem or not target:isItem() then
		return false
	end
	if target:getId() ~= ITEM.burnOut then
		return false
	end
	target:transform(ITEM.smoldering)
	toPosition:sendMagicEffect(CONST_ME_FIREAREA)
	return true
end
torch:id(ITEM.torch)
torch:register()

local branch = Action()
function branch.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.isItem or not target:isItem() then
		return false
	end
	local id = target:getId()
	if id == ITEM.burnOut then
		player:sendTextMessage(MESSAGE_FAILURE, "You have to light the bonfire first.")
		return true
	end
	if id ~= ITEM.smoldering then
		return false
	end
	local f = PQ.fight
	if not f then
		return false
	end
	item:remove(1)
	f.branches = f.branches + 1
	toPosition:sendMagicEffect(CONST_ME_HITBYFIRE)
	if f.branches < TUNE.branchesPerFire then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("The bonfire grows (%d/%d branches).", f.branches, TUNE.branchesPerFire))
		return true
	end
	f.branches = 0
	target:transform(ITEM.blazing)
	toPosition:sendMagicEffect(CONST_ME_FIREAREA)
	spawnWarmFire()
	-- then it stops burning: it has to be lit again
	addEvent(function()
		if PQ.fight == f then
			setArenaBonfire(ITEM.burnOut)
		end
	end, 3000)
	return true
end
branch:id(ITEM.branch)
branch:register()

-- using a lit bonfire sets you on fire
local litBonfire = Action()
function litBonfire.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not PQ.fight then
		return false
	end
	transform(player, SUB.burningMan, LOOK.burningMan, TUNE.transformMs)
	player:getPosition():sendMagicEffect(CONST_ME_HITBYFIRE)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You are burning! The cold of the queen cannot touch you for a while.")
	return true
end
litBonfire:id(ITEM.smoldering, ITEM.blazing)
litBonfire:register()

local rushWood = Action()
function rushWood.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local f = PQ.fight
	if not f then
		return false
	end
	if topItem(POS.branchSpot, ITEM.branch) then
		player:sendTextMessage(MESSAGE_FAILURE, "Pick up the branch first.")
		return true
	end
	Game.createItem(ITEM.branch, 1, POS.branchSpot)
	POS.branchSpot:sendMagicEffect(CONST_ME_GREEN_RINGS)
	f.treeUses = f.treeUses + 1
	if f.treeUses >= TUNE.branchesPerTree then
		f.treeUses = 0
		item:remove()
		POS.rushWood:sendMagicEffect(CONST_ME_POFF)
	end
	return true
end
rushWood:id(ITEM.rushWood)
rushWood:register()

-- ---------------------------------------------------------------------------------------------
-- Throne room tick: rush wood, cold, north freeze, ice beams, minions, warm fires
-- ---------------------------------------------------------------------------------------------
local ELEMENTAL = {
	[COMBAT_FIREDAMAGE] = true,
	[COMBAT_ICEDAMAGE] = true,
	[COMBAT_ENERGYDAMAGE] = true,
	[COMBAT_EARTHDAMAGE] = true,
	[COMBAT_HOLYDAMAGE] = true,
	[COMBAT_DEATHDAMAGE] = true,
}

local function expel(player, why)
	local pos = player:getPosition()
	pos:sendMagicEffect(CONST_ME_ICETORNADO)
	player:teleportTo(POS.outside)
	POS.outside:sendMagicEffect(CONST_ME_ICEAREA)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, why)
	log("%s expelled: %s", player:getName(), why)
end

local function nearLitFire(pos)
	local tile = Tile(POS.arenaBonfire)
	local lit = tile and (tile:getItemById(ITEM.smoldering) or tile:getItemById(ITEM.blazing))
	if lit and pos.z == POS.arenaBonfire.z and pos:getDistance(POS.arenaBonfire) <= 2 then
		return true
	end
	return pos.z == POS.warmBonfire.z and inBox(pos, BONFIRE_ROOM)
end

local function iceBeam(f)
	local x = math.random(ARENA.from.x + 4, ARENA.to.x - 5)
	for y = NORTH_MAX_Y - 4, ARENA.to.y - 2 do
		local p = Position(x, y, 9)
		local tile = Tile(p)
		if tile then
			p:sendMagicEffect(CONST_ME_ICEATTACK)
			for _, c in ipairs(tile:getCreatures() or {}) do
				if c:isPlayer() then
					c:addHealth(-math.random(30, 70), COMBAT_ICEDAMAGE)
				elseif c:isMonster() and c:getName():lower() == "warm fire" then
					c:addHealth(-math.random(40, 70), COMBAT_ICEDAMAGE)
				end
			end
		end
	end
end

local function thaw(f, queen)
	f.thaw = f.thaw + 1
	if f.thaw >= TUNE.firesToThaw then
		f.thawed = true
		if queen then
			queen:setOutfit({ lookTypeEx = ITEM.thawedQueen })
		end
		POS.queen:sendMagicEffect(CONST_ME_FIREAREA)
		bossZone():sendTextMessage(MESSAGE_EVENT_ADVANCE, "The Percht Queen is no longer frozen! Defeat her!")
	else
		bossZone():sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("The warm fire explodes. The ice around the Percht Queen melts (%d/%d).", f.thaw, TUNE.firesToThaw))
	end
	log("thaw %d/%d", f.thaw, TUNE.firesToThaw)
end

local function tick(f)
	if PQ.fight ~= f then
		return
	end
	f.ticks = f.ticks + 1
	local zone = bossZone()
	zone:refresh()
	-- bot players never take part: the bot engine's ambient roam can place one in here, so move it
	-- out quietly (one log line per bot per fight) and do not let it keep the fight alive
	local players = {}
	for _, player in ipairs(zone:getPlayers() or {}) do
		if player.isBotPlayer and player:isBotPlayer() then
			player:teleportTo(POS.outside)
			f.botsOut = f.botsOut or {}
			if not f.botsOut[player:getName()] then
				f.botsOut[player:getName()] = true
				log("bot %s moved out of the throne room", player:getName())
			end
		else
			players[#players + 1] = player
		end
	end
	if #players == 0 then
		log("throne room empty: reset")
		zone:removeMonsters()
		PQ.resetArena()
		return
	end
	local now = os.time()
	local queen = Creature(f.queen)

	for _, player in ipairs(players) do
		local pid = player:getId()
		local pos = player:getPosition()
		local burning = hasLook(player, SUB.burningMan)
		if burning or nearLitFire(pos) then
			f.warmAt[pid] = now
		end
		if pos.z == 9 and inBox(pos, ARENA) then
			if pos.y <= NORTH_MAX_Y and not burning and not f.thawed and player:getGroup():getId() < GROUP_TYPE_GOD then
				expel(player, "The icy breath of the Percht Queen freezes you solid! You are thrown out of her throne room.")
				goto continue
			end
			local warm = f.warmAt[pid] or f.startedAt
			if not f.thawed and now - warm >= TUNE.coldAfter and (now - (f.coldMsgAt[pid] or 0)) >= TUNE.coldEvery then
				f.coldMsgAt[pid] = now
				player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You are cold.")
				player:addHealth(-math.max(1, math.floor(player:getMaxHealth() * 0.05)), COMBAT_ICEDAMAGE)
				pos:sendMagicEffect(CONST_ME_ICEAREA)
			end
			-- a leaf golem near the east wall makes the rush wood grow
			if hasLook(player, SUB.leafGolem) and pos:getDistance(POS.rushWood) <= 2 and not topItem(POS.rushWood, ITEM.rushWood) then
				Game.createItem(ITEM.rushWood, 1, POS.rushWood)
				POS.rushWood:sendMagicEffect(CONST_ME_PLANTATTACK)
				f.treeUses = 0
			end
		end
		::continue::
	end

	if f.ticks % TUNE.beamEvery == 0 then
		iceBeam(f)
	end

	local fires = aliveList(f.fires)
	f.fires = {}
	for _, fire in ipairs(fires) do
		local fp = fire:getPosition()
		if fp.z == POS.queen.z and fp:getDistance(POS.queen) <= TUNE.warmFireReach then
			for dx = -1, 1 do
				for dy = -1, 1 do
					Position(fp.x + dx, fp.y + dy, fp.z):sendMagicEffect(CONST_ME_FIREAREA)
				end
			end
			fire:remove()
			thaw(f, queen)
		else
			f.fires[#f.fires + 1] = fire:getId()
		end
	end

	local minions = aliveList(f.minions)
	f.minions = {}
	local fire = Creature(f.fires[1] or 0)
	for _, m in ipairs(minions) do
		f.minions[#f.minions + 1] = m:getId()
		if fire then
			local mp, fp = m:getPosition(), fire:getPosition()
			if mp:getDistance(fp) <= 1 then
				fire:addHealth(-math.random(math.max(1, math.floor(TUNE.minionHit / 2)), TUNE.minionHit), COMBAT_PHYSICALDAMAGE)
				fp:sendMagicEffect(CONST_ME_DRAWBLOOD)
			elseif f.ticks % 2 == 0 then
				local path = m:getPathTo(fp, 0, 0, true, true, 25)
				if path then
					m:startAutoWalk(path)
				end
			end
		end
	end

	f.tick = addEvent(tick, 1000, f)
end

-- Lever (BossLever) creates the fight through this
function PQ.startFight()
	if not PQ.islandLoaded() then
		return false
	end
	PQ.resetArena()
	local qi = topItem(POS.queen, ITEM.frozenQueen)
	if qi then
		qi:remove()
	end
	local queen = Game.createMonster("The Percht Queen", POS.queen, false, true)
	if not queen then
		log("could not create The Percht Queen at %s", POS.queen:toString())
		PQ.resetArena()
		return false
	end
	queen:registerEvent("BossLeverOnDeath")
	queen:registerEvent("PerchtQueenFrozen")
	queen:registerEvent("PerchtQueenDeath")
	queen:setOutfit({ lookTypeEx = ITEM.frozenQueen })
	setArenaBonfire(ITEM.burnOut)
	PQ.fight = {
		queen = queen:getId(),
		startedAt = os.time(),
		ticks = 0,
		branches = 0,
		treeUses = 0,
		thaw = 0,
		thawed = false,
		fires = {},
		minions = {},
		warmAt = {},
		coldMsgAt = {},
		elemental = {},
	}
	-- the disguise is spent by fighting (without a fight the disguise is kept)
	for _, p in ipairs(LEVER_TILES) do
		local tile = Tile(p)
		local c = tile and tile:getTopCreature()
		local player = c and c:getPlayer()
		if player then
			pkv(player):remove("disguise")
			player:removeCondition(CONDITION_OUTFIT, CONDITIONID_COMBAT, SUB.disguise)
			PQ.fight.warmAt[player:getId()] = os.time()
		end
	end
	PQ.fight.tick = addEvent(tick, 1000, PQ.fight)
	log("fight started")
	return true
end

-- frozen = untouchable; remember who dealt elemental damage (loot rule)
local frozen = CreatureEvent("PerchtQueenFrozen")
function frozen.onHealthChange(creature, attacker, primaryDamage, primaryType, secondaryDamage, secondaryType, origin)
	local f = PQ.fight
	if primaryType == COMBAT_HEALING then
		return primaryDamage, primaryType, secondaryDamage, secondaryType
	end
	if not f or not f.thawed then
		creature:getPosition():sendMagicEffect(CONST_ME_BLOCKHIT)
		return 0, primaryType, 0, secondaryType
	end
	local player = attacker and attacker:getPlayer()
	if not player then
		local master = attacker and attacker:getMaster()
		player = master and master:getPlayer()
	end
	if player and ((ELEMENTAL[primaryType] and primaryDamage ~= 0) or (ELEMENTAL[secondaryType] and secondaryDamage ~= 0)) then
		f.elemental[player:getGuid()] = true
	end
	return primaryDamage, primaryType, secondaryDamage, secondaryType
end
frozen:register()

-- reward_chest.lua asks this before a participant gets a reward container
BossRewardFilter = BossRewardFilter or {}
BossRewardFilter["the percht queen"] = function(boss, guid)
	local f = PQ.fight
	return f ~= nil and f.elemental[guid] == true
end

-- ---------------------------------------------------------------------------------------------
-- Rewards: participation once per occurrence (resets every Winterlight)
-- ---------------------------------------------------------------------------------------------
local OUTFIT = { male = 1161, female = 1162 }

function PQ.grantParticipation(player)
	local kv = pkv(player)
	local counted = false
	local o = occ()
	if o ~= 0 and kv:get("participation") ~= o then
		kv:set("participation", o)
		kv:set("years", (kv:get("years") or 0) + 1)
		counted = true
	end
	local years = kv:get("years") or 0
	-- granted stage kept in KV (player:hasOutfit is always true for gamemasters)
	local stage = kv:get("outfit") or 0
	local msgs = {}
	if years >= 1 and stage < 1 then
		player:addOutfit(OUTFIT.male)
		player:addOutfit(OUTFIT.female)
		stage = 1
		msgs[#msgs + 1] = "the Percht Raider outfit"
	end
	if years >= 2 and stage < 2 then
		player:addOutfitAddon(OUTFIT.male, 1)
		player:addOutfitAddon(OUTFIT.female, 1)
		stage = 2
		msgs[#msgs + 1] = "the first Percht Raider addon"
	end
	if years >= 3 and stage < 3 then
		player:addOutfitAddon(OUTFIT.male, 2)
		player:addOutfitAddon(OUTFIT.female, 2)
		player:addAchievement("Raider in the Dark")
		stage = 3
		msgs[#msgs + 1] = "the second Percht Raider addon"
	end
	kv:set("outfit", stage)
	if #msgs > 0 then
		player:getPosition():sendMagicEffect(CONST_ME_GIFT_WRAPS)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You received " .. table.concat(msgs, " and ") .. ".")
	end
	log("%s participation %s (years %d)%s", player:getName(), counted and "counted" or "already counted this occurrence", years, #msgs > 0 and (": " .. table.concat(msgs, ", ")) or "")
	return counted, years
end

local queenDeath = CreatureEvent("PerchtQueenDeath")
function queenDeath.onDeath(creature, corpse, killer, mostDamageKiller, lastHitUnjustified, mostDamageUnjustified)
	local seen = {}
	local function reward(player)
		if player and not seen[player:getId()] then
			seen[player:getId()] = true
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The Percht Queen has been defeated, rejoice in the majesty of light and let its renewed grace heal your body and soul!")
			PQ.grantParticipation(player)
		end
	end
	local zone = bossZone()
	zone:refresh()
	for _, player in ipairs(zone:getPlayers() or {}) do
		reward(player)
	end
	for cid, _ in pairs(creature:getDamageMap() or {}) do
		local p = Player(cid)
		if p then
			reward(p)
		end
	end
	local f = PQ.fight
	if f then
		for _, m in ipairs(aliveList(f.minions)) do
			m:remove()
		end
		for _, w in ipairs(aliveList(f.fires)) do
			w:remove()
		end
	end
	return true
end
queenDeath:register()

-- ---------------------------------------------------------------------------------------------
-- Lever
-- ---------------------------------------------------------------------------------------------
local playerPositions = {}
for _, p in ipairs(LEVER_TILES) do
	playerPositions[#playerPositions + 1] = { pos = p, teleport = POS.bonfireRoomEntry, effect = CONST_ME_TELEPORT }
end

local lever = BossLever({
	boss = {
		name = "The Percht Queen",
		position = POS.queen,
		createFunction = function()
			return PQ.startFight()
		end,
	},
	timeToFightAgain = 20 * 60 * 60,
	timeToDefeat = 30 * 60,
	playerPositions = playerPositions,
	specPos = { from = Position(33742, 31048, 8), to = Position(33771, 31076, 9) },
	exit = POS.outside,
	onUseExtra = function(player)
		if not PQ.islandLoaded() then
			return false
		end
		if not PQ.hasDisguise(player) and player:getGroup():getId() < GROUP_TYPE_GOD then
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The perchts see through you: you need a percht disguise.")
			player:getPosition():sendMagicEffect(CONST_ME_POFF)
			return false
		end
		return true
	end,
})
lever:position(POS.lever)
lever:register()
