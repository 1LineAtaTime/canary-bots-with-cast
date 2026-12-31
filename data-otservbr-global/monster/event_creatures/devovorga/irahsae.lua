-- Rise of Devovorga, spawned only by data-otservbr-global/scripts/annual_events/devovorga/devovorga.lua.
-- Irahsae (2024 revision): 35000 hp, 25000 exp, Bosstiary Nemesis race 650, light 180/4, melee 0-600,
-- musical notes (0-100, slows), smoke wave 0-100, death strike 0-300, energy bomb (3x3 energy fields), very frequent
-- self-healing; takes 0 % fire, 80 % ice, 120 % death. Fury incarnation, Drefia portal (levels 40-80).
-- Look: RME creature list (Mateuzkl/RME-CLIENTID data/1098/creatures.xml); item looks mapped server -> client id
-- through TFS 1.4.2 items.otb.
-- OWN DEFAULTS (not published): attack chances/intervals, the heal amount (400-600), armor/defense, the corpse (11325).
local mType = Game.createMonsterType("Irahsae")
local monster = {}

monster.description = "Irahsae"
monster.experience = 25000
monster.outfit = {
	lookType = 359,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.bosstiary = {
	bossRaceId = 650,
	bossRace = RARITY_NEMESIS,
}

monster.health = 35000
monster.maxHealth = 35000
monster.race = "blood"
monster.corpse = 11325
monster.speed = 230
monster.manaCost = 0

monster.changeTarget = {
	interval = 4000,
	chance = 10,
}

monster.strategiesTarget = {
	nearest = 70,
	health = 10,
	damage = 10,
	random = 10,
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
	canPushCreatures = true,
	staticAttackChance = 90,
	targetDistance = 1,
	runHealth = 0,
	healthHidden = false,
	isBlockable = false,
	canWalkOnEnergy = true,
	canWalkOnFire = true,
	canWalkOnPoison = true,
}

monster.light = {
	level = 4,
	color = 180,
}

monster.voices = {
	interval = 5000,
	chance = 10,
}

monster.loot = {
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -600 },
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_PHYSICALDAMAGE, minDamage = 0, maxDamage = -100, range = 7, shootEffect = CONST_ANI_SMALLHOLY, effect = CONST_ME_SOUND_PURPLE, target = true },
	{ name = "speed", interval = 2000, chance = 12, speedChange = -500, range = 7, effect = CONST_ME_SOUND_PURPLE, target = true, duration = 8000 },
	{ name = "combat", interval = 2000, chance = 12, type = COMBAT_PHYSICALDAMAGE, minDamage = 0, maxDamage = -100, length = 5, spread = 3, effect = CONST_ME_POFF, target = false },
	{ name = "combat", interval = 2000, chance = 12, type = COMBAT_DEATHDAMAGE, minDamage = 0, maxDamage = -300, range = 7, shootEffect = CONST_ANI_SUDDENDEATH, effect = CONST_ME_MORTAREA, target = true },
	{ name = "energyfield", interval = 2000, chance = 10, range = 7, radius = 1, shootEffect = CONST_ANI_ENERGY, target = true },
}

monster.defenses = {
	defense = 30,
	armor = 30,
	{ name = "combat", interval = 1000, chance = 25, type = COMBAT_HEALING, minDamage = 400, maxDamage = 600, effect = CONST_ME_MAGIC_BLUE, target = false },
}

monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = 0 },
	{ type = COMBAT_ENERGYDAMAGE, percent = 0 },
	{ type = COMBAT_EARTHDAMAGE, percent = 0 },
	{ type = COMBAT_FIREDAMAGE, percent = 100 },
	{ type = COMBAT_LIFEDRAIN, percent = 0 },
	{ type = COMBAT_MANADRAIN, percent = 0 },
	{ type = COMBAT_DROWNDAMAGE, percent = 0 },
	{ type = COMBAT_ICEDAMAGE, percent = 20 },
	{ type = COMBAT_HOLYDAMAGE, percent = 0 },
	{ type = COMBAT_DEATHDAMAGE, percent = -20 },
}

monster.immunities = {
	{ type = "paralyze", condition = true },
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
