-- Ship Core (A Pirate's Death to Me): "the soul of the Spectral Ship. When it dies, the ship
-- dies with it" (Ship Core: looks like a Magic Forcefield, trapped by bone structures, stands still).
-- Spawned by data-otservbr-global/scripts/annual_events/pirates_death/pirates_death.lua on the upper deck; the script hurts it at random times and
-- heals it while the Soul Spark is near (OWN DEFAULT: 1000 health); nobody can attack it.
local mType = Game.createMonsterType("Ship Core")
local monster = {}

monster.description = "a ship core"
monster.experience = 0
monster.outfit = {
	lookTypeEx = 1949,
}

monster.health = 1000
monster.maxHealth = 1000
monster.race = "energy"
monster.corpse = 0
monster.speed = 0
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
	hostile = false,
	convinceable = false,
	pushable = false,
	rewardBoss = false,
	illusionable = false,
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

monster.attacks = {}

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
