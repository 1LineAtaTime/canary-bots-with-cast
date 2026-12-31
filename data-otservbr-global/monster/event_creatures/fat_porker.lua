-- Fat Porker (Orcsoberfest "Do not Feed the Porker"). Created only by
-- data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_porker.lua when the Meager Porker in the games-area pigsty has
-- been fed 300 times; it is in no spawn file.
-- Fat Porker: 20000 hp, a boss-like event creature, "It doesn't move nor attacks", max damage 0,
-- not pushable, does not push objects; loot Meat 0-35, Ham 0-40, Roasted Meat 0-25, Haunch of Boar 0-15.
-- OWN DEFAULTS (not published: exp, armor, resistances and the look are "?" officially and not in the
-- client's staticdata): 0 experience, no armor, every element 100 %, the pig's looktype 60 and corpse 6000,
-- the loot chances (always some meat).
local mType = Game.createMonsterType("Fat Porker")
local monster = {}

monster.description = "a fat porker"
monster.experience = 0
monster.outfit = {
	lookType = 60,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.health = 20000
monster.maxHealth = 20000
monster.race = "blood"
monster.corpse = 6000
monster.speed = 0
monster.manaCost = 0

monster.events = {
	"OrcsoberfestFatPorkerDeath",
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

monster.voices = {
	interval = 5000,
	chance = 10,
	{ text = "Oink!", yell = false },
	{ text = "Grunt!", yell = false },
}

monster.loot = {
	{ name = "meat", chance = 80000, maxCount = 35 },
	{ name = "ham", chance = 80000, maxCount = 40 },
	{ id = 22187, chance = 50000, maxCount = 25 }, -- roasted meat (the name is not unique)
	{ name = "haunch of boar", chance = 30000, maxCount = 15 },
}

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
