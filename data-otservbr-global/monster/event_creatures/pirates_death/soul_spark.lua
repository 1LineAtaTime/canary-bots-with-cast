-- Soul Spark (A Pirate's Death to Me): Soul Spark: 115 health, no experience,
-- looks like a Wisp, "self-heals very fast", walks around fire, poison and energy, upper deck of the Ghost Ship. The
-- Ghost Captain: "they are only attracted by living creatures": it follows the nearest player and never hurts anyone.
-- data-otservbr-global/scripts/annual_events/pirates_death/pirates_death.lua heals the Ship Core while the spark is within 2 tiles of it.
local mType = Game.createMonsterType("Soul Spark")
local monster = {}

monster.description = "a soul spark"
monster.experience = 0
monster.outfit = {
	lookType = 294,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.health = 115
monster.maxHealth = 115
monster.race = "undead"
monster.corpse = 0
monster.speed = 180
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
	pushable = false,
	rewardBoss = false,
	illusionable = true,
	canPushItems = false,
	canPushCreatures = false,
	staticAttackChance = 100,
	targetDistance = 1,
	runHealth = 0,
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

monster.voices = {}

monster.loot = {}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = 0 },
}

monster.defenses = {
	defense = 10,
	armor = 10,
	mitigation = 0.00,
	{ name = "combat", interval = 1000, chance = 100, type = COMBAT_HEALING, minDamage = 15, maxDamage = 30, effect = CONST_ME_MAGIC_BLUE },
}

monster.elements = {}

monster.immunities = {
	{ type = "paralyze", condition = true },
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
