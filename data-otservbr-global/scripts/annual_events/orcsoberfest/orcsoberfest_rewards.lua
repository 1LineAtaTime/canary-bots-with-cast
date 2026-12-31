-- Orcsoberfest: the Rolling Barrel mounts, the Orcsoberfest Garb outfit and addons with the Traditional
-- Set, and the three achievements.
-- Uses the Orcsoberfest table of orcsoberfest.lua at run time.
--
-- Official behaviour:
--   * Blue/Green/Red Rolling Barrel, Beer Tap (32114), Decorative Blue/Red/Green Sheet (32103 / 32104 /
--     32105): use a Beer Tap on a Super Cask while having a decorative sheet in the inventory (the
--     backpack); the sheet's colour gives the mount; one tap per mount; with more than one kind of sheet,
--     the first one in the inventory is used. Message: "It's tapped! You now own your very own blue rolling
--     barrel! Have fun - it's an Orger tradition". Beer taps drop from Roast Pork; the sheets from
--     Bellicose Orgers.
--   * "Do a Barrel Roll!" (497): on the first Rolling Barrel; only one achievement for the three.
--   * Orcsoberfest Garb, Traditional Set, "Traditionalist" (496): defeating King Chuck for the first time
--     in an edition gives the next Traditional Set piece (Lederhosen, Traditional Shirt, Neckerchief, Stein,
--     Gamsbart Hat, Leather Shoes); the 2nd, 4th and 6th edition also give the outfit (1251/1252), the first
--     and the second addon; both addons -> Traditionalist. The piece comes when the Orger Treasure appears
--     (the end of the feast), straight into the backpack.
--   * "Orcsoberfest Welcome" (499, secret): winning every game - Whack the Orc 1x, the Great Food Race 1x,
--     Smash Nails 3x, a Bass, the Eating Contest 1x (ties count), sweeping Orger vomit 1x, Do not Feed the
--     Porker 1x - and defeating The Great Schnitzel and King Chuck.
--
-- Hooks for the other files: Orcsoberfest.welcomeMark(player, key) (keys below) and
-- Orcsoberfest.feastReward(player) (once per edition, the King Chuck feast calls it at the Orger Treasure).
--
-- Own defaults: the refusal lines (no sheet, mount already owned); "Smash Nails 3x" = one full Hammerschlagen
-- round of 3 beams; a Food Race win = your own wagon reached the finish line; both sexes' outfits are given.
local ID = "orcsoberfest"
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local TAP = 32114
local CASKS = { 31929, 32007 }
-- sheet -> { mount id, colour }
local SHEETS = {
	[32103] = { 156, "blue" },
	[32104] = { 157, "red" },
	[32105] = { 158, "green" },
}
local OUTFIT_MALE, OUTFIT_FEMALE = 1251, 1252
-- edition n -> the Traditional Set piece, and what else
local EDITIONS = {
	{ item = 32097 }, -- lederhosen
	{ item = 32099, outfit = true }, -- traditional shirt + the outfit
	{ item = 32101 }, -- traditional neckerchief
	{ item = 32102, addon = 1 }, -- traditional stein + addon 1
	{ item = 32100 }, -- traditional gamsbart hat
	{ item = 32098, addon = 2 }, -- traditional leather shoes + addon 2 (+ Traditionalist)
}
-- Orcsoberfest Welcome: key -> label
local WELCOME = {
	{ "whack", "Whack the Orc" },
	{ "race", "The Great Food Race" },
	{ "nails", "Smash Nails (3x)" },
	{ "bass", "a Bass" },
	{ "sausage", "the Eating Contest" },
	{ "vomit", "sweeping Orger vomit" },
	{ "porker", "Do not Feed the Porker" },
	{ "schnitzel", "The Great Schnitzel" },
	{ "chuck", "King Chuck" },
}
O.WELCOME = WELCOME

local function kv(player)
	return player:kv():scoped(ID):scoped("rewards")
end

