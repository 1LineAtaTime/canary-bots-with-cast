-- Spring into Life (Apr 16 -> Apr 23): coloured eggs, the Dragon Hatchling experience bonus and
-- the hidden-nest hunt in the cities. Partial: the dragon nests that hatch Dragon Hatchlings in
-- the dragon lairs, and the coloured eggs some food shopkeepers sell, are left out (the official data
-- lists neither the nest positions nor which shopkeepers and prices).
--
-- Official behaviour (Spring into Life, the official Spring into Life quest details, "Hidden Nest",
-- "Surprise Nest", "Coloured Egg (Red)"):
--   * Dragon Hatchlings yield 25 % more experience during the event.
--   * Chickens, Rabbits and Silver Rabbits semi-rarely drop Coloured Eggs.
--   * 70 Hidden Nests (14750), 5 in each of 14 towns (coordinates in the Spoiler): each can be
--     used once a year and gives a Surprise Nest (14759). Canary already opens Surprise Nests
--     (data/scripts/actions/items/surprise_bags.lua: eggs, candy, chocolate, hydra/phoenix egg,
--     surprise bags), so only the hidden nests are new.
--
-- Canary before this: the items only (no hidden nest on the map, no drops, no bonus).
--
-- Deviations: the official data gives no rate for "semi-rare"; the egg drop is 2.5 %, inside the official
-- semi-rare band (1-5 %). The hidden nests are created at their tiles during the window and
-- removed after it; a GM `/event start` places them live (no boot needed).
--
-- State: the player's KV `spring_into_life`/`nests` = { occ, found } (found: a 70-character
-- string, "1" = that nest used in this occurrence).
-- GM: /event info|start|stop spring_into_life; test action `/event nestsreset spring_into_life`
local function eventLog(fmt, ...)
	logger.info("[Annual Events] {}", string.format(fmt, ...))
end

local function eventWarn(fmt, ...)
	logger.warn("[Annual Events] {}", string.format(fmt, ...))
end

local ID = "spring_into_life"

local HIDDEN_NEST = 14750
local SURPRISE_NEST = 14759
local NEST_AID = 42068 -- marks our hidden nests: usable, never movable
local EGG_CHANCE = 2500 -- of 100000
local EGGS = { 6541, 6542, 6543, 6544, 6545 }
local EGG_DROPPERS = { ["chicken"] = true, ["rabbit"] = true, ["silver rabbit"] = true }
local HATCHLING = "dragon hatchling"
local HATCHLING_BONUS_PCT = 25

