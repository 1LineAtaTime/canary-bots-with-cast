-- Rise of Devovorga, spawned only by data-otservbr-global/scripts/annual_events/devovorga/devovorga.lua.
-- Devovorga: 500000 hp, exp "65000?", Bosstiary Nemesis race 645, light 113/6, melee 0-3000?, great life
-- drain beam 0-1000?, Wrath of Nature 0-4000?, heals 5000-23000?, max damage 8000; the sounds. The final, vulnerable form.
-- Look: RME creature list (Mateuzkl/RME-CLIENTID data/1098/creatures.xml); item looks mapped server -> client id
-- through TFS 1.4.2 items.otb.
-- OWN DEFAULTS (official marks every number with '?'): the numbers above as given, attack chances/intervals, the
-- heal chance, speed, armor/defense, all elements 100 %, no corpse loot.
local mType = Game.createMonsterType("Devovorga")
local monster = {}

monster.description = "Devovorga"
monster.experience = 65000
monster.outfit = {
	lookType = 354,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.bosstiary = {
	bossRaceId = 645,
	bossRace = RARITY_NEMESIS,
}

monster.health = 500000
monster.maxHealth = 500000
monster.race = "venom"
monster.corpse = 0
monster.speed = 200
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
	level = 6,
	color = 113,
}

monster.voices = {
	interval = 5000,
	chance = 10,
	{ text = "Slurp!", yell = false },
	{ text = "See how weak you are?", yell = false },
	{ text = "I tried to save you, but there's no use.", yell = false },
	{ text = "My soul, power, hatred, knowledge and fury are far away.", yell = false },
	{ text = "Now you made me mad.", yell = false },
	{ text = "THE SEVEN? THEY WERE NOT ABLE TO CONTROL ME!", yell = true },
	{ text = "BRING IT! WE END THIS HERE!", yell = true },
	{ text = "YOU WILL ALL DIE - ONE WAY OR THE OTHER.", yell = true },
	{ text = "PEREAT MUNDUS!", yell = true },
}

monster.loot = {
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -3000 },
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_LIFEDRAIN, minDamage = 0, maxDamage = -1000, length = 8, spread = 0, effect = CONST_ME_MAGIC_RED, target = false },
	{ name = "combat", interval = 3000, chance = 10, type = COMBAT_EARTHDAMAGE, minDamage = 0, maxDamage = -4000, radius = 6, effect = CONST_ME_PLANTATTACK, target = false },
}

monster.defenses = {
	defense = 60,
	armor = 60,
	{ name = "combat", interval = 3000, chance = 8, type = COMBAT_HEALING, minDamage = 5000, maxDamage = 23000, effect = CONST_ME_MAGIC_GREEN, target = false },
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
