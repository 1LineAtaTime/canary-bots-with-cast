-- The Great Food Race creatures (Orcsoberfest stage 6). Created only by
-- data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_race.lua during a race; none of them is in a spawn file.
--
-- Food Wagon (follows you; looks like the Green Rolling Barrel mount = looktype 1259), "Used
-- Food Wagon" (a Food Wagon that had some of its food removed; red, the Red Rolling Barrel = 1258),
-- "Annoying Dog" / "Eating Dog" (a dog, looktype 32; Orcsoberfest - Race 2.png), "Slowing
-- Slime" (speed 39, "It doesn't move", a paralysing berserk; a slime, looktype 19), "Font of Refreshment"
-- (looks like a Water Elemental, looktype 286, removes paralysis around it). hp, exp and speeds other than
-- the slime's are not published.
--
-- OWN DEFAULTS: none of them can be attacked or gives experience; the wagon's speed 200 (about 55 s over
-- the track without slowing), the dog's 160; the slowing, the paralysis removal and the meat are handled by
-- the race script (orcsoberfest_race.lua), not by monster spells.
local function register(name, desc, look, speed, hostile, voices)
	local mType = Game.createMonsterType(name)
	local monster = {}
	monster.description = desc
	monster.experience = 0
	monster.outfit = { lookType = look, lookHead = 0, lookBody = 0, lookLegs = 0, lookFeet = 0, lookAddons = 0, lookMount = 0 }
	monster.health = 10000
	monster.maxHealth = 10000
	monster.race = "blood"
	monster.corpse = 0
	monster.speed = speed
	monster.manaCost = 0
	monster.changeTarget = { interval = 4000, chance = 0 }
	monster.strategiesTarget = { nearest = 100 }
	monster.flags = {
		summonable = false,
		attackable = false,
		hostile = hostile,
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
	monster.light = { level = 0, color = 0 }
	if voices then
		monster.voices = { interval = 5000, chance = 15 }
		for _, v in ipairs(voices) do
			monster.voices[#monster.voices + 1] = { text = v, yell = false }
		end
	end
	monster.loot = {}
	monster.attacks = {}
	monster.defenses = { defense = 0, armor = 0, mitigation = 0 }
	monster.elements = {}
	monster.immunities = {
		{ type = "paralyze", condition = false },
		{ type = "outfit", condition = true },
		{ type = "invisible", condition = true },
		{ type = "bleed", condition = true },
	}
	mType:register(monster)
end

register("Food Wagon", "a food wagon", 1259, 200, false)
register("Used Food Wagon", "a used food wagon", 1258, 200, false)
register("Annoying Dog", "an annoying dog", 32, 160, true, { "Wuff!", "Grrr!" })
register("Eating Dog", "an eating dog", 32, 0, false, { "MJAMMJAM!" })
register("Slowing Slime", "a slowing slime", 19, 0, false)
register("Font of Refreshment", "a font of refreshment", 286, 0, false)
