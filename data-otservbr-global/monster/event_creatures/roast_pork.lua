-- Roast Pork (Orcsoberfest): Orcsoberfest Island, spawned from the island
-- overlay's spawn file only inside the window. Roast Pork: 420 hp, 280 exp, armor 28,
-- mitigation 1.22, speed 90, flees at 15 hp, melee 0-30, fire hit 35-70, fire beam 30-100; immune to
-- fire, earth and death 110 %; walks through fire; Bestiary Mammal, Medium, Rare, race 1855. Look 1256
-- from the client's staticdata (race 1855). Loot: meat 1-10 and ham 1-20 (uncommon), roasted meat 1-10
-- and beer tap (semi-rare), leberkassemmel (very rare).
-- DEFAULTS (not published): the loot chances inside the official rarity bands (as the Cow), the hit
-- range (5) and the beam length (5).
local mType = Game.createMonsterType("Roast Pork")
local monster = {}

monster.description = "a roast pork"
monster.experience = 280
monster.outfit = {
	lookType = 1256,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.raceId = 1855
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

monster.health = 420
monster.maxHealth = 420
monster.race = "blood"
monster.corpse = 32110
monster.speed = 90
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
	canWalkOnFire = true,
	canWalkOnPoison = false,
}

monster.light = {
	level = 0,
	color = 0,
}

monster.voices = {
	interval = 5000,
	chance = 10,
	{ text = "Oink!", yell = false },
}

monster.loot = {
	{ name = "meat", chance = 12000, maxCount = 10 },
	{ name = "ham", chance = 12000, maxCount = 20 },
	{ id = 24492, chance = 2500, maxCount = 10 }, -- roasted meat
	{ id = 32114, chance = 2500 }, -- beer tap
	{ id = 32068, chance = 250 }, -- leberkassemmel
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -30 },
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_FIREDAMAGE, minDamage = -35, maxDamage = -70, range = 5, shootEffect = CONST_ANI_FIRE, effect = CONST_ME_HITBYFIRE, target = true },
	{ name = "combat", interval = 2000, chance = 10, type = COMBAT_FIREDAMAGE, minDamage = -30, maxDamage = -100, length = 5, spread = 0, effect = CONST_ME_FIREAREA, target = false },
}

monster.defenses = {
	defense = 28,
	armor = 28,
	mitigation = 1.22,
}

monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = 0 },
	{ type = COMBAT_ENERGYDAMAGE, percent = 0 },
	{ type = COMBAT_EARTHDAMAGE, percent = -10 },
	{ type = COMBAT_FIREDAMAGE, percent = 100 },
	{ type = COMBAT_LIFEDRAIN, percent = 0 },
	{ type = COMBAT_MANADRAIN, percent = 0 },
	{ type = COMBAT_DROWNDAMAGE, percent = 0 },
	{ type = COMBAT_ICEDAMAGE, percent = 0 },
	{ type = COMBAT_HOLYDAMAGE, percent = 0 },
	{ type = COMBAT_DEATHDAMAGE, percent = -10 },
}

monster.immunities = {
	{ type = "paralyze", condition = false },
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
