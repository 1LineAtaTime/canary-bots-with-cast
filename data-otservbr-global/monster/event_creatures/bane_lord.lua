-- Bane Lord (Bewitched): spawned with some Bane Bringer raids under the
-- witches' cauldron by data-otservbr-global/scripts/annual_events/bewitched/bewitched.lua. Bane Lord: boss
-- (Bosstiary Nemesis, race 768), 3000 hp, 500 exp, melee 0-50, heals 100-270, poisons, walks through
-- fire / energy / poison, senses invisible, takes 50 % physical and 5 % of every element; loot 1-3
-- dry pieces of wood and a sugar oat always, wooden trash, bag of apple slices, bamboo leaves,
-- golden fir cone and slug drug; chances from official loot statistics (Bane Lord) (47 kills: trash 8,
-- bamboo leaves 4, apple slices 3, slug drug 2, fir cone 1). Not published (DEFAULTS): the look (the
-- Bane Bringer's), speed (the Bane Bringer's), and the poison and heal rates.
local mType = Game.createMonsterType("Bane Lord")
local monster = {}

monster.description = "a bane lord"
monster.experience = 500
monster.outfit = {
	lookType = 310,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.bosstiary = {
	bossRaceId = 768,
	bossRace = RARITY_NEMESIS,
}

monster.health = 3000
monster.maxHealth = 3000
monster.race = "venom"
monster.corpse = 8953
monster.speed = 115
monster.manaCost = 0

monster.changeTarget = {
	interval = 4000,
	chance = 8,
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
	{ text = "You shall not succeed!", yell = false },
	{ text = "This time we will prevail!", yell = false },
}

monster.loot = {
	{ name = "dry piece of wood", chance = 100000, maxCount = 3 },
	{ name = "sugar oat", chance = 100000 },
	{ id = 3135, chance = 17020 }, -- wooden trash
	{ name = "bamboo leaves", chance = 8510 },
	{ name = "bag of apple slices", chance = 6380 },
	{ name = "slug drug", chance = 4260 },
	{ name = "golden fir cone", chance = 2130 },
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -50, condition = { type = CONDITION_POISON, totalDamage = 40, interval = 4000 } },
}

monster.defenses = {
	defense = 0,
	armor = 17,
	mitigation = 0.56,
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_HEALING, minDamage = 100, maxDamage = 270, effect = CONST_ME_MAGIC_GREEN, target = false },
}

monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = 50 },
	{ type = COMBAT_ENERGYDAMAGE, percent = 95 },
	{ type = COMBAT_EARTHDAMAGE, percent = 95 },
	{ type = COMBAT_FIREDAMAGE, percent = 95 },
	{ type = COMBAT_LIFEDRAIN, percent = 0 },
	{ type = COMBAT_MANADRAIN, percent = 0 },
	{ type = COMBAT_DROWNDAMAGE, percent = 0 },
	{ type = COMBAT_ICEDAMAGE, percent = 95 },
	{ type = COMBAT_HOLYDAMAGE, percent = 95 },
	{ type = COMBAT_DEATHDAMAGE, percent = 95 },
}

monster.immunities = {
	{ type = "paralyze", condition = false },
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
