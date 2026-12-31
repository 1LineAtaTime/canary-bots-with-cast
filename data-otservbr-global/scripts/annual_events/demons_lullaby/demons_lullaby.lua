--[[
	Demon's Lullaby (May 7 -> May 14, rewards until May 21)

	Official behaviour (Demon's Lullaby, the official Demon's Lullaby quest details, "Demon Infant",
	"Demon Mother"):
	  * The Demon Mother in the Jakundaf Desert (32633,32121,7) hands each character one Demon
	    Infant ("challenge" -> "yes"). It is bound to that character.
	  * Use the infant to hear its wish; it stays attentive for 15 s, then cries again. While it is
	    attentive, fulfil the wish (use it on a creature / item / place, feed it, use a tool on it).
	    A fulfilled wish puts it to sleep for 20 hours; use it after that to wake it.
	  * 6 fulfilled wishes: use it once more and it is pleased. Bring it back to the Demon Mother
	    ("baby" -> "yes") before the May 14 server save: a random baby demon doll, the achievements
	    Baby Sitter and I Did My Part, Nanny from Hell after 5 years.
	  * At least 500 infants returned on the world by May 14: +50 % experience until May 21, and
	    the login message "Your world has pleased the demon mother. Your experience gain is
	    increased!"; otherwise "The demon mother is disappointed. ...".
	  * An infant used after the event: "The baby returned to its mother." and it is gone.

	Numbers the official data does not give:
	  * Food until satisfied (dragon ham, worms, mouldy cheese, wheat): random 1..7 per wish.
	    Players report 1 and 7 worms (player reports 2014/2016);
	    nothing exists for the others. DEFAULT, marked.
	  * Fishing-rod pulls until the stomach is empty: random 1..4, each pull one of the five items
	    official lists, uniformly. Not published anywhere. DEFAULT, marked.
	  * Neglect: no per-infant timeout (a community Q&A: a wish stays open until the event ends).
	  * The world goal 500 is the community manager's 2019 hint (an official announcement).

	Item states (items.xml): 12178 awake (crying), 12179 greedy (attentive), 12180 sleeping,
	12181 pleased, 12182 wants to kiss (attentive with a kiss wish).

	State
	  player KV `demons_lullaby`/`baby` = { occ, got, returned, points, wish, left, sleepUntil,
	    attentiveUntil }   (points belong to the character, the official data 2011)
	  player KV `demons_lullaby`/`years` = number of years the character returned a pleased infant
	  world KV `demons_lullaby`/`world` = { occ, returned, result, rewardUntil }
	The infant carries the owner's guid in the custom attribute `dl_owner`.

	Use vs use-with (appearances.dat): the awake, sleeping and pleased infants are plain "usable";
	the attentive ones (12179 greedy, 12182 kiss) are "multiuse", so while it listens the next use
	is a use-with: on a creature, an item, the food (worms and mouldy cheese cannot be used on
	anything themselves), or on yourself / the ground for a place wish. Fishing rod and hammers are
	multiuse tools used on the infant: hooks (one guarded line each) in data-otservbr-global and data-canary
	fishing.lua and data-otservbr-global hammer.lua; the wooden hammer gets its own action here.

	GM: /event info|start|stop demons_lullaby; test actions `/event <action> demons_lullaby [args]`: reset |
	    wish <key|n> | left <n> | wake | returned <n>
]]

local function eventLog(fmt, ...)
	logger.info("[Annual Events] {}", string.format(fmt, ...))
end

local function eventWarn(fmt, ...)
	logger.warn("[Annual Events] {}", string.format(fmt, ...))
end

local ID = "demons_lullaby"

local AWAKE, GREEDY, SLEEPING, PLEASED, KISS = 12178, 12179, 12180, 12181, 12182
local INFANTS = { [AWAKE] = true, [GREEDY] = true, [SLEEPING] = true, [PLEASED] = true, [KISS] = true }
local OWNER_ATTR = "dl_owner"

local WISHES_NEEDED = 6
local SLEEP_SECS = 20 * 3600
-- test tunables (/event sleep demons_lullaby <secs>, until restart); the live value is always SLEEP_SECS
local TUNE = { sleepSecs = SLEEP_SECS }
local ATTENTIVE_SECS = 15
local FEED_MIN, FEED_MAX = 1, 7 -- DEFAULT (see header)
local PULLS_MIN, PULLS_MAX = 1, 4 -- DEFAULT (see header)
local WORLD_GOAL = 500
local EXP_BONUS_PCT = 50

