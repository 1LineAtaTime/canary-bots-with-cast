-- King Chuck's feast creatures (Orcsoberfest). Created only by
-- data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_feast.lua during a feast; none of them is in a spawn file.
--
-- King Chuck (race 1838, the client's staticdata look 1260, a boss you do not fight), "Angry King
-- Chuck" (race 1846, "make him walk into the Strong Orger Beers"), "Rampaging Beer Elemental" ("Chases nearby
-- characters upon spawning", max damage 0, paralysis immune, not pushable), "Captured Beer" ("Runs away from
-- players", max damage 0), "Strong Orger Beer" ("Doesn't move"), "Orc Cook" ("Doesn't move"), "Orger Treasure"
-- (race 1847, 50000 hp, 0 exp, immobile, no damage; loot: violet gem always, six plushies rare).
-- RME's creature list (Mateuzkl/RME-CLIENTID, data/1098): Angry King Chuck looktype 1260, Rampaging Beer
-- Elemental looktype 1262; the barrels and the treasure are item looks there.
--
-- OWN DEFAULTS (not published): hp of all but the treasure (none of them can be attacked), the speeds (the
-- elementals 190, the angry king 170, the captured beer 110; a player's base speed is 109 + level in the same unit,
-- so an elemental walks like a level-81 character, the king like a level-61 one, a captured beer like a level-1 one;
-- the official sources, footage and the community give no number, re-checked 2026-12-16), the item looks
-- (the captured beer a barrel 2523, the strong orger beer the feast barrel 32004, the treasure the gold chest
-- 32005, which is also its corpse), the orc cook as an orc (looktype 5), the plushie chance 2 % each, the lines.
-- The hits that count (elementals, the angry king) are counted by the feast script, not by monster attacks.
local function register(name, desc, outfit, opts)
	local mType = Game.createMonsterType(name)
	local monster = {}
	monster.description = desc
	monster.experience = 0
	monster.outfit = outfit
	monster.health = opts.hp or 10000
	monster.maxHealth = opts.hp or 10000
	monster.race = opts.race or "blood"
	monster.corpse = opts.corpse or 0
	monster.speed = opts.speed or 0
	monster.manaCost = 0
	if opts.raceId then
		monster.raceId = opts.raceId
	end
	if opts.events then
		monster.events = opts.events
	end
	monster.changeTarget = { interval = 4000, chance = opts.hostile and 20 or 0 }
	monster.strategiesTarget = { nearest = 100 }
	monster.flags = {
		summonable = false,
		attackable = opts.attackable or false,
		hostile = opts.hostile or false,
		convinceable = false,
		pushable = false,
		rewardBoss = false,
		illusionable = false,
		canPushItems = opts.pushItems or false,
		canPushCreatures = false,
		staticAttackChance = 100,
		targetDistance = 1,
		runHealth = opts.flee and (opts.hp or 10000) or 0,
		healthHidden = opts.attackable ~= true,
		isBlockable = false,
		canWalkOnEnergy = true,
		canWalkOnFire = true,
		canWalkOnPoison = true,
	}
	monster.light = { level = 0, color = 0 }
	if opts.voices then
		monster.voices = { interval = 5000, chance = 15 }
		for _, v in ipairs(opts.voices) do
			monster.voices[#monster.voices + 1] = { text = v, yell = false }
		end
	end
	monster.loot = opts.loot or {}
	monster.attacks = {}
	monster.defenses = { defense = 0, armor = 0, mitigation = 0 }
	monster.elements = {}
	monster.immunities = {
		{ type = "paralyze", condition = true },
		{ type = "outfit", condition = true },
		{ type = "invisible", condition = true },
		{ type = "bleed", condition = true },
	}
	mType:register(monster)
end

local plain = function(look)
	return { lookType = look, lookHead = 0, lookBody = 0, lookLegs = 0, lookFeet = 0, lookAddons = 0, lookMount = 0 }
end

register("King Chuck", "King Chuck", plain(1260), { raceId = 1838, voices = { "Where is my stew?", "More beer!" } })
register("Angry King Chuck", "Angry King Chuck", plain(1260), { raceId = 1846, hostile = true, speed = 170, voices = { "WHO TOUCHED MY CAULDRON?", "BEER! NOW!" } })
register("Rampaging Beer Elemental", "a rampaging beer elemental", plain(1262), { hostile = true, speed = 190, pushItems = true, race = "undead" })
register("Captured Beer", "a captured beer", { lookTypeEx = 2523 }, { hostile = true, flee = true, speed = 110, race = "undead" })
register("Strong Orger Beer", "a strong orger beer", { lookTypeEx = 32004 }, { race = "undead" })
register("Orc Cook", "an orc cook", plain(5), {})
register("Orger Treasure", "an orger treasure", { lookTypeEx = 32005 }, {
	raceId = 1847,
	hp = 50000,
	attackable = true,
	race = "undead",
	corpse = 32005,
	events = { "OrcsoberfestTreasureDeath" },
	loot = {
		{ id = 3036, chance = 100000 }, -- violet gem
		{ id = 32075, chance = 2000 }, -- plushie of devovorga
		{ id = 32074, chance = 2000 }, -- plushie of gaz'haragoth
		{ id = 32076, chance = 2000 }, -- plushie of king tibianus
		{ id = 32077, chance = 2000 }, -- sight of surrender's plushie
		{ id = 32764, chance = 2000 }, -- plushie of a deepling
		{ id = 32765, chance = 2000 }, -- plushie of a hydra
	},
})
