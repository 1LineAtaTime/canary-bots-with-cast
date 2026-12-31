--[[
	The Colours of Magic (Mar 15 -> 23 and Sep 15 -> 23, rewards for 7 days)

	Official behaviour (The Colours of Magic, the official The Colours of Magic quest details,
	"Envelope from the Wizards", "Strange Red Powder", "Strange Red Powder (Used)", the three fan
	NPCs and their transcripts; the 9.83 rules from the official news (14.03.2013) and the CM
	posts about it):
	  * Creatures drop an Envelope from the Wizards (12204): a letter (12205) and a strange red /
	    yellow / blue powder (12226 / 12227 / 12228).
	  * The powder used on yourself marks you with its colour (+10 bonus points) and leaves the used
	    powder (12206 / 12207 / 12208, multiuse). A mark stays until you join a wizard.
	  * The used powder used on another marked player of a different colour who has not joined a
	    wizard makes YOU join the wizard of the mixed colour (+10 points, I Did My Part, a vote):
	    red+blue = violet Feiz of Power, blue+yellow = green Fern of Nature, yellow+red = orange
	    Furb of Fun. The target is unchanged and can be used by any number of players until they
	    join themselves (9.83 rule). One wizard per character per event.
	  * Fans: Nathaniel (Venore, green), Friedolin (Carlin, orange), Paulette (Thais, violet): the
	    status of the contest, a free Zaoan chess box (once per character, ever), 5 powders of the
	    fan's two colours -> 1 point (10 points per event), and the points (kept between events)
	    for Zaoan chess pieces: 5 random (queens too), 20 a chosen piece (no queen), 60 a queen.
	  * The winning colour rewards the world for 7 days (a tie: nobody):
	      violet: Berserk / Bullseye +7 with shielding -8, Mastermind +5 magic level,
	              Transcendence +2, 25 % more experience from the 32 spellcasters of the Spoiler list;
	      green:  all health and mana potions +10 %;
	      orange: +30 % shared party experience, festive items from the envelope creatures,
	              sculpting chance x10.
	  * True Colours: joined a wizard in three events.

	Numbers nobody publishes (DEFAULTS, marked):
	  * Envelope drop: 7.5 % per kill (the official data loot-statistics revisions 2011-2012, pooled: 375
	    envelopes in 5006 kills of 15 creatures); the colour uniformly at random.
	  * Festive drops for orange: 9 % per item per kill (loot-statistics uploads of Furb weeks:
	    dragon, frost dragon, bonelord, lizard legionnaire, ~5-15 %).
	  * Random chess piece: the weights of the official 786-draw statistics.
	  * Shared party bonus: +30 % of the shared experience while the party shares it.
	  * Sculpting x10 on Canary's own chances (ice 22.3 % per stage -> 100 %, statue 10 % -> 100 %).
	  * The exchange takes FULL powders (an inference from the 2013 thread; not stated).
	  * Bots: a playerbot takes part as a player does (the engine's COLOURS_TAG strategy, gated by
	    botEventJoinChancePct): its own envelope, its own powder, its own join, counted as a vote.
	    Only a bot that marked itself can be a partner (no rolled shadow mark).

	State
	  player KV `colours_of_magic`/`me` = { mark, markOcc, joinedOcc, wizard, points, exOcc,
	    exchanged, box, events }
	  world  KV `colours_of_magic`/`world` = { occ, orange, green, violet, winner, endTs, rewardUntil }

	Hooks in stock scripts (one guarded line each): data/scripts/actions/items/potions.lua (potion
	amount + condition), data-otservbr-global and data-canary skinning.lua (sculpting chance).

	GM: /event info|start|stop colours_of_magic; test actions `/event <action> colours_of_magic [args]`:
	    botnear <colour|none> | votes <c> <n> | win <c|none> | points <n> | reset
]]

local function eventLog(fmt, ...)
	logger.info("[Annual Events] {}", string.format(fmt, ...))
end

local function eventWarn(fmt, ...)
	logger.warn("[Annual Events] {}", string.format(fmt, ...))
end

local ID = "colours_of_magic"

local ENVELOPE, LETTER = 12204, 12205
local FULL = { red = 12226, yellow = 12227, blue = 12228 }
local USED = { red = 12206, yellow = 12207, blue = 12208 }
local COLOUR_OF = { [12226] = "red", [12227] = "yellow", [12228] = "blue", [12206] = "red", [12207] = "yellow", [12208] = "blue" }
local COLOURS = { "red", "yellow", "blue" }

local WIZARDS = {
	violet = { name = "Feiz of Power", short = "Feiz", element = "power", mix = { "red", "blue" }, fan = "Paulette", win = "Feiz, the violet wizard of power is impressed! You consequently made his colour win! Embrace his might for the next week!" },
	green = { name = "Fern of Nature", short = "Fern", element = "nature", mix = { "blue", "yellow" }, fan = "Nathaniel", win = "Fern, the green wizard of nature is delighted! You bravely made his colour win! Heed the call of nature for the next week!" },
	orange = { name = "Furb of Fun", short = "Furb", element = "fun", mix = { "yellow", "red" }, fan = "Friedolin", win = "Furb, the orange wizard of fun is overjoyed! You actually made his colour win! Enjoy his gifts for the next week!" },
}
local WIZARD_ORDER = { "orange", "green", "violet" }