local DOLLS = { 12575, 12576, 12577, 12578, 30362, 30363, 30364 } -- Whinona, Meandi, Impward, Evilina, Badbara, Tearesa, Cryana
local STOMACH = { 3119, 3105, 3121, 3114, 3123 } -- broken sword, dirty fur, torn book, skull, worn leather boots

local MOTHER_POS = { x = 32633, y = 32121, z = 7 }

local WON, LOST = 1, 2

-- Places (boxes x1,y1,x2,y2,z1,z2; from the base map, .work/map dumper)
local VENORE_SHIPS = { 32897, 32008, 32967, 32027, 5, 6 } -- the ship decks at Venore harbour (Captain Fearless at 32957,32021,6)
local DRACONIA = { 32765, 31547, 32835, 31625, 0, 15 } -- the island's land tiles span 32770-32829 / 31552-31620
local SANTA_HOUSE = { 31943, 31705, 31955, 31717, 6, 7 } -- around the entrance (31949,31711,6), Ruprecht at 31953,31718,7

--[[ Wishes: the official Demon's Lullaby quest details, Tasks table.
	kind  feed    = the infant eats `item`(s) (infant used on them, or them used on it), `left` times
	      tool    = a tool used on the infant (`tools`), `pulls` times for the fishing rod
	      creature= the infant used on a living creature named in `names`
	      item    = the infant used on a map / inventory item whose name is in `names`
	      kiss    = the infant used on another Demon Infant
	      place   = the infant used (plain) while standing at a place (`at`) ]]
local WISHES = {
	{ key = "ham", kind = "feed", items = { [3583] = true }, say = "Me hungry! Wanna eat draagoon haaam!", ok = "BURP!", fx = CONST_ME_DRAWBLOOD },
	{ key = "firefly", kind = "item", names = { ["firefly"] = true }, say = "Me wanna eat a firefly!", ok = "<KNARSH> Hmmnjamjamjam!", fx = CONST_ME_ENERGYHIT },
	{ key = "worms", kind = "feed", items = { [3492] = true }, say = "Me wanna eat many, many worms!", ok = "Hmmm. Tis waz goood!", fx = CONST_ME_ENERGYHIT },
	{ key = "sheep", kind = "creature", names = { ["black sheep"] = true }, say = "Me very hungry much! Me want eat black zeehp!", ok = "MAAEE...urkks <CHOMP>", fx = CONST_ME_DRAWBLOOD },
	{ key = "cheese", kind = "feed", items = { [3120] = true }, say = "Me wanna mouldy cheeeeze!", ok = "<FART> Oopsi! Hehe!", fx = CONST_ME_POISONAREA },
	{ key = "stomach", kind = "tool", tools = { [3483] = true }, pulls = true, say = "Waaah! Me ztomach hurtz! Waaah! Make it better! Get out whatz hurtz zomehow!", ok = "BUURRRP! Uhh! Iz much better now!", fx = CONST_ME_POISONAREA },
	{ key = "kissbaby", kind = "kiss", say = "Me wanna kizz another demon baby", ok = "SSSMACK", fx = CONST_ME_HEARTS },
	{ key = "kissdragon", kind = "creature", names = { ["dragon"] = true, ["dragon hatchling"] = true }, say = "Me wanna kizz draaaagooon!", ok = "Draagooon hot kizzer! Hehehe!", fx = CONST_ME_HEARTS, kissing = true },
	{ key = "kissdevil", kind = "creature", names = { ["fire devil"] = true }, say = "Me wanna kizz fire devil!", ok = "He mean an nazty! Me wanna become like him one day!", fx = CONST_ME_HEARTS, kissing = true },
	{ key = "lava", kind = "place", at = "lava", say = "Me stinky! Me needing lava bath!", ok = "YIPIEE! Tiz waz hot!", fx = CONST_ME_FIREAREA },
	{ key = "pacifier", kind = "tool", tools = { [3460] = true, [3459] = true }, say = "Muuuhaaahaa! Me wanna my pacifier!", ok = "WHOMP", fx = CONST_ME_STUN },
	{ key = "ship", kind = "place", at = "ship", say = "Me wanne zee big zhip in Venore!", ok = "UHH! Me zeazick! <vomits> Zoooory!", fx = CONST_ME_POISONAREA },
	{ key = "draconia", kind = "place", at = "draconia", say = "Me wanna see draaagons isle! Where old draaagons go.", ok = "Phew! Dead draagoon stinky like demonic diapers after week!", fx = CONST_ME_POFF },
	{ key = "emperor", kind = "creature", names = { ["emperor kruzak"] = true }, say = "Me wanna zee emperor of lil' dwarfz!", ok = "Oooh! Look! He iz almozt az lil' az me!!", fx = CONST_ME_HEARTS },
	{ key = "santa", kind = "place", at = "santa", say = "Me wanna see house of saaantaaa!", ok = "Whoooo! Santa nize houz! Me will be good lil demon ziz year.", fx = CONST_ME_HEARTS },
	{ key = "beer", kind = "item", names = { ["beer cask"] = true }, say = "Me thirzty. Me wanna drink a keg of beer!", ok = "BUUuuuuURRRrrrrRRP!", fx = CONST_ME_STUN },
	{ key = "drum", kind = "item", names = { ["war drum"] = true }, say = "Me wanna make muzic! Me wanna play waaaahdrum!", ok = "WOOOMBA! WHOMMEL! WOOOOMBABABA!", fx = CONST_ME_ENERGYHIT },
	{ key = "sand", kind = "place", at = "sand", say = "Me wanna play in zaaand! Finding treazure, building caztlez!", ok = "Oh look! Me foundz bug!", fx = CONST_ME_POFF },
	{ key = "wheat", kind = "feed", items = { [3653] = true }, ripeWheat = true, say = "Meee wanne eat wheat!", ok = "BURP!", fx = CONST_ME_POFF },
	{ key = "snow", kind = "place", at = "snow", say = "Me wanna lick some snooow!", ok = "Hmmm! Taz zo cool!", fx = CONST_ME_BUBBLES },
}
local WISH_BY_KEY = {}
for i, w in ipairs(WISHES) do
	w.index = i
	WISH_BY_KEY[w.key] = w
