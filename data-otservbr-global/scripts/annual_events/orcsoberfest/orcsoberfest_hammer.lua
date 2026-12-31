-- Orcsoberfest: Hammerschlagen, the Super Casks and the beer mug.
-- Uses the Orcsoberfest table of orcsoberfest.lua at run time.
--
-- Official behaviour:
--   * Using Super Casks makes you drunk; enough casks in a short time make you Superdrunk. Superdrunk, use
--     one of the Nailing Beams: 5 festive points, 3 times, then a 30-minute cooldown. Superdrunkenness only
--     lasts for some seconds. Being pushed does not make you misstep (engine behaviour).
--   * Super Cask (31929, 32007): a tap appears after use and the cask cannot be used for a few seconds
--     (Empty Super Cask 31957, 32008); an empty beer mug can be filled in it. Beer Mug (32072): using it
--     makes you drunk.
--   * A Dwarven Ring does not remove Superdrunk; "Superdrunk!" when the casks have done their work.
--   * "Klonk! All in!" over the player and "Earned 5 festive points.". Nailing Beam (31958, 31959): 31959
--     is the beam with the nails down.
--
-- Superdrunk is kept by this script (a timestamp per player), with an ordinary drunk condition for the
-- stumbling; so a Dwarven Ring, which only blocks the condition, changes nothing in the game.
--
-- Own defaults (not published): 3 sips within 20 s make you Superdrunk; Superdrunk lasts 20 s; one sip =
-- drunk 30 s (as the Beer Barrel furniture); a cask is empty for 5 s; a beam stays nailed down for 10 s; the
-- sip / not-drunk-enough / cooldown lines.
local ID = "orcsoberfest"
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local CASK = { [31929] = 31957, [32007] = 32008 } -- full -> empty
local EMPTY = { [31957] = 31929, [32008] = 32007 }
local BEAM, BEAM_DOWN = 31958, 31959
local EMPTY_MUG, BEER_MUG = 32071, 32072

local H = {
	sipsForSuper = 3,
	sipWindow = 20,
	superSeconds = 20,
	drunkSeconds = 30,
	caskEmptySeconds = 5,
	beamDownSeconds = 10,
	points = 5,
	rounds = 3,
	cooldown = 30 * 60,
}
O.HAMMER = H

-- per player: { sips = { t1, t2, ... }, superUntil = ts }
ORCSOBERFEST_DRINK = ORCSOBERFEST_DRINK or {}
local DRINK = ORCSOBERFEST_DRINK

local function drunk(player, seconds)
	local c = Condition(CONDITION_DRUNK)
	c:setParameter(CONDITION_PARAM_TICKS, seconds * 1000)
	player:addCondition(c)
end

function O.isSuperdrunk(player)
	local d = DRINK[player:getGuid()]
	return d ~= nil and (d.superUntil or 0) > os.time()
end

-- test hook: make a player Superdrunk now
function O.makeSuperdrunk(player)
	local d = DRINK[player:getGuid()] or { sips = {} }
	DRINK[player:getGuid()] = d
	d.superUntil = os.time() + H.superSeconds
	d.sips = {}
	drunk(player, H.superSeconds)
end

local function refill(pos, emptyId, fullId)
	local tile = Tile(pos)
	local item = tile and tile:getItemById(emptyId)
	if item then
		item:transform(fullId)
	end
end