local function mixOf(a, b)
	for key, w in pairs(WIZARDS) do
		if (w.mix[1] == a and w.mix[2] == b) or (w.mix[1] == b and w.mix[2] == a) then
			return key
		end
	end
	return nil
end

local ENVELOPE_CHANCE = 7500 -- of 100000 (DEFAULT, see header)
local FESTIVE_CHANCE = 9000 -- of 100000 per item (DEFAULT)
local FESTIVE = { 6576, 6572, 2992, 6578 } -- fireworks rocket, party trumpet, snowball, party hat

local POINTS_MARK, POINTS_JOIN = 10, 10
local EXCHANGE_SET, EXCHANGE_MAX = 5, 10
local CHESS_BOX = 18339
local PIECES = { -- id, name, weight (the official The Colours of Magic quest details, 786 random pieces)
	{ 18332, "jade pawn", 127 },
	{ 18338, "obsidian pawn", 120 },
	{ 18337, "obsidian rook", 105 },
	{ 18331, "jade rook", 101 },
	{ 18330, "jade knight", 75 },
	{ 18336, "obsidian knight", 69 },
	{ 18329, "jade bishop", 58 },
	{ 18334, "obsidian king", 43 },
	{ 18335, "obsidian bishop", 41 },
	{ 18328, "jade king", 31 },
	{ 18327, "jade queen", 9 },
	{ 18333, "obsidian queen", 7 },
}
local PIECE_BY_NAME = {}
for _, p in ipairs(PIECES) do
	PIECE_BY_NAME[p[2]] = p
end
local PRICE_LUCK, PRICE_SELECT, PRICE_QUEEN = 5, 20, 60

-- Envelope from the Wizards, Dropped By
local DROPPERS = {}
for _, n in ipairs({
	"azure frog",
	"badger",
	"bat",
	"blue djinn",
	"bonelord",
	"crystal spider",
	"dawn bat",
	"deepling guard",
	"deepling scout",
	"deepling spellsinger",
	"deepling worker",
	"dragon",
	"dragon hatchling",
	"dragon lord",
	"dragon lord hatchling",
	"elder bonelord",
	"frost dragon",
	"frost dragon hatchling",
	"frost giant",
	"frost giantess",
	"frost troll",
	"ice witch",
	"island troll",
	"killer caiman",
	"lancer beetle",
	"lizard chosen",
	"lizard high guard",
	"lizard legionnaire",
	"mutated bat",
	"orchid frog",
	"penguin",
	"polar bear",
	"quara constrictor",
	"quara mantassin",
	"quara mantassin scout",
	"sandcrawler",
	"squirrel",
	"terror bird",
	"the bloodweb",
	"tortoise",
	"winter wolf",
	"yeti",
}) do
	DROPPERS[n] = true
end

-- violet: 25 % more experience (the official The Colours of Magic quest details, the Feiz list)
local SPELLCASTERS = {}
for _, n in ipairs({
	"barbarian brutetamer",
	"blue djinn",
	"braindeath",
	"chakoya windcaller",
	"dark apprentice",
	"dark magician",
	"deepling spellsinger",
	"diabolic imp",
	"draken spellweaver",
	"dwarf geomancer",
	"dworc voodoomaster",
	"efreet",
	"elder bonelord",
	"elf arcanist",
	"green djinn",
	"ice witch",
	"infernalist",
	"lizard dragon priest",
	"lizard magistratus",
	"lizard snakecharmer",
	"mad mage",
	"marid",
	"merlkin",
	"minotaur mage",
	"necromancer",
	"orc shaman",
	"priestess",
	"quara hydromancer",
	"quara hydromancer scout",
	"raging mage",
	"warlock",
	"witch",
}) do
	SPELLCASTERS[n] = true
end

COLOURS_STATS = COLOURS_STATS or { envelopes = 0, marks = 0, joins = 0, festive = 0 }
local STATS = COLOURS_STATS

local function log(fmt, ...)
	eventLog("colours_of_magic: " .. fmt, ...)
end

-- -----------------------------------------------------------------------------------------
-- State
-- -----------------------------------------------------------------------------------------
local function currentOcc()
	local w = AnnualEvents.window(ID)
	return w and w.occ or 0
end

local function meOf(player)
	local r = player:kv():scoped(ID):get("me")
	if type(r) ~= "table" then
		r = {}
	end
	r.points = tonumber(r.points) or 0
	r.events = tonumber(r.events) or 0
	r.exchanged = tonumber(r.exchanged) or 0
	return r
end

local function saveMe(player, r)
	player:kv():scoped(ID):set("me", r)
end

local function joinedNow(r)
	return r.joinedOcc ~= nil and r.joinedOcc == currentOcc() and currentOcc() ~= 0
