-- Rise of Devovorga, spawned only by data-otservbr-global/scripts/annual_events/devovorga/devovorga.lua.
-- Anmothra (2024 revision): 7000 hp, 15000 exp, Bosstiary Nemesis race 646, speed 100, melee 100-170,
-- fire wave 100-250, great fireball 100-160, fire fields, heals 227-322; takes 0 % fire, 75 % energy, 90 % holy,
-- 110 % earth/death. Soul incarnation, Plains of Havoc portal (levels 20-40).
-- Look: RME creature list (Mateuzkl/RME-CLIENTID data/1098/creatures.xml); item looks mapped server -> client id
-- through TFS 1.4.2 items.otb.
-- OWN DEFAULTS (not published): attack chances/intervals, armor/defense, the corpse (11325, the 9.6 "slain incarnation";
-- not a container, so no loot: official lists a Talon).
local mType = Game.createMonsterType("Anmothra")
local monster = {}

monster.description = "Anmothra"
monster.experience = 15000
monster.outfit = {
	lookType = 363,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.bosstiary = {
	bossRaceId = 646,
	bossRace = RARITY_NEMESIS,
}

monster.health = 7000
monster.maxHealth = 7000
monster.race = "venom"
monster.corpse = 11325
monster.speed = 100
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
	level = 0,
	color = 0,
}

monster.voices = {
	interval = 5000,
	chance = 10,
	{ text = "Sanguis meus et anima mea in gratiam illorum quas diligo.", yell = false },
	{ text = "And death for those who do not see.", yell = false },
}

monster.loot = {
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = -100, maxDamage = -170 },
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_FIREDAMAGE, minDamage = -100, maxDamage = -250, length = 8, spread = 0, effect = CONST_ME_FIREAREA, target = false },
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_FIREDAMAGE, minDamage = -100, maxDamage = -160, range = 7, radius = 2, shootEffect = CONST_ANI_FIRE, effect = CONST_ME_FIREAREA, target = true },
	{ name = "firefield", interval = 2000, chance = 10, range = 7, radius = 2, shootEffect = CONST_ANI_FIRE, target = true },
}

monster.defenses = {
	defense = 30,
	armor = 30,
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_HEALING, minDamage = 227, maxDamage = 322, effect = CONST_ME_MAGIC_BLUE, target = false },
}

monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = 0 },
	{ type = COMBAT_ENERGYDAMAGE, percent = 25 },
	{ type = COMBAT_EARTHDAMAGE, percent = -10 },
	{ type = COMBAT_FIREDAMAGE, percent = 100 },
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
