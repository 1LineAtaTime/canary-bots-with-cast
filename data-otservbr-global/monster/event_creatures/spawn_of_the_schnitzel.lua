-- Spawn of the Schnitzel (Orcsoberfest "The Great Schnitzel Hunt"). Created only by
-- data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_schnitzel.lua in the lair behind the Omnious Cauldron.
-- Spawn of the Schnitzel: 1000 hp, 0 exp, every element 100 %, pushable, "They follow you but
-- don't cause any damage", runs at 0 hp, loot a Schnitzel Meat Grinder (put by the event script: only while
-- the spawn is younger than 10 minutes, the official Orcsoberfest quest details: "The Meat Grinders disappear 10
-- minutes after their respective Spawns appear"). Orcsoberfest: they look like pieces of
-- Ham.
-- OWN DEFAULTS: the look (the Ham item 3582 as lookTypeEx), the speed 200, no corpse, the lines.
local mType = Game.createMonsterType("Spawn of the Schnitzel")
local monster = {}

monster.description = "a spawn of the schnitzel"
monster.experience = 0
monster.outfit = {
	lookTypeEx = 3582,
}

monster.health = 1000
monster.maxHealth = 1000
monster.race = "blood"
monster.corpse = 0
monster.speed = 200
monster.manaCost = 0

monster.events = {
	"OrcsoberfestSpawnDeath",
}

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
	hostile = true,
	convinceable = false,
	pushable = true,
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
	chance = 10,
	{ text = "Sizzle!", yell = false },
}

monster.loot = {}

monster.attacks = {}

monster.defenses = {
	defense = 0,
	armor = 0,
	mitigation = 0,
}

monster.elements = {}

monster.immunities = {
	{ type = "paralyze", condition = true },
	{ type = "outfit", condition = true },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