end

local function getWorld()
	local w = kv.scoped(ID):get("world")
	if type(w) ~= "table" then
		w = { occ = 0, orange = 0, green = 0, violet = 0, winner = "", endTs = 0, rewardUntil = 0 }
	end
	return w
end

local function setWorld(w)
	kv.scoped(ID):set("world", w)
end

local function runningWorld()
	local w = getWorld()
	local occ = currentOcc()
	if occ ~= 0 and w.occ ~= occ then
		w = { occ = occ, orange = 0, green = 0, violet = 0, winner = "", endTs = 0, rewardUntil = 0 }
		setWorld(w)
	end
	return w
end

ColoursOfMagic = ColoursOfMagic or {}

-- n more votes for a wizard ("orange", "green", "violet"): returns the world record, nil for another name
function ColoursOfMagic.addVotes(wizard, n)
	if not WIZARDS[wizard] then
		return nil
	end
	local w = runningWorld()
	w[wizard] = (tonumber(w[wizard]) or 0) + n
	setWorld(w)
	return w
end

-- the winning wizard while its week of rewards runs, or nil
local function rewardWizard(now)
	local w = getWorld()
	now = now or os.time()
	if w.winner ~= "" and WIZARDS[w.winner] and now < (tonumber(w.rewardUntil) or 0) and not EventsScheduler.isActive(ID) then
		return w.winner, w
	end
	return nil, w
end

-- a bot's mark is the one its own powder gave it, as a player's (no rolled shadow mark)
local function markOf(player)
	return meOf(player).mark
end

-- -----------------------------------------------------------------------------------------
-- Envelope, letter, powders
-- -----------------------------------------------------------------------------------------
local LETTER_TEXT =
	"Be careful adventurer as you can use the magic powder in this envelope on your self only once!\nBy taking part in this event, you will also collect bonus points to exchange for personal rewards at each wizard's fan.\nUse this coloured powder if you made your decision and you will be marked with the colour you have chosen.\nCombine the remaining powder with another player who marked himself with a different colour to join one of the three wizards.\nYou can join the orange wizard Furb of fun, the violet wizard Feiz of power or the green wizard Fern of nature.\nEach wizard has a different character and will reward the world in his very own way."

local function faded(player, item)
	log("%s used %d after the event: the magic faded", player:getName(), item:getId())
	item:remove(1)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The magic of the three wizards has faded away.")
	return true
end

local envelope = Action()
function envelope.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not EventsScheduler.isActive(ID) then
		return faded(player, item)
	end
	local colour = COLOURS[math.random(#COLOURS)]
	item:remove(1)
	player:addItem(LETTER, 1)
	player:addItem(FULL[colour], 1)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You open the envelope very carefully. A %s powder in a small pouch and a letter are waiting inside.", colour))
	log("%s opened an envelope: %s", player:getName(), colour)
	return true
end
envelope:id(ENVELOPE)
envelope:register()

local letter = Action()
function letter.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	player:showTextDialog(LETTER, LETTER_TEXT)
	return true
end
letter:id(LETTER)
letter:register()

-- the full powder, used on yourself
local fullPowder = Action()
function fullPowder.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not EventsScheduler.isActive(ID) then
		return faded(player, item)
	end
	local colour = COLOUR_OF[item:getId()]
	local r = meOf(player)
	if joinedNow(r) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You already joined the %s wizard. Why not give this powder to another player?", r.wizard))
		return true
	end
	if r.mark then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You are already marked '%s'. Use the remaining powder on a player marked with a different colour.", r.mark))
		return true
	end
	r.mark, r.markOcc = colour, currentOcc()
	r.points = r.points + POINTS_MARK
	saveMe(player, r)
	item:transform(USED[colour])
	player:getPosition():sendMagicEffect(CONST_ME_MAGIC_GREEN)
	local others = {}
	for _, c in ipairs(COLOURS) do
		if c ~= colour then
			others[#others + 1] = "'" .. c .. "'"
		end
	end
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You have used the %s powder and are now marked '%s'. Find another player marked %s or %s to join a wizard.", colour, colour, others[1], others[2]))
	STATS.marks = STATS.marks + 1
	log("%s marked '%s' (+%d points)", player:getName(), colour, POINTS_MARK)
	return true
end
for _, id in pairs(FULL) do
	fullPowder:id(id)
end
fullPowder:register()

-- the used powder, used on another player
local usedPowder = Action()
function usedPowder.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not EventsScheduler.isActive(ID) then
		return faded(player, item)
	end
	local colour = COLOUR_OF[item:getId()]
	local r = meOf(player)
	if not (type(target) == "userdata" and target.isPlayer and target:isPlayer()) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "Use the remaining powder on another player who is marked with a different colour.")
		return true
	end
	if target:getId() == player:getId() then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You have already used the %s powder on yourself. Now find another player marked with a different colour.", colour))
		return true
	end
	if joinedNow(r) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You already joined the %s wizard.", r.wizard))
		return true
	end
	if r.mark ~= colour then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, r.mark and string.format("You are marked '%s', this is %s powder.", r.mark, colour) or "You have to mark yourself with a powder first.")
		return true
	end
	local tr = meOf(target) -- a bot that joined a wizard is refused as a player is
	if tr and joinedNow(tr) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("%s already joined a wizard and cannot be used anymore.", target:getName()))
		return true
	end
	local tmark = markOf(target)
	if not tmark then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("%s is not marked with any colour.", target:getName()))
		log("%s tried %s (not marked)", player:getName(), target:getName())
		return true
	end
	if tmark == colour then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("%s is marked '%s' too. You need a different colour.", target:getName(), colour))
		log("%s tried %s (same colour %s)", player:getName(), target:getName(), colour)
		return true
	end
	local wiz = mixOf(colour, tmark)
	local W = WIZARDS[wiz]
	item:remove(1)
	r.joinedOcc, r.wizard, r.mark, r.markOcc = currentOcc(), wiz, nil, nil
	r.points = r.points + POINTS_JOIN
	r.events = r.events + 1
	saveMe(player, r)
	if not player:hasAchievement("I Did My Part") then
		player:addAchievement("I Did My Part")
	end
	if r.events >= 3 then
		player:addAchievement("True Colours")
	end
	local w = ColoursOfMagic.addVotes(wiz, 1)
	STATS.joins = STATS.joins + 1
	target:getPosition():sendMagicEffect(CONST_ME_MAGIC_GREEN)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You used the remaining %s powder on a player marked '%s'. You joined the wizard %s.%s", colour, tmark, W.name, wiz == "orange" and " Have fun!" or ""))
	target:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("Someone has combined his colour with yours and thereby joined the '%s' wizard %s with your help!", wiz, W.name))
	log("%s (%s) + %s (%s%s) -> joined %s (votes orange=%d green=%d violet=%d)", player:getName(), colour, target:getName(), tmark, target:isBotPlayer() and ", bot" or "", wiz, w.orange, w.green, w.violet)
	return true