local function sip(player, cask)
	local now = os.time()
	local guid = player:getGuid()
	local d = DRINK[guid] or { sips = {} }
	DRINK[guid] = d
	local kept = {}
	for _, t in ipairs(d.sips) do
		if now - t < H.sipWindow then
			kept[#kept + 1] = t
		end
	end
	kept[#kept + 1] = now
	d.sips = kept
	local pos = cask:getPosition()
	local emptyId = CASK[cask:getId()]
	local fullId = cask:getId()
	cask:transform(emptyId)
	addEvent(refill, H.caskEmptySeconds * 1000, Position(pos.x, pos.y, pos.z), emptyId, fullId)
	pos:sendMagicEffect(CONST_ME_WATERSPLASH)
	if #kept >= H.sipsForSuper then
		d.superUntil = now + H.superSeconds
		d.sips = {}
		drunk(player, H.superSeconds)
		player:say("Superdrunk!", TALKTYPE_MONSTER_SAY)
		log("%s is superdrunk", player:getName())
	else
		drunk(player, H.drunkSeconds)
		player:say("Hicks!", TALKTYPE_MONSTER_SAY)
		log("%s took a sip from a super cask (%d/%d)", player:getName(), #kept, H.sipsForSuper)
	end
end

local cask = Action()

function cask.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local id = item:getId()
	if EMPTY[id] then
		player:sendTextMessage(MESSAGE_FAILURE, "The cask is empty. Wait until the orgers have refilled it.")
		log("%s at an empty super cask", player:getName())
		return true
	end
	sip(player, item)
	return true
end

for full, empty in pairs(CASK) do
	cask:id(full, empty)
end
cask:register()

-- the empty beer mug used on a super cask -> a beer mug; the beer mug drunk -> the empty mug
local mug = Action()

function mug.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if item:getId() == EMPTY_MUG then
		if not target or not target.getId or not CASK[target:getId()] then
			return false
		end
		item:transform(BEER_MUG)
		toPosition:sendMagicEffect(CONST_ME_WATERSPLASH)
		log("%s filled a beer mug", player:getName())
		return true
	end
	item:transform(EMPTY_MUG)
	drunk(player, H.drunkSeconds)
	player:say("Hicks!", TALKTYPE_MONSTER_SAY)
	log("%s drank a beer mug", player:getName())
	return true
end

mug:id(EMPTY_MUG, BEER_MUG)
mug:register()

-- -----------------------------------------------------------------------------------------
-- Nailing beams
-- -----------------------------------------------------------------------------------------
local function kv(player)
	return player:kv():scoped(ID):scoped("hammer")
end

local function beamUp(pos)
	local tile = Tile(pos)
	local item = tile and tile:getItemById(BEAM_DOWN)
	if item then
		item:transform(BEAM)
	end
end

local beam = Action()

function beam.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if item:getId() == BEAM_DOWN then
		player:sendTextMessage(MESSAGE_FAILURE, "These nails are already down.")
		log("%s at a nailed-down beam", player:getName())
		return true
	end
	local now = os.time()
	local k = kv(player)
	local untilTs = k:get("cooldown") or 0
	if untilTs > now then
		local left = math.ceil((untilTs - now) / 60)
		player:sendTextMessage(MESSAGE_FAILURE, string.format("Your head still hurts. Come back in %d minute%s.", left, left == 1 and "" or "s"))
		log("%s at a nailing beam: cooldown %d min", player:getName(), left)
		return true
	end
	if not O.isSuperdrunk(player) then
		player:sendTextMessage(MESSAGE_FAILURE, "You are not drunk enough to hammer nails with your head.")
		log("%s at a nailing beam: not superdrunk", player:getName())
		return true
	end
	local pos = item:getPosition()
	item:transform(BEAM_DOWN)
	addEvent(beamUp, H.beamDownSeconds * 1000, Position(pos.x, pos.y, pos.z))
	pos:sendMagicEffect(CONST_ME_HITAREA)
	player:say("Klonk! All in!", TALKTYPE_MONSTER_SAY)
	local round = (k:get("round") or 0) + 1
	if EventsScheduler.isActive(ID) then
		O.addPoints(player, H.points, "hammerschlagen")
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("Earned %d festive points.", H.points))
	end
	if round >= H.rounds then
		if O.welcomeMark then
			O.welcomeMark(player, "nails")
		end
		k:set("round", 0)
		k:set("cooldown", now + H.cooldown)
		log("%s nailed a beam (%d/%d), cooldown until %s", player:getName(), round, H.rounds, os.date("%H:%M", now + H.cooldown))
	else
		k:set("round", round)
		log("%s nailed a beam (%d/%d)", player:getName(), round, H.rounds)
	end
	return true
end

beam:id(BEAM, BEAM_DOWN)
beam:register()

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.orcsoberfest = AnnualEvents.internals.orcsoberfest or {}
AnnualEvents.internals.orcsoberfest.hammer = {
	H = H,
	kv = kv,
}