-- the official Spring into Life quest details, Nest hunt: 5 per town
local NESTS = {
	{ 32732, 31639, 7, "Ab'Dendriel: Temple" },
	{ 32703, 31700, 7, "Ab'Dendriel: Garden" },
	{ 32623, 31629, 7, "Ab'Dendriel: Swamp" },
	{ 32603, 31670, 7, "Ab'Dendriel: Citizenship portal" },
	{ 32694, 31584, 7, "Ab'Dendriel: Fruit store" },
	{ 33059, 32837, 5, "Ankrahmun: South-western tower" },
	{ 33147, 32866, 4, "Ankrahmun: Serpentine Tower" },
	{ 33065, 32889, 7, "Ankrahmun: Furniture store" },
	{ 33103, 32840, 3, "Ankrahmun: Thanah II" },
	{ 33170, 32814, 3, "Ankrahmun: Paladin/knight guild" },
	{ 33210, 32453, 1, "Darashia: Temple" },
	{ 33226, 32423, 7, "Darashia: Shops" },
	{ 33229, 32395, 7, "Darashia: Palace" },
	{ 33229, 32478, 7, "Darashia: Tavern" },
	{ 33202, 32395, 7, "Darashia: Wasp Tower" },
	{ 33188, 31857, 7, "Edron: Central Circle" },
	{ 33240, 31876, 7, "Edron: Sky Lane" },
	{ 33219, 31925, 7, "Edron: South" },
	{ 33271, 31806, 6, "Edron: Telas house" },
	{ 33298, 31750, 7, "Edron: Stonehome bushes" },
	{ 32317, 32844, 5, "Liberty Bay: Storage shed" },
	{ 32298, 32877, 3, "Liberty Bay: Lighthouse" },
	{ 32384, 32802, 7, "Liberty Bay: Near fortress mountain" },
	{ 32260, 32893, 7, "Liberty Bay: Southern coast" },
	{ 32330, 32755, 6, "Liberty Bay: Behind Eleonore's Castle" },
	{ 32364, 32180, 4, "Thais: North gate tower" },
	{ 32375, 32205, 7, "Thais: Park" },
	{ 32293, 32247, 7, "Thais: Sorcerer's avenue" },
	{ 32428, 32268, 5, "Thais: Southeastern tower" },
	{ 32310, 32265, 7, "Thais: Sorcerer guild (outside)" },
	{ 32552, 32777, 7, "Port Hope: Small western island" },
	{ 32582, 32741, 4, "Port Hope: Northwest lookout" },
	{ 32678, 32763, 7, "Port Hope: Middle island" },
	{ 32611, 32772, 7, "Port Hope: River coast" },
	{ 32537, 32813, 7, "Port Hope: South-west island" },
	{ 32893, 32013, 7, "Venore: Ruined ship" },
	{ 32975, 32039, 7, "Venore: Fruit store" },
	{ 32944, 32080, 7, "Venore: Main depot" },
	{ 32916, 32066, 11, "Venore: Wrestling arena" },
	{ 32902, 32119, 5, "Venore: Armor store" },
	{ 32296, 31776, 7, "Carlin: Carlin chess board" },
	{ 32303, 31814, 6, "Carlin: Druid guild" },
	{ 32320, 31751, 0, "Carlin: Castle tower" },
	{ 32392, 31806, 7, "Carlin: East Lane 1a" },
	{ 32333, 31844, 7, "Carlin: Suntower" },
	{ 32809, 31185, 8, "Yalahar: Game hall" },
	{ 32749, 31192, 7, "Yalahar: Western fountain" },
	{ 32739, 31187, 7, "Yalahar: Arena quarter ramp" },
	{ 32825, 31269, 6, "Yalahar: Docks" },
	{ 32786, 31225, 6, "Yalahar: Explorer society building" },
	{ 32578, 31984, 9, "Kazordoon: Main gate wagons" },
	{ 32648, 31911, 3, "Kazordoon: Royal kitchen" },
	{ 32636, 31926, 4, "Kazordoon: Halls of Sorcery library" },
	{ 32630, 31914, 2, "Kazordoon: Farms" },
	{ 32629, 31889, 8, "Kazordoon: The forge" },
	{ 32256, 31081, 6, "Svargrond: Paladin Guild" },
	{ 32199, 31159, 7, "Svargrond: Behind Mead Hall" },
	{ 32245, 31191, 7, "Svargrond: West of Buddel" },
	{ 32324, 31103, 7, "Svargrond: West of Boat" },
	{ 32221, 31097, 7, "Svargrond: Arena" },
	{ 32194, 32469, 7, "Fibula: Simon's Wharf" },
	{ 32135, 32430, 7, "Fibula: Western Beach" },
	{ 32199, 32359, 7, "Fibula: East of Fibula Clanhall" },
	{ 32211, 32411, 7, "Fibula: Eastern Beach" },
	{ 32161, 32383, 7, "Fibula: North of Fibula Village Bar" },
	{ 33314, 31950, 7, "Cormaya: North from Cormaya Flats" },
	{ 33267, 32040, 7, "Cormaya: Next to swimming hole" },
	{ 33328, 32026, 7, "Cormaya: West of dwarf mines under a tree here" },
	{ 33359, 32026, 7, "Cormaya: East of dwarf mines here" },
	{ 33359, 31974, 7, "Cormaya: Under a tree here" },
}

SPRING_STATE = SPRING_STATE or { placed = {}, stats = { nests = 0, eggs = 0 } }
local S = SPRING_STATE

local function log(fmt, ...)
	eventLog("spring_into_life: " .. fmt, ...)
end

local function posOf(n)
	return Position(n[1], n[2], n[3])
end

local function nestIndexAt(pos)
	for i, n in ipairs(NESTS) do
		if n[1] == pos.x and n[2] == pos.y and n[3] == pos.z then
			return i
		end
	end
	return nil
end