end
for _, id in pairs(USED) do
	usedPowder:id(id)
end
usedPowder:allowFarUse(true)
usedPowder:register()

-- -----------------------------------------------------------------------------------------
-- Drops: envelopes while the event runs, festive items while orange rewards
-- -----------------------------------------------------------------------------------------
local drop = EventCallback("AnnualColoursOfMagicDrop")
function drop.monsterOnDropLoot(monster, corpse)
	if not monster or not corpse or not DROPPERS[monster:getName():lower()] then
		return
	end
	local player = Player(corpse:getCorpseOwner())
	if not player or not player:canReceiveLoot() then
		return
	end
	-- a full corpse takes no event drop (Container:addItem raises a Lua error on a full corpse; arm)
	if corpse:getEmptySlots() == 0 then
		return
	end
	if EventsScheduler.isActive(ID) then
		if math.random(1, 100000) <= ENVELOPE_CHANCE then
			corpse:addItem(ENVELOPE, 1)
			STATS.envelopes = STATS.envelopes + 1
		end
	elseif rewardWizard() == "orange" then
		for _, id in ipairs(FESTIVE) do
			if math.random(1, 100000) <= FESTIVE_CHANCE and corpse:getEmptySlots() > 0 then
				corpse:addItem(id, 1)
				STATS.festive = STATS.festive + 1
			end
		end
	end
end
drop:register()

local exp = EventCallback("AnnualColoursOfMagicExp")
function exp.playerOnGainExperience(player, target, gained, rawExp)
	local wiz = rewardWizard()
	if wiz == "violet" and target and not target:isPlayer() and SPELLCASTERS[target:getName():lower()] then
		return gained + math.floor(gained * 25 / 100)
	elseif wiz == "orange" then
		local party = player:getParty()
		if party and party:isSharedExperienceActive() then
			return gained + math.floor(gained * 30 / 100)
		end
	end
	return gained
end
exp:register()

-- -----------------------------------------------------------------------------------------
-- Rewards read by stock scripts
-- -----------------------------------------------------------------------------------------
local function attrCondition(subId, params)
	local c = Condition(CONDITION_ATTRIBUTES)
	c:setParameter(CONDITION_PARAM_TICKS, 10 * 60 * 1000)
	c:setParameter(CONDITION_PARAM_SUBID, subId)
	for k, v in pairs(params) do
		c:setParameter(k, v)
	end
	c:setParameter(CONDITION_PARAM_BUFF_SPELL, true)
	return c
end

