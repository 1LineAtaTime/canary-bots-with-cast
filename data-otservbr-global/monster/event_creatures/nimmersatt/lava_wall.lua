-- Nimmersatt's Lair, spawned only by data-otservbr-global/scripts/annual_events/nimmersatt/nimmersatt.lua.
-- the official Nimmersatt's Lair quest details: players throw snowballs at the Lava Wall near the entrance; each snowball
-- does some damage; the raid is over when it is brought down. official lists the "Lava Wall" among the
-- creatures of floor -1. Its loot goes to the reward chest of everyone who hit it; the top damage dealer's share
-- can hold the Bottled Dragon Breath (a video: "the one who got it was the one with the most damage";
-- whoever attacks the Lava Wall most has a greater chance), which the reward system's `unique`
-- loot does: only the top score rolls it.
-- Only snowballs hurt it: the event script's health-change event drops every other damage.
-- OWN DEFAULTS: health (see nimmersatt.lua WALL_HP: ~20 players x 30 minutes x 100 per snowball), the loot table
-- (one player's loot log: a bottled dragon breath, 6 green gems, 26 platinum coins, 19 great mana potions), the look
-- (lava wall 5011) and the corpse (a pile of bones the script removes at once; the reward system needs a container).
local mType = Game.createMonsterType("Lava Wall")
local monster = {}

monster.description = "a lava wall"
monster.experience = 0
monster.outfit = {
	lookTypeEx = 5011,
}

monster.health = 100000
monster.maxHealth = 100000
monster.race = "fire"
monster.corpse = 4285
monster.speed = 0
monster.manaCost = 0

monster.changeTarget = {
	interval = 4000,
	chance = 0,
}

monster.strategiesTarget = {
	nearest = 100,
}

monster.flags = {
	summonable = false,
	attackable = true,
	hostile = false,
	convinceable = false,
	pushable = false,
	rewardBoss = true,
	illusionable = false,
	canPushItems = false,
	canPushCreatures = false,
	staticAttackChance = 90,
	targetDistance = 1,
	runHealth = 0,
	healthHidden = false,
	isBlockable = false,
	canWalkOnEnergy = false,
	canWalkOnFire = false,
	canWalkOnPoison = false,
}

monster.light = {
	level = 4,
	color = 199,
}

monster.voices = {
	interval = 5000,
	chance = 0,
}

monster.loot = {
	{ id = 44179, chance = 100000, unique = true }, -- bottled dragon breath
	{ id = 3038, chance = 40000, maxCount = 6 }, -- green gem
	{ id = 3035, chance = 100000, maxCount = 30 }, -- platinum coin
	{ id = 238, chance = 80000, maxCount = 20 }, -- great mana potion
}

monster.attacks = {}

monster.defenses = {
	defense = 0,
	armor = 0,
}

monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = 0 },
	{ type = COMBAT_ENERGYDAMAGE, percent = 0 },
	{ type = COMBAT_EARTHDAMAGE, percent = 0 },
	{ type = COMBAT_FIREDAMAGE, percent = 0 },
	{ type = COMBAT_LIFEDRAIN, percent = 0 },
	{ type = COMBAT_MANADRAIN, percent = 0 },
	{ type = COMBAT_DROWNDAMAGE, percent = 0 },
	{ type = COMBAT_ICEDAMAGE, percent = 0 },
	{ type = COMBAT_HOLYDAMAGE, percent = 0 },
	{ type = COMBAT_DEATHDAMAGE, percent = 0 },
}

monster.immunities = {
	{ type = "paralyze", condition = true },
	{ type = "outfit", condition = true },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = true },
}

mType:register(monster)