end

DEMONS_LULLABY_STATS = DEMONS_LULLABY_STATS or { given = 0, wishes = 0, returned = 0 }
local STATS = DEMONS_LULLABY_STATS

local function log(fmt, ...)
	eventLog("demons_lullaby: " .. fmt, ...)
end

-- -----------------------------------------------------------------------------------------
-- State
-- -----------------------------------------------------------------------------------------
local function currentOcc()
	local w = AnnualEvents.window(ID)
	return w and w.occ or 0
end

local function babyOf(player)
	local rec = player:kv():scoped(ID):get("baby")
	local occ = currentOcc()
	if type(rec) ~= "table" or rec.occ ~= occ then
		rec = { occ = occ, got = false, returned = false, points = 0, wish = 0, left = 0, sleepUntil = 0, attentiveUntil = 0 }
	end
	return rec
end

local function saveBaby(player, rec)
	player:kv():scoped(ID):set("baby", rec)
end

local function worldKv()
	return kv.scoped(ID)
end

local function getWorld()
	local w = worldKv():get("world")
	if type(w) ~= "table" then
		w = { occ = 0, returned = 0, result = 0, rewardUntil = 0 }
	end
	return w
end

local function setWorld(w)
	worldKv():set("world", w)
end

-- the world record of the running occurrence (a new occurrence starts at 0)
local function runningWorld()
	local w = getWorld()
	local occ = currentOcc()
	if occ ~= 0 and w.occ ~= occ then
		w = { occ = occ, returned = 0, result = 0, rewardUntil = 0 }
		setWorld(w)
	end
	return w
end

local function rewardActive(now)
	local w = getWorld()
	now = now or os.time()
	return tonumber(w.result) == WON and now < (tonumber(w.rewardUntil) or 0), w
end

-- -----------------------------------------------------------------------------------------
-- Places
-- -----------------------------------------------------------------------------------------
local function inBox(pos, b)
	return pos.x >= b[1] and pos.x <= b[3] and pos.y >= b[2] and pos.y <= b[4] and pos.z >= b[5] and pos.z <= b[6]
