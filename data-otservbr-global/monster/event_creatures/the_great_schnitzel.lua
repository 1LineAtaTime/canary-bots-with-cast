-- The Great Schnitzel (Orcsoberfest "The Great Schnitzel Hunt"). Created only by
-- data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_schnitzel.lua in the lair behind the Omnious Cauldron; it is in
-- no spawn file.
-- The Great Schnitzel: 110000 hp, 0 exp, every damage modifier 0 %, max damage physical 0, "It
-- does not move and cannot be pushed", the ability "Lemon Juice of Doom" (makes you drunk), "Do not attack
-- him, doing so will cause Drunkenness", race 1852. A Schnitzel Meat Grinder used on it takes 250 hp (the
-- grinder Action in the event script; the healthchange event turns every other hit into 0, and it and the
-- think event (a player who targets it) give drunkenness).
-- OWN DEFAULTS: the look 1261, no corpse (it is never killed: the hunt ends with the 2-hour relocation),
-- the lines.
local mType = Game.createMonsterType("The Great Schnitzel")
local monster = {}

monster.description = "the Great Schnitzel"
monster.experience = 0
monster.outfit = {
	lookType = 1261,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
}

monster.health = 110000
monster.maxHealth = 110000
monster.race = "blood"
monster.corpse = 0
monster.speed = 0
monster.manaCost = 0

monster.events = {
	"OrcsoberfestSchnitzelHit",
	"OrcsoberfestSchnitzelThink",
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
	{ text = "Crispy!", yell = false },
	{ text = "You will never grind me!", yell = false },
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
