-- Rise of Devovorga, spawned only by data-otservbr-global/scripts/annual_events/devovorga/devovorga.lua.
-- Devovorga (Invincible): shown as "Devovorga", immune to every element (0 % taken), melee 0-817,
-- life drain strike 63-150?, heavy magic missile 75-150? (energy); the immortal-stage sounds. Stands in the lair from
-- the awakening until stage 3.
-- Look: RME creature list (Mateuzkl/RME-CLIENTID data/1098/creatures.xml); item looks mapped server -> client id
-- through TFS 1.4.2 items.otb.
-- OWN DEFAULTS: hp (500000, never reached), speed, attack chances.
local mType = Game.createMonsterType("Devovorga (Invincible)")
local monster = {}
monster.name = "Devovorga"

monster.description = "Devovorga"
monster.experience = 0
monster.outfit = {
	lookType = 354,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
	lookAddons = 0,
	lookMount = 0,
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
	{ text = "You can't kill me anyway - just give up and let the unavoidable happen.", yell = false },
	{ text = "Join me and together we can reign a new and cleansed world!", yell = false },
	{ text = "I'm not evil. You don't need to fight me.", yell = false },
	{ text = "It's still time to change your mind.", yell = false },
	{ text = "I've been sent from the depths to purify this world.", yell = false },
	{ text = "I would never lie to you. Leave me in peace and we will all live.", yell = false },
	{ text = "The day of my ascension has come! Let's celebrate it together!", yell = false },
	{ text = "Please reconsider and just don't fight me.", yell = false },
	{ text = "I don't want to hurt you but you're leaving me no choice!", yell = false },
	{ text = "Leave and you might have a chance to survive.", yell = false },
	{ text = "This is not my real self, so you can't even touch me.", yell = false },
}

monster.loot = {
}

monster.attacks = {
	{ name = "melee", interval = 2000, chance = 100, minDamage = 0, maxDamage = -817 },
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_LIFEDRAIN, minDamage = -63, maxDamage = -150, range = 7, effect = CONST_ME_MAGIC_RED, target = true },
	{ name = "combat", interval = 2000, chance = 15, type = COMBAT_ENERGYDAMAGE, minDamage = -75, maxDamage = -150, range = 7, shootEffect = CONST_ANI_ENERGY, effect = CONST_ME_ENERGYHIT, target = true },
}

monster.defenses = {
	defense = 60,
	armor = 60,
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
	{ type = "outfit", condition = false },
	{ type = "invisible", condition = true },
	{ type = "bleed", condition = false },
}

mType:register(monster)