end

local function groundName(pos)
	local tile = Tile(pos)
	local ground = tile and tile:getGround()
	return ground and ItemType(ground:getId()):getName():lower() or ""
end

local function tileHasName(pos, name)
	local tile = Tile(pos)
	if not tile then
		return false
	end
	local ground = tile:getGround()
	if ground and ItemType(ground:getId()):getName():lower() == name then
		return true
	end
	for _, it in ipairs(tile:getItems() or {}) do
		if ItemType(it:getId()):getName():lower() == name then
			return true
		end
	end
	return false
end

local PLACES = {
	-- "Stand directly next to a Lava tile": any of the 8 neighbours carries lava
	lava = function(pos)
		for dx = -1, 1 do
			for dy = -1, 1 do
				if (dx ~= 0 or dy ~= 0) and tileHasName(Position(pos.x + dx, pos.y + dy, pos.z), "lava") then
					return true
				end
			end
		end
		return false
	end,
	ship = function(pos)
		return inBox(pos, VENORE_SHIPS)
	end,
	draconia = function(pos)
		return inBox(pos, DRACONIA)
	end,
	santa = function(pos)
		return inBox(pos, SANTA_HOUSE)
	end,
	sand = function(pos)
		return groundName(pos) == "sand"
	end,
	snow = function(pos)
		return groundName(pos) == "snow"
	end,
}

-- -----------------------------------------------------------------------------------------
-- The infant
-- -----------------------------------------------------------------------------------------
local function isItem(thing)
	return type(thing) == "userdata" and thing.isItem and thing:isItem() or false
end

local function isCreature(thing)
	return type(thing) == "userdata" and thing.isCreature and thing:isCreature() or false
end

local function ownerOf(item)
	return tonumber(item:getCustomAttribute(OWNER_ATTR)) or 0
end

local function babySay(player, text)
	player:say(text, TALKTYPE_MONSTER_SAY)
end

local function findInfant(player)
	for id in pairs(INFANTS) do
		local it = player:getItemById(id, true)
		if it and ownerOf(it) == player:getGuid() then
			return it
		end
	end
	return nil
end

local function attentive(rec, now)
	return rec.wish ~= 0 and (tonumber(rec.attentiveUntil) or 0) > (now or os.time())
end

local function startAttention(player, item, rec)
	local wish = WISHES[rec.wish]
	local now = os.time()
	rec.attentiveUntil = now + ATTENTIVE_SECS
	saveBaby(player, rec)
	item:transform(wish.kind == "kiss" and KISS or GREEDY)
	babySay(player, wish.say)
	log("%s's infant is attentive: wish %s", player:getName(), wish.key)
	-- after 15 s it cries again: back to the awake (crying) look, the wish is kept
	local pid, token = player:getId(), rec.attentiveUntil
	addEvent(function()
		local p = Player(pid)
		if not p then
			return
		end
		local r = babyOf(p)
		if (tonumber(r.attentiveUntil) or 0) ~= token or r.wish == 0 then
			return
		end
		local it = findInfant(p)
		if it and (it:getId() == GREEDY or it:getId() == KISS) then
			it:transform(AWAKE)
		end
	end, ATTENTIVE_SECS * 1000)
end

local function fulfil(player, item, rec, wish)
	rec.points = (tonumber(rec.points) or 0) + 1
	rec.wish, rec.left, rec.attentiveUntil = 0, 0, 0
	-- the 6th wish: no sleep, the next use makes it pleased (use it once more)
	rec.sleepUntil = rec.points >= WISHES_NEEDED and os.time() or (os.time() + TUNE.sleepSecs)
	saveBaby(player, rec)
	STATS.wishes = STATS.wishes + 1
	item:transform(SLEEPING)
	babySay(player, wish.ok)
	player:getPosition():sendMagicEffect(wish.fx)
	log("wish %s fulfilled by %s (%d/%d)", wish.key, player:getName(), rec.points, WISHES_NEEDED)
	return true
end

