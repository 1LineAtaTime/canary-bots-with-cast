-- Rise of Devovorga, spawned only by data-otservbr-global/scripts/annual_events/devovorga/devovorga.lua.
-- Vulnerable Cocoon: 200000 hp, melee, stone shower on itself 200-350, heals 4500-5500, max damage 500+;
-- the sounds. Killing it brings Devovorga.
-- Look: RME creature list (Mateuzkl/RME-CLIENTID data/1098/creatures.xml); item looks mapped server -> client id
-- through TFS 1.4.2 items.otb.
-- (lookitem 12292 -> client 11336).
-- OWN DEFAULTS: exp 0, attack chances, the stone shower as physical radius 4, all elements 100 %.
local mType = Game.createMonsterType("Vulnerable Cocoon")
local monster = {}

monster.description = "a vulnerable cocoon"
monster.experience = 0
monster.outfit = {
	lookTypeEx = 11336,
}

monster.health = 200000
monster.maxHealth = 200000
monster.race = "venom"
monster.corpse = 0
monster.speed = 0
monster.manaCost = 0

monster.changeTarget = {
	interval = 4000,
	chance = 10,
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

monster.voices = {
	interval = 5000,
	chance = 10,
	{ text = "GO AWAY!", yell = true },
	{ text = "GET OUT ME!", yell = true },
	{ text = "I ONLY WANT THE BEST FOR YOU, DON'T YOU SEE?", yell = true },
	{ text = "STOP THAT, YOU FOOLS!", yell = true },
}

monster.loot = {
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -500 },
	{ name = "combat", interval = 2000, chance = 20, type = COMBAT_PHYSICALDAMAGE, minDamage = -200, maxDamage = -350, radius = 4, effect = CONST_ME_STONES, target = false },
}

monster.defenses = {
	defense = 30,
	armor = 30,
	{ name = "combat", interval = 3000, chance = 15, type = COMBAT_HEALING, minDamage = 4500, maxDamage = 5500, effect = CONST_ME_MAGIC_GREEN, target = false },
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
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