-- violet: the boosted potion conditions (same sub ids as potions.lua, so they replace each other)
local VIOLET_POTIONS = {
	[7439] = attrCondition(JeanPierreMelee, { [CONDITION_PARAM_SKILL_MELEE] = 7, [CONDITION_PARAM_SKILL_SHIELD] = -8 }), -- berserk
	[7443] = attrCondition(JeanPierreDistance, { [CONDITION_PARAM_SKILL_DISTANCE] = 7, [CONDITION_PARAM_SKILL_SHIELD] = -8 }), -- bullseye
	[7440] = attrCondition(JeanPierreMagicLevel, { [CONDITION_PARAM_STAT_MAGICPOINTS] = 5 }), -- mastermind
	[49271] = attrCondition(JeanPierreMelee, { [CONDITION_PARAM_SKILL_FIST] = 6 }), -- transcendence (+2 on Canary's +4)
}

-- reward hooks run for every potion / sculpt (bots too): one log line per kind per minute
local rewardLogAt = {}
local function rewardLog(kind, fmt, ...)
	local now = os.time()
	if (rewardLogAt[kind] or 0) + 60 <= now then
		rewardLogAt[kind] = now
		log(fmt, ...)
	end
end

-- potions.lua: health / mana amount in percent
function ColoursOfMagic.potionPct()
	if rewardWizard() == "green" then
		rewardLog("green", "green reward: potion +10 percent")
		return 110
	end
	return 100
end

-- potions.lua: the condition to give instead of the stock one, or nil
function ColoursOfMagic.potionCondition(itemId)
	if rewardWizard() == "violet" and VIOLET_POTIONS[itemId] then
		rewardLog("violet", "violet reward: boosted potion %d", itemId)
		return VIOLET_POTIONS[itemId]
	end
	return nil
end

-- skinning.lua: sculpting chance multiplier
function ColoursOfMagic.sculptMultiplier()
	if rewardWizard() == "orange" then
		rewardLog("orange", "orange reward: sculpting x10")
		return 10
	end
	return 1
end

-- -----------------------------------------------------------------------------------------
-- The three fans (data-otservbr-global/npc/nathaniel.lua, friedolin.lua, paulette.lua call this)
-- -----------------------------------------------------------------------------------------
local FAN = {
	nathaniel = {
		wizard = "green",
		lines = {
			name = "My name is Nathaniel. I am a friend of everything green!",
			job = "I am a fan and want to inform other Tibians about the BEST colour to join, the best wizard, the great CAUSE! NATURE! Wizard Fern, whose colour is green of course!",
			news = "The wizard contest has begun, join a colour - join green - join the friends of nature! I can also help you check the status of the contest if you're already a fan!",
			fan = "There are two others like me, an orange fan in Carlin and some girl for violet in Thais. Trust me green is the colour to go... but hey, you can always check out the others.",
			own = "Green is my colour. It is what I stand for. Green represents the wizard Fern of Nature of which I am a great fan.",
			nature = "Nature is the element of Fern, the wizard I represent.",
		},
	},
	friedolin = {
		wizard = "orange",
		lines = {
			name = "My name is Friedolin. Fun is what I love and orange what I represent!",
			job = "I am a fan of Furb of Fun and I'm going to inform other Tibians about the BEST colour to join - orange of course!",
			news = "The wizard contest has begun, join orange if you want to have some fun! Seriously. I can also help you check the status of the contest if you're already a fan!",
			fan = "There are two others like me, some nature freak in Venore and a random girl for violet in Thais. What, do you want to go there? Why? Why would you do that when you could have FUN instead!",
			own = "Well orange is my colour! Fun is what I stand for. Orange represents Furb the wizard of fun! Why would anyone choose anything else?",
			nature = "Nature is the element of Fern, the wizard with the green colour. Yeah was never that much of a nature lover myself but hey.",
		},
	},
	paulette = {
		wizard = "violet",
		lines = {
			name = "My name is Paulette. Power is what I stand for, and violet is its colour!",
			job = "I am here to inform you about the one right choice - Feiz of Power whose colour is violet. There are in fact two other wizards you could join but isn't violet the single most beautiful colour of them all? Exactly.",
			news = "The wizard contest has begun, join a colour - violet of course. By the way, I can also help you check the status of the contest if you're already a fan!",
			fan = "There are two others like me, someone who stands for nature in Venore and another guy for orange in Carlin. It's your choice. Do it wisely.",
			own = "Feiz is the wizard of Power. Strength, influence and infinite might are his attributes. If you value these attributes, join him.",
			nature = "Nature is the element of Fern, the wizard with the green colour.",
		},
	},
}

local COMMON = {
	wizards = { "There are 3 wizards. Each of them represents a different element which can be easily identified by a unique colour. ...", "There is  'orange' for wizard Furb of Fun, 'green' for wizard Fern of Nature and 'violet' for wizard Feiz of Power." },
	join = { "You can join any wizard by using the powder you can find in the envelope on yourself and the rest on someone who did not already join a wizard and has the right colour. ...", "Combining yellow and red will result in orange, yellow and blue will be green and red with blue results in violet." },
	powder = "The envelopes that came with the creatures contain a magical powder. The three wizards created it to let you represent each of their elements.",
	envelopes = "The three wizards dropped these envelopes everywhere in the world. A lot of creatures have been carrying envelopes all over Tibia.",
	furb = "Furb is the wizard of Fun. Pranks, jokes, funny things - he loves all of it. If you want to have some fun - it's the way to go.",
	fern = "Fern is the wizard of Nature. Behold his powers and the elemental might that is nature itself.",
	feiz = "Feiz is the wizard of Power. Strength, influence and infinite might are his attributes. If you value these attributes, join him.",
}

local function statusText()
	local w = runningWorld()
	local list = {}
	for _, k in ipairs(WIZARD_ORDER) do
		list[#list + 1] = { k = k, v = tonumber(w[k]) or 0 }
	end
	table.sort(list, function(a, b)
		return a.v > b.v
	end)
	if list[1].v == 0 then
		return "Nobody has joined a wizard yet. Be the first!"
	end
	if list[1].v == list[2].v and list[2].v == list[3].v then
		return "All three colours are at an exact tie!"
	end
	if list[1].v == list[2].v then
		return string.format("So far %s and %s are at an exact tie for the lead!", list[1].k, list[2].k)
	end
	if list[2].v == list[3].v then
		return string.format("So far it looks like %s is winning! %s and %s are at an exact tie!", list[1].k, list[2].k:gsub("^%l", string.upper), list[3].k)
	end
	return string.format("So far it looks like %s is winning! Directly followed by %s!", list[1].k, list[2].k)
end

local function weightedPiece(includeQueens)
	local total = 0
	for _, p in ipairs(PIECES) do
		if includeQueens or not p[2]:find("queen") then
			total = total + p[3]
		end
	end
	local roll = math.random(total)
	for _, p in ipairs(PIECES) do
		if includeQueens or not p[2]:find("queen") then
			roll = roll - p[3]
			if roll <= 0 then
				return p
			end
		end
	end
	return PIECES[1]
end

local function giveForPoints(player, r, price, piece)
	if r.points < price then
		return string.format("You only have %d bonus points, this costs %d.", r.points, price)
	end
	r.points = r.points - price
	saveMe(player, r)
	player:addItem(piece[1], 1)
	log("%s spent %d points: %s (%d left)", player:getName(), price, piece[2], r.points)
	return nil
end

-- returns true when handled
function ColoursOfMagic.npcTalk(key, npc, player, message, npcHandler)
	local fan = FAN[key]
	if not fan then
		return false
	end
	local W = WIZARDS[fan.wizard]
	local pid = player:getId()
	local msg = message:lower()
	local topic = npcHandler:getTopic(pid)
	local r = meOf(player)
	local function say(t)
		log("%s to %s: %s", key, player:getName(), (type(t) == "table" and t[1] or t):sub(1, 90))
		npcHandler:say(t, npc, player, 100)
	end
	local isFan = joinedNow(r) and r.wizard == fan.wizard

	-- answers to a topic first
	if topic == 10 then -- exchange: which colour
		npcHandler:setTopic(pid, 0)
		local wanted = {}
		for _, c in ipairs(W.mix) do
			if MsgContains(msg, c) or MsgContains(msg, "yes") then
				wanted[#wanted + 1] = c
			end
		end
		if #wanted == 0 then
			say("Then not.")
			return true
		end
		if r.exOcc ~= currentOcc() then
			r.exOcc, r.exchanged = currentOcc(), 0
		end
		if EXCHANGE_MAX - r.exchanged <= 0 then
			say("It looks like you already exchanged enough powders to amass 10 additional bonus points, there is not enough room here for me to accept any more. Don't forget to visit me again during the wizard's next event!")
			return true
		end
		local parts, total = {}, 0
		for _, c in ipairs(wanted) do
			local room = EXCHANGE_MAX - r.exchanged
			local sets = math.min(math.floor(player:getItemCount(FULL[c]) / EXCHANGE_SET), room)
			if sets > 0 then
				player:removeItem(FULL[c], sets * EXCHANGE_SET)
				r.exchanged = r.exchanged + sets
				r.points = r.points + sets
				total = total + sets
				parts[#parts + 1] = string.format("%s %s", sets * EXCHANGE_SET == 5 and "five" or tostring(sets * EXCHANGE_SET), c)
				log("%s exchanged %d %s powders at %s: +%d points (%d/%d this event)", player:getName(), sets * EXCHANGE_SET, c, key, sets, r.exchanged, EXCHANGE_MAX)
			end
		end
		if total == 0 then
			say(string.format("You need at least %d %s or %d %s powders for a bonus point.", EXCHANGE_SET, W.mix[1], EXCHANGE_SET, W.mix[2]))
			return true
		end
		saveMe(player, r)
		say(string.format("There you go, %s coloured powders have yielded %s! Tell me if you have any more powders to exchange.", table.concat(parts, " and "), total == 1 and "an additional bonus point" or (total .. " additional bonus points")))
		return true
	elseif topic == 11 then -- luck confirm
		npcHandler:setTopic(pid, 0)
		if MsgContains(msg, "yes") then
			local piece = weightedPiece(true)
			local err = giveForPoints(player, r, PRICE_LUCK, piece)
			if err then
				say(err)
			elseif piece[2]:find("queen") then
				say(string.format("Outstanding! It's a %s, you're very lucky indeed!", piece[2]))
			else
				say(string.format("There you go: a %s!", piece[2]))
			end
		else
			say("Then not.")
		end
		return true
	elseif topic == 12 then -- select: which piece
		npcHandler:setTopic(pid, 0)
		for name, p in pairs(PIECE_BY_NAME) do
			if not name:find("queen") and msg:find(name, 1, true) then
				local err = giveForPoints(player, r, PRICE_SELECT, p)
				say(err or string.format("Here is your %s.", name))
				return true
			end
		end
		say("I don't know that figurine. Say the colour and the piece, for example 'jade knight' or 'obsidian rook'.")
		return true
	elseif topic == 13 then -- queen colour
		npcHandler:setTopic(pid, 0)
		local p = msg:find("jade", 1, true) and PIECE_BY_NAME["jade queen"] or (msg:find("obsidian", 1, true) and PIECE_BY_NAME["obsidian queen"])
		if not p then
			say("Jade or obsidian?")
			npcHandler:setTopic(pid, 13)
			return true
		end
		local err = giveForPoints(player, r, PRICE_QUEEN, p)
		say(err or string.format("Here is your %s.", p[2]))
		return true
	elseif topic == 14 then -- bonus: explain or exchange
		npcHandler:setTopic(pid, 0)
		if MsgContains(msg, "explain") then
			say({
				"These envelopes contain coloured powders you can use to colour yourself. Doing this, will yield 10 bonus points for you. ...",
				"You will receive another 10 bonus points if you find another player with the right colour for you to combine with and join one of the three wizards. ...",
				string.format("In addition to the 20 points you can gather by joining a wizard you can collect up to 10 more points by returning any coloured powders you find. I am a fan of %s, the %s wizard of %s and will accept %s and %s powders. ...", W.short, fan.wizard, W.element:gsub("^%l", string.upper), W.mix[1], W.mix[2]),
				"You can {spend} your points on Zaoan chess figurines: 5 points for a surprise figurine, 20 for one of your choice and 60 for a queen.",
			})
			return true
		end
		if not MsgContains(msg, "exchange") then
			say("Then not.")
			return true
		end
		-- falls through to "exchange"
	end

	if MsgContains(msg, "exchange") or MsgContains(msg, "chess") or MsgContains(msg, "bonus") or MsgContains(msg, "point") or MsgContains(msg, "spend") or MsgContains(msg, "luck") or MsgContains(msg, "select") or MsgContains(msg, "queen") then
		if not isFan then
			say(string.format("Mh, you are not of %s colour. Either you did not join a wizard yet or - the unthinkable - you joined a different colour! You can only claim a reward once you have joined one of the wizards.", fan.wizard))
			return true
		end
		if MsgContains(msg, "exchange") then
			say(string.format("Since I am a fan of %s, the wizard of %s, I will only accept %s and %s powders. Do you want to exchange all your %s or %s powders for bonus points?", W.short, W.element:gsub("^%l", string.upper), W.mix[1], W.mix[2], W.mix[1], W.mix[2]))
			npcHandler:setTopic(pid, 10)
		elseif MsgContains(msg, "chess") then
			if r.box then
				say("Looks like you already received your free chessbox. Yes? Oh? Still here? Well, my er... resources... are rather limited. So I can only offer one free chessbox per character, alright? I'm sorry.")
			else
				r.box = true
				saveMe(player, r)
				player:addItem(CHESS_BOX, 1)
				log("%s received the free chess box from %s", player:getName(), key)
				say("Here is your free Zaoan chess box! It will hold a full set of 32 figurines. Collect them with your bonus points.")
			end
		elseif MsgContains(msg, "luck") then
			say("For 5 points you will receive a surprise figurine of a random colour which can be anything, even the queen. Alright?")
			npcHandler:setTopic(pid, 11)
		elseif MsgContains(msg, "select") then
			say("For 20 points you may choose any figurine except the queens. Which one? Say the colour and the piece, for example 'jade knight' or 'obsidian rook'.")
			npcHandler:setTopic(pid, 12)
		elseif MsgContains(msg, "queen") then
			say("For 60 points you will receive a queen. Guaranteed and on top of that you will be able to choose the colour as well. ... Jade or obsidian?")
			npcHandler:setTopic(pid, 13)
		elseif MsgContains(msg, "spend") then
			say(string.format("You have %d bonus points. For 5 points I give you a figurine by {luck}, for 20 you may {select} one, for 60 you get a {queen}.", r.points))
		else
			say(string.format("You currently have %d bonus points to spend. You've %s your free {chess} box. Would you like me to {explain} the bonus point system or do you want to {exchange} coloured powders?", r.points, r.box and "already claimed" or "also not yet claimed"))
			npcHandler:setTopic(pid, 14)
		end
		return true
	end

	if MsgContains(msg, "status") or MsgContains(msg, "contest") and joinedNow(r) then
		if joinedNow(r) then
			say(statusText())
		else
			say("I can only tell the status of the contest to those who joined a wizard.")
		end
		return true
	end
	if MsgContains(msg, "name") then
		say(fan.lines.name)
	elseif MsgContains(msg, "job") then
		say(fan.lines.job)
	elseif MsgContains(msg, "news") then
		say(fan.lines.news)
	elseif MsgContains(msg, "wizard") or MsgContains(msg, "contest") then
		say(COMMON.wizards)
	elseif MsgContains(msg, "join") then
		say(COMMON.join)
	elseif MsgContains(msg, "fan") then
		say(fan.lines.fan)
	elseif MsgContains(msg, fan.wizard) or MsgContains(msg, "colour") or MsgContains(msg, "color") then
		say(fan.lines.own)
	elseif MsgContains(msg, "nature") then
		say(fan.lines.nature)
	elseif MsgContains(msg, "furb") or MsgContains(msg, "fun") or MsgContains(msg, "orange") then
		say(COMMON.furb)
	elseif MsgContains(msg, "fern") or MsgContains(msg, "green") then
		say(COMMON.fern)
	elseif MsgContains(msg, "feiz") or MsgContains(msg, "power") or MsgContains(msg, "violet") then
		say(COMMON.feiz)
	elseif MsgContains(msg, "powder") then
		say(COMMON.powder)
	elseif MsgContains(msg, "envelope") then
		say(COMMON.envelopes)
	else
		return false
	end
	return true
end

-- -----------------------------------------------------------------------------------------
-- End of the contest, login message
-- -----------------------------------------------------------------------------------------
local function settle(ctx)
	local w = getWorld()
	if ctx and ctx.occ and w.occ ~= ctx.occ then
		w = { occ = ctx.occ, orange = 0, green = 0, violet = 0 }
	end
	local best, bestV, tie = "", -1, false
	for _, k in ipairs(WIZARD_ORDER) do
		local v = tonumber(w[k]) or 0
		if v > bestV then
			best, bestV, tie = k, v, false
		elseif v == bestV then
			tie = true
		end
	end
	w.winner = (bestV > 0 and not tie) and best or ""
	w.endTs = os.time()
	local until_ = ctx and ctx.rewardUntil or 0
	w.rewardUntil = (until_ and until_ > os.time()) and until_ or (os.time() + 7 * 86400)
	setWorld(w)
	log("ended: orange=%d green=%d violet=%d -> %s until %s", tonumber(w.orange) or 0, tonumber(w.green) or 0, tonumber(w.violet) or 0, w.winner ~= "" and w.winner or "no winner", AnnualEvents.formatTime(w.rewardUntil))
	if w.winner ~= "" then
		Game.broadcastMessage(WIZARDS[w.winner].win, MESSAGE_EVENT_ADVANCE)
	else
		Game.broadcastMessage("The three wizards could not agree on a winner. No colour won the contest.", MESSAGE_EVENT_ADVANCE)
	end
	return w
end

local login = CreatureEvent("AnnualColoursOfMagicLogin")
function login.onLogin(player)
	local wiz, w = rewardWizard()
	-- the win message on the first reward day only (CM, 24.09.2012)
	if wiz and os.time() < (tonumber(w.endTs) or 0) + 86400 then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, WIZARDS[wiz].win)
		log("login message to %s: %s wins", player:getName(), wiz)
	end
	return true
end
login:register()

-- -----------------------------------------------------------------------------------------
-- Calendar hooks
-- -----------------------------------------------------------------------------------------
AnnualEvents.register(ID, {
	npcs = {
		{ name = "Nathaniel", pos = { x = 32953, y = 32054, z = 6 } },
		{ name = "Friedolin", pos = { x = 32342, y = 31794, z = 7 } },
		{ name = "Paulette", pos = { x = 32399, y = 32215, z = 7 } },
	},
	onStart = function(ctx)
		setWorld({ occ = ctx.occ, orange = 0, green = 0, violet = 0, winner = "", endTs = 0, rewardUntil = 0 })
		Game.broadcastMessage("The Three Wizards send their regards! You, the people of Tibia, have been chosen to take part in a unique magical contest.", MESSAGE_EVENT_ADVANCE)
		log("started occurrence %s, ends %s, rewards until %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs), AnnualEvents.formatTime(ctx.rewardUntil))
	end,
	onEnd = function(ctx)
		settle(ctx)
	end,
})

-- -----------------------------------------------------------------------------------------
-- /event (lib/command.lua): info, areas (the NPCs), test actions
-- -----------------------------------------------------------------------------------------
local function act(usage, run)
	return { usage = usage, run = run }
end

-- read by the GM test actions
AnnualEvents.internals.colours_of_magic = {
	currentOcc = currentOcc,
	meOf = meOf,
	saveMe = saveMe,
	joinedNow = joinedNow,
	getWorld = getWorld,
	setWorld = setWorld,
	runningWorld = runningWorld,
	rewardWizard = rewardWizard,
	act = act,
	ID = ID,
	ENVELOPE = ENVELOPE,
	LETTER = LETTER,
	FULL = FULL,
	USED = USED,
	WIZARDS = WIZARDS,
	CHESS_BOX = CHESS_BOX,
	PIECES = PIECES,
	STATS = STATS,
}
