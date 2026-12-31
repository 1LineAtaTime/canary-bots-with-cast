-- Orger (Orcsoberfest): the Orger family of Orcsoberfest Island's Feeding Grounds
-- (the official Orcsoberfest quest details: the Orgers inside the Feeding Grounds spawn the Vomit Puddles). No spawn
-- file yet: the Feeding Grounds cave is the last stage; until then only GMs place them.
-- Orger: 700 hp, 550 exp, armor 35, mitigation 1.22, speed 120, flees at 15 hp, melee only,
-- paralysis immune, senses invisible, not pushable, pushes objects; earth and death 110 %, energy 80 %, holy
-- 90 %; Bestiary Giant, Medium, Rare. Orger: melee 0-125. Race 1841, look 1255
-- (head 79, body 6, legs 94, feet 2, addons 0) from the client's staticdata. Loot: the official list.
-- DEFAULTS (not published): the loot chances inside the official rarity bands (as Roast Pork), the corpse
-- (32107, one of the four "dead orger" items), the bestiary numbers (as Roast Pork).
local mType = Game.createMonsterType("Orger")
local monster = {}

monster.description = "an orger"
monster.experience = 550
monster.outfit = {
	lookType = 1255,
	lookHead = 79,
	lookBody = 6,
	lookLegs = 94,
	lookFeet = 2,
	lookAddons = 0,
	lookMount = 0,
}

monster.raceId = 1841
monster.Bestiary = {
	class = "Giant",
	race = BESTY_RACE_GIANT,
	toKill = 500,
	FirstUnlock = 25,
	SecondUnlock = 250,
	CharmsPoints = 15,
	Stars = 2,
	Occurrence = 2,
	Locations = "Orcsoberfest Island.",
}

monster.health = 700
monster.maxHealth = 700
monster.race = "blood"
monster.corpse = 32107
monster.speed = 120
monster.manaCost = 0

-- the food for "Do not Feed the Porker" (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_porker.lua)
monster.events = {
	"OrcsoberfestOrgerThink",
	"OrcsoberfestOrgerDropClear",
}

monster.changeTarget = {
	interval = 4000,
	chance = 10,
}

monster.strategiesTarget = {
	nearest = 100,
}

monster.flags = {
	summonable = false,
	attackable = true,
	hostile = true,
	convinceable = false,
	pushable = false,
	rewardBoss = false,
	illusionable = false,
	canPushItems = true,
	canPushCreatures = false,
	staticAttackChance = 90,
	targetDistance = 1,
	runHealth = 15,
	healthHidden = false,
	isBlockable = false,
	canWalkOnEnergy = false,
	canWalkOnFire = false,
	canWalkOnPoison = false,
}

monster.light = {
	level = 0,
	color = 0,
}

monster.loot = {
	{ id = 3035, chance = 50000, maxCount = 3 }, -- platinum coin (common)
	{ id = 3305, chance = 12000 }, -- battle hammer (uncommon)
	{ id = 3337, chance = 12000 }, -- bone club (uncommon)
	{ id = 3430, chance = 12000 }, -- copper shield (uncommon)
	{ id = 3266, chance = 2500 }, -- battle axe (semi-rare)
	{ id = 3275, chance = 2500 }, -- double axe (semi-rare)
	{ id = 3289, chance = 2500 }, -- staff (semi-rare)
	{ id = 3292, chance = 2500 }, -- combat knife (semi-rare)
	{ id = 3304, chance = 2500 }, -- crowbar (semi-rare)
	{ id = 3426, chance = 2500 }, -- studded shield (semi-rare)
	{ id = 3441, chance = 2500 }, -- bone shield (semi-rare)
	{ id = 17859, chance = 2500 }, -- spiky club (semi-rare)
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -125 },
}

monster.defenses = {
	defense = 35,
	armor = 35,
	mitigation = 1.22,
}

monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = 0 },
	{ type = COMBAT_ENERGYDAMAGE, percent = 20 },
	{ type = COMBAT_EARTHDAMAGE, percent = -10 },
	{ type = COMBAT_FIREDAMAGE, percent = 0 },
	{ type = COMBAT_LIFEDRAIN, percent = 0 },
	{ type = COMBAT_MANADRAIN, percent = 0 },
	{ type = COMBAT_DROWNDAMAGE, percent = 0 },
	{ type = COMBAT_ICEDAMAGE, percent = 0 },
	{ type = COMBAT_HOLYDAMAGE, percent = 10 },
	{ type = COMBAT_DEATHDAMAGE, percent = -10 },
}

monster.immunities = {
	{ type = "paralyze", condition = true },
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
