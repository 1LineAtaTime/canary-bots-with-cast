-- Sloth Wraith (A Pirate's Death to Me): Sloth Wraith: looks like a Betrayed
-- Wraith, follows you and paralyses (slows), immune to paralysis, every damage 0 % (invulnerable: the book "They are
-- invulnerable but will disappear when lured on a spectral vortex"); middle deck. OWN DEFAULT: -400 speed for 4 s.
local mType = Game.createMonsterType("Sloth Wraith")
local monster = {}

monster.description = "a sloth wraith"
monster.experience = 0
monster.outfit = {
	lookType = 233,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.health = 1000
monster.maxHealth = 1000
monster.race = "undead"
monster.corpse = 0
monster.speed = 160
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

monster.voices = {}

monster.loot = {}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = 0 },
	{ name = "speed", interval = 2000, chance = 30, speedChange = -400, range = 3, effect = CONST_ME_MAGIC_RED, target = true, duration = 4000 },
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
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = true },
}

mType:register(monster)
