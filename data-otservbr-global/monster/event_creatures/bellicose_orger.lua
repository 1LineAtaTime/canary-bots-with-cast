-- Bellicose Orger (Orcsoberfest): the Orger family of Orcsoberfest Island's Feeding Grounds
-- (the official Orcsoberfest quest details: the Orgers inside the Feeding Grounds spawn the Vomit Puddles). No spawn
-- file yet: the Feeding Grounds cave is the last stage; until then only GMs place them.
-- Bellicose Orger: 700 hp, 500 exp, armor 35, mitigation 1.22, speed 126, flees at 15 hp, melee only,
-- paralysis immune, senses invisible, not pushable, pushes objects; earth and death 110 %, energy 80 %, holy
-- 90 %; Bestiary Giant, Medium, Rare. Bellicose Orger: melee 0-170. Race 1858, look 1255
-- (head 79, body 6, legs 94, feet 2, addons 2) from the client's staticdata. Loot: the official list.
-- DEFAULTS (not published): the loot chances inside the official rarity bands (as Roast Pork), the corpse
-- (32109, one of the four "dead orger" items), the bestiary numbers (as Roast Pork).
local mType = Game.createMonsterType("Bellicose Orger")
local monster = {}

monster.description = "a bellicose orger"
monster.experience = 500
monster.outfit = {
	lookType = 1255,
	lookHead = 79,
	lookBody = 6,
	lookLegs = 94,
	lookFeet = 2,
	lookAddons = 2,
	lookMount = 0,
}

monster.raceId = 1858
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
monster.corpse = 32109
monster.speed = 126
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
	{ id = 32104, chance = 250 }, -- decorative red sheet (very rare)
	{ id = 32105, chance = 250 }, -- decorative green sheet (very rare)
	{ id = 32103, chance = 250 }, -- decorative blue sheet (very rare)
	{ id = 3035, chance = 50000 }, -- platinum coin (common)
	{ id = 3355, chance = 12000 }, -- leather helmet (uncommon)
	{ id = 3559, chance = 12000 }, -- leather legs (uncommon)
	{ id = 3051, chance = 2500 }, -- energy ring (semi-rare)
	{ id = 3383, chance = 2500 }, -- dark armor (semi-rare)
	{ id = 3421, chance = 2500 }, -- dark shield (semi-rare)
	{ id = 3565, chance = 2500 }, -- cape (semi-rare)
	{ id = 7454, chance = 2500 }, -- glorious axe (semi-rare)
	{ id = 21169, chance = 2500 }, -- metal spats (semi-rare)
	{ id = 3266, chance = 1000 }, -- battle axe (rare)
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -170 },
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