local function placeNests()
	local placed, missing = 0, {}
	for i, n in ipairs(NESTS) do
		local tile = Tile(posOf(n))
		local item = tile and tile:getItemById(HIDDEN_NEST)
		if not item and tile then
			item = Game.createItem(HIDDEN_NEST, 1, posOf(n))
		end
		if item then
			item:setActionId(NEST_AID)
			placed = placed + 1
		else
			missing[#missing + 1] = string.format("%d(%s)", i, n[4])
		end
	end
	log("%d/%d hidden nests placed%s", placed, #NESTS, #missing > 0 and (", no tile: " .. table.concat(missing, " ")) or "")
end

local function removeNests()
	local removed = 0
	for _, n in ipairs(NESTS) do
		local tile = Tile(posOf(n))
		local item = tile and tile:getItemById(HIDDEN_NEST)
		if item and item:getActionId() == NEST_AID then
			item:remove()
			removed = removed + 1
		end
	end
	log("%d hidden nests removed", removed)
end

local function occ()
	local w = AnnualEvents.window(ID)
	return w and w.occ or 0
end

local function foundOf(player)
	local rec = player:kv():scoped(ID):get("nests")
	local o = occ()
	if type(rec) ~= "table" or rec.occ ~= o or type(rec.found) ~= "string" or #rec.found ~= #NESTS then
		return o, string.rep("0", #NESTS)
	end
	return o, rec.found
end

-- -----------------------------------------------------------------------------------------
-- Hidden nest: once per nest per occurrence -> a surprise nest
-- -----------------------------------------------------------------------------------------
local function useNest(player, item)
	if not EventsScheduler.isActive(ID) then
		return false
	end
	local i = nestIndexAt(item:getPosition())
	if not i then
		return false
	end
	local o, found = foundOf(player)
	if found:sub(i, i) == "1" then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You have already searched this nest.")
		log("nest %d '%s' already searched by %s", i, NESTS[i][4], player:getName())
		return true
	end
	player:addItem(SURPRISE_NEST, 1, true)
	found = found:sub(1, i - 1) .. "1" .. found:sub(i + 1)
	player:kv():scoped(ID):set("nests", { occ = o, found = found })
	local _, count = found:gsub("1", "")
	S.stats.nests = S.stats.nests + 1
	item:getPosition():sendMagicEffect(CONST_ME_GIFT_WRAPS)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You found a surprise nest! (%d of %d hidden nests this spring)", count, #NESTS))
	log("nest %d '%s' used by %s (%d/%d)", i, NESTS[i][4], player:getName(), count, #NESTS)
	return true
end

local nest = Action()

function nest.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if item:getActionId() ~= NEST_AID then
		return false
	end
	return useNest(player, item)
end

nest:aid(NEST_AID)
nest:register()

-- A nest is created on top of the tile's down items, but some nest tiles carry a decoration
-- the server keeps above them (Thais Park: grass 6218, an always-on-top item). The client's
-- "use" picks that decoration, so a click on the tile never reaches the nest. One position
-- action per nest tile hands any use on the tile to the nest lying there.
local function nestOnTile(pos)
	local tile = Tile(pos)
	local item = tile and tile:getItemById(HIDDEN_NEST)
	if item and item:getActionId() == NEST_AID then
		return item
	end
	return nil
end

for _, n in ipairs(NESTS) do
	local tileUse = Action()
	function tileUse.onUse(player, item, fromPosition, target, toPosition, isHotkey)
		local found = nestOnTile(item:getPosition())
		if not found then
			return false
		end
		return useNest(player, found)
	end
	tileUse:position(posOf(n))
	tileUse:register()
end

local noMove = EventCallback("AnnualSpringNestNoMove")

function noMove.playerOnMoveItem(player, item, count, fromPosition, toPosition, fromCylinder, toCylinder)
	if item:getId() == HIDDEN_NEST and item:getActionId() == NEST_AID then
		player:sendCancelMessage(RETURNVALUE_NOTMOVABLE)
		return false
	end
	return true
end

noMove:register()

-- -----------------------------------------------------------------------------------------
-- Coloured eggs and the hatchling bonus
-- -----------------------------------------------------------------------------------------
local drop = EventCallback("AnnualSpringEggDrop")

function drop.monsterOnDropLoot(monster, corpse)
	if not monster or not corpse or not EGG_DROPPERS[monster:getName():lower()] then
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
	if math.random(1, 100000) <= EGG_CHANCE then
		corpse:addItem(EGGS[math.random(#EGGS)], 1)
		S.stats.eggs = S.stats.eggs + 1
	end
end

drop:register()

local exp = EventCallback("AnnualSpringHatchlingExp")

function exp.playerOnGainExperience(player, target, gained, rawExp)
	if target and not target:isPlayer() and target:getName():lower() == HATCHLING and EventsScheduler.isActive(ID) then
		return math.floor(gained * (100 + HATCHLING_BONUS_PCT) / 100)
	end
	return gained
end

exp:register()

-- -----------------------------------------------------------------------------------------
-- Calendar hooks
-- -----------------------------------------------------------------------------------------
AnnualEvents.register(ID, {
	onStart = function(ctx)
		Game.broadcastMessage("Spring into Life! Hidden nests wait in every town, rabbits and chickens carry coloured eggs, and dragon hatchlings give 25% more experience.", MESSAGE_EVENT_ADVANCE)
		log("started occurrence %s, ends %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs))
	end,
	onActive = function()
		placeNests()
	end,
	onInactive = function()
		removeNests()
	end,
	onEnd = function()
		log("ended: %d nests used, %d eggs dropped this process", S.stats.nests, S.stats.eggs)
	end,
})

-- -----------------------------------------------------------------------------------------
-- /event (lib/command.lua): info, areas, test actions
-- -----------------------------------------------------------------------------------------

-- read by the GM test actions
AnnualEvents.internals.spring_into_life = {
	posOf = posOf,
	occ = occ,
	foundOf = foundOf,
	ID = ID,
	HIDDEN_NEST = HIDDEN_NEST,
	NEST_AID = NEST_AID,
	NESTS = NESTS,
	S = S,
}
