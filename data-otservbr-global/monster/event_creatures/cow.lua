-- Cow (Orcsoberfest): Orcsoberfest Island, spawned from the island overlay's
-- spawn file (data-otservbr-global/world/annual_events/orcsoberfest/island-monster.xml) only inside the window.
-- Cow: 700 hp, 400 exp, armor 28, mitigation 1.22, speed 95, flees at 15 hp, melee 0-60,
-- an earth smoke ball on herself 0-135, haste; earth and death 110 %, holy 90 %; Bestiary Mammal,
-- Medium, Rare, race 1856. Look 1253 from the client's staticdata (race 1856). Loot: meat 1-22
-- (uncommon), veal (semi-rare), meat hammer and milk churn (rare), cow bell (very rare).
-- DEFAULTS (not published): the loot chances inside the official rarity bands (uncommon 12 %, semi-rare
-- 2.5 %, rare 0.75 %, very rare 0.25 %), the smoke-ball radius (2) and the haste numbers.
local mType = Game.createMonsterType("Cow")
local monster = {}

monster.description = "a cow"
monster.experience = 400
monster.outfit = {
	lookType = 1253,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.raceId = 1856
monster.Bestiary = {
	class = "Mammal",
	race = BESTY_RACE_MAMMAL,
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
monster.corpse = 32088
monster.speed = 95
monster.manaCost = 0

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
	pushable = true,
	rewardBoss = false,
	illusionable = true,
	canPushItems = false,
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

monster.voices = {
	interval = 5000,
	chance = 10,
	{ text = "Moooo!", yell = false },
}

monster.loot = {
	{ name = "meat", chance = 12000, maxCount = 22 },
	{ id = 32009, chance = 2500 }, -- veal
	{ id = 32010, chance = 750 }, -- meat hammer
	{ id = 32011, chance = 750 }, -- milk churn
	{ id = 32012, chance = 250 }, -- cow bell
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -60 },
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_EARTHDAMAGE, minDamage = 0, maxDamage = -135, radius = 2, effect = CONST_ME_POFF, target = false },
}

monster.defenses = {
	defense = 28,
	armor = 28,
	mitigation = 1.22,
	{ name = "speed", interval = 2000, chance = 10, speedChange = 200, effect = CONST_ME_MAGIC_RED, target = false, duration = 4000 },
}

monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = 0 },
	{ type = COMBAT_ENERGYDAMAGE, percent = 0 },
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
	{ type = "paralyze", condition = false },
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