-- -----------------------------------------------------------------------------------------
-- Orcsoberfest Welcome
-- -----------------------------------------------------------------------------------------
local function welcomeMissing(player)
	local k = kv(player):scoped("welcome")
	local missing = {}
	for _, w in ipairs(WELCOME) do
		if not k:get(w[1]) then
			missing[#missing + 1] = w[1]
		end
	end
	return missing
end

function O.welcomeMark(player, key)
	local k = kv(player):scoped("welcome")
	if not k:get(key) then
		k:set(key, os.time())
		log("welcome: %s did %s", player:getName(), key)
	end
	if player:hasAchievement("Orcsoberfest Welcome") then
		return
	end
	local missing = welcomeMissing(player)
	if #missing == 0 then
		player:addAchievement("Orcsoberfest Welcome")
		log("welcome: %s earned Orcsoberfest Welcome", player:getName())
	end
end

-- -----------------------------------------------------------------------------------------
-- The Rolling Barrels: a beer tap used on a super cask with a decorative sheet in the inventory
-- -----------------------------------------------------------------------------------------
-- the first sheet in the inventory: the equipment slots in order, each container depth-first
local function firstSheet(player)
	local function scan(container)
		for _, it in ipairs(container:getItems(false)) do
			if SHEETS[it:getId()] then
				return it
			end
			local c = it:isContainer() and Container(it:getUniqueId()) or nil
			if c then
				local found = scan(c)
				if found then
					return found
				end
			end
		end
		return nil
	end
	for slot = CONST_SLOT_FIRST, CONST_SLOT_LAST do
		local it = player:getSlotItem(slot)
		if it then
			if SHEETS[it:getId()] then
				return it
			end
			local c = it:isContainer() and Container(it:getUniqueId()) or nil
			if c then
				local found = scan(c)
				if found then
					return found
				end
			end
		end
	end
	return nil
end

local tap = Action()

function tap.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or type(target) ~= "userdata" or not target.isItem or not target:isItem() then
		return false
	end
	local isCask = false
	for _, id in ipairs(CASKS) do
		if target:getId() == id then
			isCask = true
		end
	end
	if not isCask then
		return false
	end
	local sheet = firstSheet(player)
	if not sheet then
		player:sendTextMessage(MESSAGE_FAILURE, "You need a decorative sheet to decorate the barrel for the tapping ceremony.")
		log("barrel: %s tapped a cask without a sheet", player:getName())
		return true
	end
	local m = SHEETS[sheet:getId()]
	if player:hasMount(m[1]) then
		player:sendTextMessage(MESSAGE_FAILURE, string.format("You already own a %s rolling barrel.", m[2]))
		log("barrel: %s already owns the %s rolling barrel", player:getName(), m[2])
		return true
	end
	sheet:remove(1)
	item:remove(1)
	player:addMount(m[1])
	toPosition:sendMagicEffect(CONST_ME_FIREWORK_YELLOW)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("It's tapped! You now own your very own %s rolling barrel! Have fun - it's an Orger tradition", m[2]))
	if not player:hasAchievement("Do a Barrel Roll!") then
		player:addAchievement("Do a Barrel Roll!")
	end
	log("barrel: %s tapped the %s rolling barrel (mount %d)", player:getName(), m[2], m[1])
	return true
end

tap:id(TAP)
tap:register()

-- -----------------------------------------------------------------------------------------
-- The feast reward: once per edition (occurrence), the next Traditional Set piece and the garb
-- -----------------------------------------------------------------------------------------
function O.feastReward(player)
	if not AnnualEvents.claim(player, ID, "feast") then
		log("garb: %s already got this edition's piece", player:getName())
		return false
	end
	local k = kv(player)
	local n = (tonumber(k:get("editions")) or 0) + 1
	k:set("editions", n)
	local e = EDITIONS[n]
	if not e then
		log("garb: %s edition %d: the set is complete", player:getName(), n)
		return true
	end
	player:addItem(e.item, 1)
	local name = ItemType(e.item):getName()
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("For your %s Orcsoberfest feast you receive %s %s.", n == 1 and "first" or n == 2 and "second" or n == 3 and "third" or (n .. "th"), ItemType(e.item):getArticle(), name))
	local extra = ""
	if e.outfit then
		player:addOutfit(OUTFIT_MALE)
		player:addOutfit(OUTFIT_FEMALE)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You may now wear the Orcsoberfest Garb.")
		extra = " + outfit"
	elseif e.addon then
		player:addOutfitAddon(OUTFIT_MALE, e.addon)
		player:addOutfitAddon(OUTFIT_FEMALE, e.addon)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You receive the %s addon of the Orcsoberfest Garb.", e.addon == 1 and "first" or "second"))
		extra = " + addon " .. e.addon
		if e.addon == 2 and not player:hasAchievement("Traditionalist") then
			player:addAchievement("Traditionalist")
			extra = extra .. " + Traditionalist"
		end
	end
	log("garb: %s edition %d: %s%s", player:getName(), n, name, extra)
	return true
end

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.orcsoberfest = AnnualEvents.internals.orcsoberfest or {}
AnnualEvents.internals.orcsoberfest.rewards = {
	SHEETS = SHEETS,
	OUTFIT_MALE = OUTFIT_MALE,
	OUTFIT_FEMALE = OUTFIT_FEMALE,
	WELCOME = WELCOME,
	kv = kv,
	welcomeMissing = welcomeMissing,
}
