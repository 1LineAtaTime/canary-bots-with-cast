-- Nightslayer: the Hellgate basin's creature of The Lightbearer (Nightslayer: 400 hp,
-- 250 exp, melee 0-130, Assassin Star 0-20, holy +25 %, earth/fire/death immune, bestiary very
-- rare, 5 kills). Spawned only by data-otservbr-global/scripts/annual_events/lightbearer/lightbearer.lua. Outfit: an assassin
-- in black (the official data has no look type).
local mType = Game.createMonsterType("Nightslayer")
local monster = {}

monster.description = "a nightslayer"
monster.experience = 250
monster.outfit = {
	lookType = 152,
	lookHead = 95,
	lookBody = 95,
	lookLegs = 95,
	lookFeet = 95,
	lookAddons = 3,
	lookMount = 0,
}

monster.raceId = 579
monster.Bestiary = {
	class = "Human",
	race = BESTY_RACE_HUMAN,
	toKill = 5,
	FirstUnlock = 1,
	SecondUnlock = 5,
	CharmsPoints = 50,
	Stars = 2,
	Occurrence = 3,
	Locations = "Hellgate around the Lightbringer's basin.",
}

monster.health = 400
monster.maxHealth = 400
monster.race = "blood"
monster.corpse = 18169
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
	pushable = false,
	rewardBoss = false,
	illusionable = false,
	canPushItems = true,
	canPushCreatures = false,
	staticAttackChance = 90,
	targetDistance = 1,
	runHealth = 0,
	healthHidden = false,
	isBlockable = false,
	canWalkOnEnergy = false,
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
	{ text = "We will stop you!", yell = false },
	{ text = "Here comes the darkness! And it's coming for you!", yell = false },
	{ text = "You will die for your futile efforts!", yell = false },
}

monster.loot = {
	{ id = 9615, chance = 5000 }, -- midnight shard (semi-rare)
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -130 },
	{ name = "combat", interval = 2000, chance = 20, type = COMBAT_PHYSICALDAMAGE, minDamage = 0, maxDamage = -20, range = 7, shootEffect = CONST_ANI_REDSTAR, target = true },
}

monster.defenses = {
	defense = 25,
	armor = 25,
	mitigation = 1.44,
}

monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = 0 },
	{ type = COMBAT_ENERGYDAMAGE, percent = 0 },
	{ type = COMBAT_EARTHDAMAGE, percent = 100 },
	{ type = COMBAT_FIREDAMAGE, percent = 100 },
	{ type = COMBAT_LIFEDRAIN, percent = 0 },
	{ type = COMBAT_MANADRAIN, percent = 0 },
	{ type = COMBAT_DROWNDAMAGE, percent = 0 },
	{ type = COMBAT_ICEDAMAGE, percent = 0 },
	{ type = COMBAT_HOLYDAMAGE, percent = -25 },
	{ type = COMBAT_DEATHDAMAGE, percent = 100 },
}

monster.immunities = {
	{ type = "paralyze", condition = true },
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
