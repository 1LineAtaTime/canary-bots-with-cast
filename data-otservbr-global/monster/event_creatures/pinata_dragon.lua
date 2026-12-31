local mType = Game.createMonsterType("Pinata Dragon")
local monster = {}

monster.description = "a pinata dragon"
monster.experience = 50
monster.outfit = {
	lookTypeEx = 25062,
}

monster.health = 10000
monster.maxHealth = 10000
monster.race = "undead"
monster.corpse = 0
monster.speed = 0
monster.manaCost = 0

monster.changeTarget = {
	interval = 2000,
	chance = 0,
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

monster.summon = {
	maxSummons = 3,
	summons = {
		{ name = "Demon", chance = 7, interval = 2000, count = 3 },
	},
}

monster.voices = {
	interval = 5000,
	chance = 10,
	{ text = "You can't have my treasures!", yell = false },
	{ text = "Hit me one more time!", yell = false },
	{ text = "Na Nana Naaa Naaa!", yell = false },
	{ text = "You'll never get my stuff!", yell = false },
	{ text = "Do you really want to hurt me?", yell = false },
	{ text = "Bring it on!", yell = false },
}

-- official loot statistics (Piñata Dragon), version 12.86 (1656 kills): chance = times / kills.
-- Loot-table items never seen in those kills (red surprise bag, fireworks rocket, piggy bank) are left out.
monster.loot = {
	{ id = 6569, chance = 100000, maxCount = 5 }, -- candy
	{ id = 6570, chance = 53925, maxCount = 2 }, -- surprise bag (blue)
	{ id = 3598, chance = 51449, maxCount = 9 }, -- cookie
	{ id = 30202, chance = 13829 }, -- winterberry liquor
	{ id = 30198, chance = 9541 }, -- meringue cake
	{ id = 6574, chance = 8394 }, -- bar of chocolate
	{ id = 30315, chance = 6763 }, -- pinata
	{ id = 24949, chance = 5314 }, -- costume bag (retro)
	{ id = 30197, chance = 4831 }, -- festive backpack
	{ id = 6279, chance = 3865 }, -- party cake
	{ id = 24402, chance = 3563 }, -- chocolatey dragon scale legs
	{ id = 24397, chance = 2174 }, -- ferumbras' candy hat
	{ id = 2991, chance = 1268 }, -- doll
	{ id = 123, chance = 483 }, -- toy mouse
	{ id = 5791, chance = 362 }, -- stuffed dragon
	{ id = 30317, chance = 121 }, -- ferumbras puppet
}

monster.attacks = {}

monster.defenses = {
	defense = 1,
	armor = 1,
	{ name = "combat", interval = 2000, chance = 30, type = COMBAT_HEALING, effect = CONST_ME_MORTAREA, target = false },
}

-- Piñata Dragon: physical 130 %, every other element 100 % (it takes normal damage; 10000 hp is what makes it
-- last). The file had 100 % resistance on every element (immune), so no one could break a piñata (smoke run: 0 kills
-- in 8 min of party time, every hit 0 damage).
monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = -30 },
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
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