-- one bite / pull of a counted wish; true when the wish is done
local function countDown(rec, wish)
	if (tonumber(rec.left) or 0) <= 0 then
		rec.left = wish.pulls and math.random(PULLS_MIN, PULLS_MAX) or math.random(FEED_MIN, FEED_MAX)
	end
	rec.left = rec.left - 1
	return rec.left <= 0
end

-- returns the active wish when the player may act on it now, or nil after explaining why not
local function readyWish(player, item, rec)
	if not EventsScheduler.isActive(ID) then
		return nil
	end
	if ownerOf(item) ~= player:getGuid() then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "This is not your demon baby.")
		return nil
	end
	if not attentive(rec) then
		local id = item:getId()
		if (id == GREEDY or id == KISS) and rec.wish ~= 0 then
			-- an attentive-looking infant whose 15 s ran out (relog, a restart): it can only be
			-- used "with" something, so that use makes it listen again
			startAttention(player, item, rec)
			return nil
		end
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The baby is not paying attention. Use it first to hear what it wants.")
		return nil
	end
	return WISHES[rec.wish]
end

-- a feed item, a tool or another target used together with the infant (either direction)
local function useOn(player, infant, target)
	local rec = babyOf(player)
	local wish = readyWish(player, infant, rec)
	if not wish then
		return true
	end
	local now = os.time()
	-- "stand on sand and use the infant (on the sand)": a place wish counts whatever the target
	if wish.kind == "place" and PLACES[wish.at](player:getPosition()) then
		return fulfil(player, infant, rec, wish)
	end
	if isCreature(target) then
		if wish.kind == "creature" and not target:isPlayer() and wish.names[target:getName():lower()] then
			return fulfil(player, infant, rec, wish)
		end
	elseif isItem(target) then
		local tid = target:getId()
		if wish.kind == "feed" and wish.items[tid] then
			if wish.ripeWheat then
				target:transform(3651)
				target:decay()
			else
				target:remove(1)
			end
			player:getPosition():sendMagicEffect(wish.fx)
			if countDown(rec, wish) then
				return fulfil(player, infant, rec, wish)
			end
			rec.attentiveUntil = now + ATTENTIVE_SECS
			saveBaby(player, rec)
			babySay(player, "More! Me wants more!")
			log("%s fed the infant (%s), %d left", player:getName(), wish.key, rec.left)
			return true
		elseif wish.kind == "tool" and wish.tools[tid] then
			if wish.pulls then
				player:addItem(STOMACH[math.random(#STOMACH)], 1, true)
				player:getPosition():sendMagicEffect(wish.fx)
				if not countDown(rec, wish) then
					rec.attentiveUntil = now + ATTENTIVE_SECS
					saveBaby(player, rec)
					babySay(player, "Glglgl!")
					log("%s pulled something out of the infant, %d left", player:getName(), rec.left)
					return true
				end
			end
			return fulfil(player, infant, rec, wish)
		elseif wish.kind == "item" and wish.names[ItemType(tid):getName():lower()] then
			return fulfil(player, infant, rec, wish)
		elseif wish.kind == "kiss" and INFANTS[tid] and target ~= infant then
			return fulfil(player, infant, rec, wish)
		end
	end
	babySay(player, "Bah! Me findz no-ting fun! Booooring!")
	log("%s: wrong target for wish %s", player:getName(), wish.key)
	return true
end

local function returnedToMother(player, item)
	item:remove()
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The baby returned to its mother.")
	log("%s used an infant outside the event: removed", player:getName())
	return true
end

local infant = Action()

function infant.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not EventsScheduler.isActive(ID) then
		return returnedToMother(player, item)
	end
	-- a plain use passes a placeholder table as target (uid 0); use-with passes the thing
	if (isItem(target) or isCreature(target)) and not (isItem(target) and target == item) then
		return useOn(player, item, target)
	end
	if ownerOf(item) ~= player:getGuid() then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "This is not your demon baby.")
		return true
	end
	local rec = babyOf(player)
	local now = os.time()
	local id = item:getId()
	if id == PLEASED then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The baby seems pleased. Return it to its mother.")
		return true
	end
	if id == SLEEPING then
		if now < (tonumber(rec.sleepUntil) or 0) then
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "Psht! The little beast is still sleeping!")
			return true
		end
		if (tonumber(rec.points) or 0) >= WISHES_NEEDED then
			item:transform(PLEASED)
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The baby seems pleased. Return it to its mother.")
			log("infant of %s is pleased", player:getName())
			return true
		end
		item:transform(AWAKE)
		babySay(player, "Ugiugi!")
		return true
	end
	-- awake (crying) or attentive
	if attentive(rec, now) then
		local wish = WISHES[rec.wish]
		if wish.kind == "place" and PLACES[wish.at](player:getPosition()) then
			return fulfil(player, item, rec, wish)
		end
	end
	if rec.wish == 0 then
		rec.wish = math.random(#WISHES)
		rec.left = 0
		log("%s's infant wishes '%s'", player:getName(), WISHES[rec.wish].key)
	end
	startAttention(player, item, rec)
	return true
end

for id in pairs(INFANTS) do
	infant:id(id)
end
infant:allowFarUse(true)
infant:register()

-- the wooden hammer has no action of its own (the hammer 3460 goes through hammer.lua's hook)
local woodenHammer = Action()
function woodenHammer.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if isItem(target) and INFANTS[target:getId()] then
		return useOn(player, target, item)
	end
	return false
end
woodenHammer:id(3459)
woodenHammer:register()

-- -----------------------------------------------------------------------------------------
-- Public API (Demon Mother NPC, stock-script hooks)
-- -----------------------------------------------------------------------------------------
DemonsLullaby = {}

-- a tool used on an infant (fishing.lua, hammer.lua). true = handled.
function DemonsLullaby.onToolUse(player, tool, target)
	if not isItem(target) or not INFANTS[target:getId()] then
		return false
	end
	if not EventsScheduler.isActive(ID) then
		return false
	end
	return useOn(player, target, tool)
end

function DemonsLullaby.active()
	return EventsScheduler.isActive(ID)
end

-- "challenge" -> "yes": ok, text
function DemonsLullaby.give(player)
	if not EventsScheduler.isActive(ID) then
		return false, "My darlings are fine without you."
	end
	local rec = babyOf(player)
	if rec.returned then
		return false, "You already brought one of my darlings back. Leave the others to your friends."
	end
	if rec.got then
		return false, "You already care for one of my babies. You can only care for one baby at a time."
	end
	local item = player:addItem(AWAKE, 1)
	if not item then
		return false, "You can't carry my baby. Make some room first."
	end
	item:setCustomAttribute(OWNER_ATTR, player:getGuid())
	rec.got, rec.points, rec.wish, rec.left, rec.sleepUntil, rec.attentiveUntil = true, 0, 0, 0, 0, 0
	saveBaby(player, rec)
	STATS.given = STATS.given + 1
	log("infant given to %s", player:getName())
	return true, "Uh ... Uhm ... Really? Fabulous! Here we go! Take care! It is now bound to YOU, so don't try to swap it with another baby. My magic will prevent that and return it to you!"
end

-- n more pleased infants back with their mother: returns the world record
function DemonsLullaby.addReturned(n)
	local w = runningWorld()
	w.returned = (tonumber(w.returned) or 0) + n
	setWorld(w)
	STATS.returned = STATS.returned + n
	return w
end

-- "baby" -> "yes": ok, text
function DemonsLullaby.giveBack(player)
	if not EventsScheduler.isActive(ID) then
		return false, "Too late, meatbag."
	end
	local item = player:getItemById(PLEASED, true)
	if not item or ownerOf(item) ~= player:getGuid() then
		return false, "This is not one of my cheery darlings. Come back when it is pleased."
	end
	local rec = babyOf(player)
	item:remove()
	rec.returned = true
	saveBaby(player, rec)
	local doll = DOLLS[math.random(#DOLLS)]
	player:addItem(doll, 1)
	player:addAchievement("Baby Sitter")
	if not player:hasAchievement("I Did My Part") then
		player:addAchievement("I Did My Part")
	end
	local years = (tonumber(player:kv():scoped(ID):get("years")) or 0) + 1
	player:kv():scoped(ID):set("years", years)
	if years >= 5 then
		player:addAchievement("Nanny from Hell")
	end
	local w = DemonsLullaby.addReturned(1)
	log("pleased infant returned by %s (world %d/%d, years %d, doll %s)", player:getName(), w.returned, WORLD_GOAL, years, ItemType(doll):getName())
	return true, "Brilliant! Your world might actually avert my wrath. We will see. To remind you of these cheerful days I'll hand you a magical simulacrum of one of my children!"
end

-- -----------------------------------------------------------------------------------------
-- World reward: +50 % experience until May 21, login messages
-- -----------------------------------------------------------------------------------------
local exp = EventCallback("AnnualDemonsLullabyExp")

function exp.playerOnGainExperience(player, target, gained, rawExp)
	if target and not target:isPlayer() and rewardActive() then
		return gained + math.floor(gained * EXP_BONUS_PCT / 100)
	end
	return gained
end

exp:register()

local function resultMessage(w)
	if tonumber(w.result) == WON then
		return "Your world has pleased the demon mother. Your experience gain is increased!"
	end
	return "The demon mother is disappointed. You were not able to help her with all of her babies."
end

local login = CreatureEvent("AnnualDemonsLullabyLogin")

function login.onLogin(player)
	for _, id in ipairs({ GREEDY, KISS }) do
		local it = player:getItemById(id, true)
		if it and ownerOf(it) == player:getGuid() then
			it:transform(AWAKE)
		end
	end
	local w = getWorld()
	if (tonumber(w.result) or 0) ~= 0 and os.time() < (tonumber(w.rewardUntil) or 0) and not EventsScheduler.isActive(ID) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, resultMessage(w))
		log("login message to %s: %s", player:getName(), resultMessage(w))
	end
	return true
end

login:register()

local function settle(ctx)
	-- onEnd runs when the public record may already describe the NEXT occurrence: settle the
	-- world record of the occurrence that ended (ctx.occ), never a fresh one
	local w = getWorld()
	if ctx and ctx.occ and w.occ ~= ctx.occ then
		w = { occ = ctx.occ, returned = 0, result = 0, rewardUntil = 0 }
	end
	w.result = (tonumber(w.returned) or 0) >= WORLD_GOAL and WON or LOST
	local until_ = ctx and ctx.rewardUntil or 0
	w.rewardUntil = (until_ and until_ > os.time()) and until_ or (os.time() + 7 * 86400)
	setWorld(w)
	log("ended: %d/%d infants returned -> %s until %s", tonumber(w.returned) or 0, WORLD_GOAL, w.result == WON and "WON (+50 percent experience)" or "LOST", AnnualEvents.formatTime(w.rewardUntil))
	Game.broadcastMessage(resultMessage(w), MESSAGE_EVENT_ADVANCE)
	return w
end

-- -----------------------------------------------------------------------------------------
-- Calendar hooks
-- -----------------------------------------------------------------------------------------
AnnualEvents.register(ID, {
	npcs = {
		{ name = "Demon Mother", pos = MOTHER_POS },
	},
	onStart = function(ctx)
		local w = { occ = ctx.occ, returned = 0, result = 0, rewardUntil = 0 }
		setWorld(w)
		Game.broadcastMessage("A demon mother has appeared in the Jakundaf Desert. She needs babysitters!", MESSAGE_EVENT_ADVANCE)
		log("started occurrence %s, ends %s, rewards until %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs), AnnualEvents.formatTime(ctx.rewardUntil))
	end,
	onEnd = function(ctx)
		settle(ctx)
	end,
})

-- -----------------------------------------------------------------------------------------
-- /event (lib/command.lua): info, areas, test actions
-- -----------------------------------------------------------------------------------------
local function act(usage, run)
	return { usage = usage, run = run }
end

-- read by the GM test actions
AnnualEvents.internals.demons_lullaby = {
	babyOf = babyOf,
	saveBaby = saveBaby,
	getWorld = getWorld,
	setWorld = setWorld,
	runningWorld = runningWorld,
	rewardActive = rewardActive,
	attentive = attentive,
	act = act,
	ID = ID,
	INFANTS = INFANTS,
	WISHES_NEEDED = WISHES_NEEDED,
	WORLD_GOAL = WORLD_GOAL,
	MOTHER_POS = MOTHER_POS,
	WISHES = WISHES,
	WISH_BY_KEY = WISH_BY_KEY,
	STATS = STATS,
	TUNE = TUNE,
	SLEEP_SECS = SLEEP_SECS,
}
