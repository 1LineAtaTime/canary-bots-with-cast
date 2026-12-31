-- Last Creep Standing, spawned only by data-otservbr-global/scripts/annual_events/last_creep_standing/last_creep_standing.lua
-- on Kurik's illusionist stage for a round.
-- Slime Puddle: a trap; remains stationary; paralyzing berserk (an area around itself); "Don't step next
-- to him". The paralysis is Canary's own monster spell "slime puddle paralyze" (data-otservbr-global/scripts/spells/monster/
-- slime_puddle_paralyze.lua: 20 s, the square around the puddle). Nothing can harm you during the challenge
-- (Last Creep Standing): no damage.
-- OWN DEFAULTS: the look (the Slime, lookType 19: the official sprite is a green slime), not attackable, immortal,
-- the paralysis every second.
local mType = Game.createMonsterType("Slime Puddle")
local monster = {}

monster.name = "Slime Puddle"
monster.description = "a slime puddle"
monster.experience = 0
monster.outfit = {
	lookType = 19,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.health = 10000
monster.maxHealth = 10000
monster.race = "venom"
monster.corpse = 0
monster.speed = 0
monster.manaCost = 0

monster.changeTarget = {
	interval = 2000,
	chance = 0,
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

monster.voices = {
	interval = 5000,
	chance = 0,
}

monster.loot = {}

monster.attacks = {
	{ name = "slime puddle paralyze", interval = 1000, chance = 100 },
}

monster.defenses = {
	defense = 0,
	armor = 0,
}

monster.elements = {
	{ type = COMBAT_PHYSICALDAMAGE, percent = 100 },
	{ type = COMBAT_ENERGYDAMAGE, percent = 100 },
	{ type = COMBAT_EARTHDAMAGE, percent = 100 },
	{ type = COMBAT_FIREDAMAGE, percent = 100 },
	{ type = COMBAT_LIFEDRAIN, percent = 100 },
	{ type = COMBAT_MANADRAIN, percent = 100 },
	{ type = COMBAT_DROWNDAMAGE, percent = 100 },
	{ type = COMBAT_ICEDAMAGE, percent = 100 },
	{ type = COMBAT_HOLYDAMAGE, percent = 100 },
	{ type = COMBAT_DEATHDAMAGE, percent = 100 },
}

monster.immunities = {
	{ type = "paralyze", condition = true },
	{ type = "outfit", condition = true },
	{ type = "invisible", condition = true },
	{ type = "drunk", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
