-- Ghost Rat (A Pirate's Death to Me): Ghost Rat: looks like a Rat, no experience,
-- makes you drunk, runs very fast, does not see invisible players, "Use a Ghost Duster on them"; the lowest deck. They
-- run away from players (the official quest details). data-otservbr-global/scripts/annual_events/pirates_death/pirates_death.lua makes them gnaw the floor.
-- OWN DEFAULT: speed 300; only the ghost duster removes them (not attackable).
local mType = Game.createMonsterType("Ghost Rat")
local monster = {}

monster.description = "a ghost rat"
monster.experience = 0
monster.outfit = {
	lookType = 21,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.health = 100
monster.maxHealth = 100
monster.race = "blood"
monster.corpse = 0
monster.speed = 300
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
	attackable = false,
	hostile = true,
	convinceable = false,
	pushable = false,
	rewardBoss = false,
	illusionable = false,
	canPushItems = false,
	canPushCreatures = false,
	staticAttackChance = 90,
	targetDistance = 4,
	runHealth = 100,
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
	{ text = "Squeeek!", yell = false },
}

monster.loot = {}

monster.attacks = {
	{ name = "drunk", interval = 3000, chance = 20, range = 3, effect = CONST_ME_POFF, target = true, duration = 4000 },
}

monster.defenses = {
	defense = 0,
	armor = 0,
	mitigation = 0.00,
}

monster.elements = {}

monster.immunities = {
	{ type = "paralyze", condition = true },
	{ type = "outfit", condition = true },
	{ type = "invisible", condition = false },
	{ type = "bleed", condition = true },
}

mType:register(monster)
