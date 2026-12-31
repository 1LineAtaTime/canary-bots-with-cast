-- Orcsoberfest: The Great Food Race.
-- Uses the Orcsoberfest table of orcsoberfest.lua at run time; the creatures are in
-- data-otservbr-global/monster/event_creatures/orcsoberfest_race.lua.
--
-- Official behaviour:
--   * North of the activities, the entrance to the Racing Tracks. Solo or up to 3 players, once every 30
--     minutes, 15 to 45 festive points. Bring the Food Wagon to the other side in less than 1 minute and 30
--     seconds; the wagon follows you. Floor tiles change the speed (cobblestone fast, sand and tar slow).
--     Slowing Slimes "attack" around them and greatly reduce the wagon's speed. Annoying Dogs follow you and
--     constantly slow the wagon near them; one appears shortly after the start, one halfway to the finish
--     line. The Orger Fork lies on the floor at the start: used on the wagon, meat drops (a dog that walks
--     over it becomes an Eating Dog and slows down for some seconds), the wagon becomes a Used Food Wagon for
--     some seconds, and the paralysis is removed. A Font of Refreshment removes the paralysis around it. The
--     more winners, the more festive points everyone gets (even those who failed): 15 per wagon at the
--     finish, to every participant.
--   * The finish line is in the east; after the time is up every participant is thrown out; each wagon over
--     the line gives points to ALL participants.
--   * Creatures: Food Wagon (Green Rolling Barrel look), Used Food Wagon, Annoying Dog, Eating Dog, Slowing
--     Slime (speed 39, does not move, paralyses around it), Font of Refreshment.
--
-- Map (✶ LuN's island): the z7 entrance 33858,31084 -> the lobby on z10 (33761-33773 x 31075-31084) with the
-- lever 8911 at 33766,31079 and the exit teleport 33770,31084; the track on z10, rows 31061-31067, x
-- 33761-33856, ovens on the west wall (start), the palisade at x 33857.
--
-- Deviations / own defaults (not published):
--   * The real event gives each player a lane of their own; LuN's map has one track, so all racers share it.
--   * The finish line is x >= 33851 (the map has none; the real one is at the east end).
--   * The wagon walks at 200; the dogs at 160 (slower than a walking player, faster than a slowed wagon).
--   * Slowed = -60 % speed for 4 s, refreshed while a slime or a dog stays within 1 tile; a font within 1
--     tile clears it. Dog 1 comes 6 s after the start at the ovens, dog 2 when the first wagon passes x 33800.
--     An eating dog eats for 6 s; the wagon stays "used" for 10 s; the fork drops 3 meat.
--   * Three slimes and two fonts at fixed places; the race ends early when every wagon is in or lost.
local ID = "orcsoberfest"
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local LEVER_UP, LEVER_DOWN = 8911, 8912
local FORK = 31739
local MEAT = 3577

local P = {
	entry = Position(33858, 31084, 7), -- the z7 attraction teleport
	lobby = Position(33767, 31082, 10), -- its landing
	lever = Position(33766, 31079, 10),
	exit = Position(33770, 31084, 10), -- lobby -> z7
	outside = Position(33859, 31086, 7),
}
local LOBBY = { fromX = 33761, toX = 33773, fromY = 31075, toY = 31084, z = 10 }
local TRACK = { fromX = 33758, toX = 33860, fromY = 31060, toY = 31068, z = 10 }
-- lane i: the player, the wagon behind them, the fork between
local LANES = {
	{ player = Position(33764, 31062, 10), wagon = Position(33762, 31062, 10), fork = Position(33763, 31063, 10) },
	{ player = Position(33764, 31064, 10), wagon = Position(33762, 31064, 10), fork = Position(33763, 31065, 10) },
	{ player = Position(33764, 31066, 10), wagon = Position(33762, 31066, 10), fork = Position(33763, 31067, 10) },
}
local SLIMES = { Position(33790, 31064, 10), Position(33815, 31066, 10), Position(33835, 31063, 10) }
local FONTS = { Position(33800, 31066, 10), Position(33826, 31062, 10) }
local DOG1 = Position(33768, 31064, 10)
local DOG2 = Position(33814, 31064, 10)

local RC = {
	maxPlayers = 3,
	seconds = 90,
	cooldown = 30 * 60,
	pointsPerWagon = 15,
	finishX = 33851,
	tickMs = 500,
	slowPct = 60,
	slowTicks = 8, -- 4 s
	dog1Ticks = 12, -- 6 s
	dog2X = 33800,
	eatTicks = 12, -- 6 s
	usedTicks = 20, -- 10 s
	meat = 3,
}
O.RACE = RC

local function inBox(pos, b)
	return pos.z == b.z and pos.x >= b.fromX and pos.x <= b.toX and pos.y >= b.fromY and pos.y <= b.toY
end

local function near(a, b, r)
	return a.z == b.z and math.abs(a.x - b.x) <= r and math.abs(a.y - b.y) <= r
end

local function kv(player)
	return player:kv():scoped(ID):scoped("race")
end

-- the running race: { seq, tick, n, seats = { [i] = { guid, name, wagon (cid), state, slow, slowDelta, used } },
-- dogs = { { cid, eat } }, fixed = { cids }, meat = { positions }, dog2 }
ORCSOBERFEST_RACE = ORCSOBERFEST_RACE or { race = nil, seq = 0 }
local R = ORCSOBERFEST_RACE

local function seatOf(player)
	local r = R.race
	if not r then
		return nil
	end
	for i, s in pairs(r.seats) do
		if s.guid == player:getGuid() then
			return i, s
		end
	end
	return nil
end

local function wagonOf(s)
	local m = s.wagon and Monster(s.wagon)
	if m and not m:isRemoved() then
		return m
	end
	return nil
end

local function setSlow(s, wagon, on)
	if on then
		if not s.slowDelta then
			local delta = -math.floor(wagon:getBaseSpeed() * RC.slowPct / 100)
			wagon:changeSpeed(delta)
			s.slowDelta = delta
		end
		s.slow = RC.slowTicks
	elseif s.slowDelta then
		wagon:changeSpeed(-s.slowDelta)
		s.slowDelta = nil
		s.slow = 0
	end
end

local function removeCid(cid, effect)
	local c = cid and Creature(cid)
	if c then
		if effect then
			c:getPosition():sendMagicEffect(effect)
		end
		c:remove()
	end
end

local function spawn(name, pos)
	local m = Game.createMonster(name, pos, false, true)
	if m then
		pos:sendMagicEffect(CONST_ME_TELEPORT)
	end
	return m
end

local function clearTrackItems()
	for x = TRACK.fromX, TRACK.toX do
		for y = TRACK.fromY, TRACK.toY do
			local tile = Tile(Position(x, y, TRACK.z))
			if tile then
				for _, id in ipairs({ FORK, MEAT }) do
					local item = tile:getItemById(id)
					while item do
						item:remove()
						item = tile:getItemById(id)
					end
				end
			end
		end
	end
end

local function cleanupPlayer(player)
	local n = player:getItemCount(FORK)
	if n > 0 then
		player:removeItem(FORK, n)
	end
end

local function finish(reason)
	local r = R.race
	if not r then
		return
	end
	R.race = nil
	local finished, names = 0, {}
	for _, s in pairs(r.seats) do
		if s.state == "finished" then
			finished = finished + 1
			names[#names + 1] = s.name
		end
		removeCid(s.wagon, CONST_ME_POFF)
	end
	for _, d in ipairs(r.dogs) do
		removeCid(d.cid, CONST_ME_POFF)
	end
	for _, cid in ipairs(r.fixed) do
		removeCid(cid, nil)
	end
	clearTrackItems()
	local pts = finished * RC.pointsPerWagon
	for _, s in pairs(r.seats) do
		local player = Player(s.name)
		if player then
			cleanupPlayer(player)
			if s.state == "finished" then
				local k = kv(player)
				k:set("wins", (tonumber(k:get("wins")) or 0) + 1)
				if O.welcomeMark then
					O.welcomeMark(player, "race")
				end
			end
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("The Great Food Race is over: %d of %d food wagon%s reached the finish line.", finished, r.n, r.n == 1 and "" or "s"))
			if pts > 0 and EventsScheduler.isActive(ID) then
				O.addPoints(player, pts, "great food race")
				player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("Earned %d festive points.", pts))
			end
			if inBox(player:getPosition(), TRACK) then
				player:teleportTo(P.lobby)
				P.lobby:sendMagicEffect(CONST_ME_TELEPORT)
			end
		end
	end
	log("race: over (%s), racers=%d finished=%d (%s) points=%d", reason, r.n, finished, table.concat(names, ","), pts)
end
O.raceFinish = finish

local function lose(i, s, text)
	s.state = "lost"
	removeCid(s.wagon, CONST_ME_POFF)
	local player = Player(s.name)
	if player and text then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, text)
	end
	log("race: %s lost the wagon (%s)", s.name, text or "gone")
end

local function tick(seq)
	local r = R.race
	if not r or r.seq ~= seq then
		return
	end
	r.tick = r.tick + 1
	local dogs, slimes, fonts = {}, {}, {}
	for _, d in ipairs(r.dogs) do
		local m = Monster(d.cid)
		if m then
			dogs[#dogs + 1] = { d = d, m = m, pos = m:getPosition() }
		end
	end
	for _, pos in ipairs(SLIMES) do
		slimes[#slimes + 1] = pos
	end
	for _, pos in ipairs(FONTS) do
		fonts[#fonts + 1] = pos
	end

	-- the first dog, shortly after the start, at the ovens
	if r.tick == RC.dog1Ticks then
		local m = spawn("Annoying Dog", DOG1)
		if m then
			r.dogs[#r.dogs + 1] = { cid = m:getId(), eat = 0 }
			log("race: the first dog is out")
		end
	end

	local running, lead = 0, 0
	for i, s in pairs(r.seats) do
		if s.state == "running" then
			local wagon = wagonOf(s)
			local player = Player(s.name)
			if not wagon then
				lose(i, s, "Your food wagon is lost.")
			elseif not player or not inBox(player:getPosition(), TRACK) then
				lose(i, s, nil)
			else
				local wpos = wagon:getPosition()
				lead = math.max(lead, wpos.x)
				if wpos.x >= RC.finishX then
					s.state = "finished"
					s.at = r.tick
					removeCid(s.wagon, CONST_ME_FIREWORK_YELLOW)
					player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("Your food wagon reached the finish line after %d seconds!", math.floor(r.tick * RC.tickMs / 1000)))
					log("race: %s's wagon finished at %d s", s.name, math.floor(r.tick * RC.tickMs / 1000))
				else
					running = running + 1
					local cause = nil
					for _, pos in ipairs(slimes) do
						if near(wpos, pos, 1) then
							cause = "slime"
							pos:sendMagicEffect(CONST_ME_GREEN_RINGS)
						end
					end
					for _, dg in ipairs(dogs) do
						if dg.d.eat == 0 and near(wpos, dg.pos, 1) then
							cause = cause or "dog"
						end
					end
					local refresh = false
					for _, pos in ipairs(fonts) do
						if near(wpos, pos, 1) then
							refresh = true
						end
					end
					if refresh and s.slowDelta then
						setSlow(s, wagon, false)
						wpos:sendMagicEffect(CONST_ME_MAGIC_BLUE)
						log("race: a font refreshed %s's wagon", s.name)
					elseif cause and not refresh then
						if not s.slowDelta then
							wpos:sendMagicEffect(CONST_ME_STUN)
							log("race: %s's wagon slowed by a %s", s.name, cause)
						end
						setSlow(s, wagon, true)
					elseif s.slowDelta then
						s.slow = s.slow - 1
						if s.slow <= 0 then
							setSlow(s, wagon, false)
						end
					end
					if s.used > 0 then
						s.used = s.used - 1
						if s.used == 0 then
							wagon:setType("Food Wagon")
						end
					end
				end
			end
		end
	end

	-- the second dog, halfway
	if not r.dog2 and lead >= RC.dog2X then
		r.dog2 = true
		local m = spawn("Annoying Dog", DOG2)
		if m then
			r.dogs[#r.dogs + 1] = { cid = m:getId(), eat = 0 }
			log("race: the second dog is out")
		end
	end

	-- dogs and meat
	for _, dg in ipairs(dogs) do
		local d, m = dg.d, dg.m
		if d.eat > 0 then
			d.eat = d.eat - 1
			if d.eat == 0 then
				m:setType("Annoying Dog")
			end
		else
			for k = #r.meat, 1, -1 do
				local mp = r.meat[k]
				if near(dg.pos, mp, 1) then
					local tile = Tile(mp)
					local item = tile and tile:getItemById(MEAT)
					table.remove(r.meat, k)
					if item then
						item:remove()
						d.eat = RC.eatTicks
						m:setType("Eating Dog")
						log("race: a dog is eating")
						break
					end
				end
			end
		end
	end

	if running == 0 then
		finish("all wagons in")
		return
	end
	if r.tick * RC.tickMs >= RC.seconds * 1000 then
		for i, s in pairs(r.seats) do
			if s.state == "running" then
				lose(i, s, "Time is up! Your food wagon did not reach the finish line.")
			end
		end
		finish("time")
		return
	end
	addEvent(tick, RC.tickMs, seq)
end

local function start(players)
	R.seq = R.seq + 1
	clearTrackItems()
	local r = { seq = R.seq, tick = 0, n = #players, seats = {}, dogs = {}, fixed = {}, meat = {}, dog2 = false }
	R.race = r
	local now = os.time()
	local names = {}
	for _, pos in ipairs(SLIMES) do
		local m = spawn("Slowing Slime", pos)
		if m then
			r.fixed[#r.fixed + 1] = m:getId()
		end
	end
	for _, pos in ipairs(FONTS) do
		local m = spawn("Font of Refreshment", pos)
		if m then
			r.fixed[#r.fixed + 1] = m:getId()
		end
	end
	for i, player in ipairs(players) do
		local lane = LANES[i]
		local s = { guid = player:getGuid(), name = player:getName(), state = "running", slow = 0, used = 0 }
		r.seats[i] = s
		names[#names + 1] = s.name
		kv(player):set("cooldown", now + RC.cooldown)
		player:teleportTo(lane.player)
		lane.player:sendMagicEffect(CONST_ME_TELEPORT)
		local wagon = Game.createMonster("Food Wagon", lane.wagon, false, true)
		if wagon then
			wagon:setMaster(player)
			s.wagon = wagon:getId()
		else
			s.state = "lost"
		end
		Game.createItem(FORK, 1, lane.fork)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("The Great Food Race begins! Lead your food wagon to the finish line in the east within %d seconds.", RC.seconds))
	end
	log("race: started with %d players (%s)", #players, table.concat(names, ","))
	addEvent(tick, RC.tickMs, r.seq)
end

-- -----------------------------------------------------------------------------------------
-- The lever
-- -----------------------------------------------------------------------------------------
local function leverBack(pos)
	local tile = Tile(pos)
	local item = tile and tile:getItemById(LEVER_DOWN)
	if item then
		item:transform(LEVER_UP)
	end
end

local lever = Action()

function lever.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local id = item:getId()
	if (id ~= LEVER_UP and id ~= LEVER_DOWN) or not O.mapLoaded() then
		return false
	end
	if not inBox(player:getPosition(), LOBBY) then
		return false
	end
	if R.race then
		player:sendTextMessage(MESSAGE_FAILURE, "A race is running. Wait until it is over.")
		log("race: %s at the lever: a race is running", player:getName())
		return true
	end
	local now = os.time()
	local wait = (tonumber(kv(player):get("cooldown")) or 0) - now
	if wait > 0 then
		local left = math.ceil(wait / 60)
		player:sendTextMessage(MESSAGE_FAILURE, string.format("You have to wait %d minute%s before you can race again.", left, left == 1 and "" or "s"))
		log("race: %s at the lever: cooldown %d s", player:getName(), wait)
		return true
	end
	local ready = { player }
	for _, c in ipairs(Game.getSpectators(Position(33767, 31079, 10), false, true, 7, 7, 5, 5)) do
		local p = c:getPlayer()
		if p and p ~= player and inBox(p:getPosition(), LOBBY) then
			if (tonumber(kv(p):get("cooldown")) or 0) > now then
				p:sendTextMessage(MESSAGE_FAILURE, "You may not race again yet.")
			else
				ready[#ready + 1] = p
			end
		end
	end
	table.sort(ready, function(a, b)
		if a == player or b == player then
			return a == player
		end
		return a:getGuid() < b:getGuid()
	end)
	while #ready > RC.maxPlayers do
		table.remove(ready)
	end
	if id == LEVER_UP then
		item:transform(LEVER_DOWN)
		addEvent(leverBack, 2000, Position(toPosition.x, toPosition.y, toPosition.z))
	end
	start(ready)
	return true
end

lever:position(P.lever)
lever:register()

-- -----------------------------------------------------------------------------------------
-- The fork, used on a food wagon
-- -----------------------------------------------------------------------------------------
local fork = Action()

function fork.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local r = R.race
	local monster = target and type(target) == "userdata" and target.getMonster and target:getMonster() or nil
	if not r or not monster then
		return false
	end
	local s = nil
	for _, seat in pairs(r.seats) do
		if seat.state == "running" and seat.wagon == monster:getId() then
			s = seat
		end
	end
	if not s then
		return false
	end
	if s.used > 0 then
		player:sendTextMessage(MESSAGE_FAILURE, "There is no food left to take from this wagon right now.")
		log("race: %s: %s's wagon is still used", player:getName(), s.name)
		return true
	end
	local pos = monster:getPosition()
	local dropped = 0
	for _, off in ipairs({ { 0, 0 }, { -1, 0 }, { 0, -1 }, { 0, 1 }, { -1, -1 }, { -1, 1 }, { 1, 0 } }) do
		if dropped >= RC.meat then
			break
		end
		local mp = Position(pos.x + off[1], pos.y + off[2], pos.z)
		local tile = Tile(mp)
		if tile and tile:getGround() and not tile:hasFlag(TILESTATE_BLOCKSOLID) then
			Game.createItem(MEAT, 1, mp)
			r.meat[#r.meat + 1] = mp
			dropped = dropped + 1
		end
	end
	setSlow(s, monster, false)
	monster:setType("Used Food Wagon")
	s.used = RC.usedTicks
	pos:sendMagicEffect(CONST_ME_HITAREA)
	log("race: %s used the fork on %s's wagon (%d meat)", player:getName(), s.name, dropped)
	return true
end

fork:id(FORK)
fork:register()

-- -----------------------------------------------------------------------------------------
-- The teleports: the z7 entrance (orcsoberfest.lua's attraction hook) and the lobby exit
-- -----------------------------------------------------------------------------------------
local prevStep = O.attractionStep

function O.attractionStep(player, a, pos, fromPos)
	if pos == P.entry then
		player:teleportTo(P.lobby)
		P.lobby:sendMagicEffect(CONST_ME_TELEPORT)
		log("race: %s entered the racing tracks", player:getName())
		return true
	end
	if pos == P.exit then
		player:teleportTo(P.outside)
		P.outside:sendMagicEffect(CONST_ME_TELEPORT)
		log("race: %s left the racing tracks", player:getName())
		return true
	end
	return prevStep ~= nil and prevStep(player, a, pos, fromPos) or false
end

local exitStep = MoveEvent()

function exitStep.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not O.mapLoaded() then
		return true
	end
	O.attractionStep(player, nil, position, fromPosition)
	return true
end

exitStep:type("stepin")
exitStep:position(P.exit)
exitStep:register()

-- -----------------------------------------------------------------------------------------
-- Login on the track without a race -> the lobby
-- -----------------------------------------------------------------------------------------
local login = CreatureEvent("OrcsoberfestRaceLogin")

function login.onLogin(player)
	if not O.mapLoaded() then
		return true
	end
	if inBox(player:getPosition(), TRACK) and not seatOf(player) then
		player:teleportTo(P.lobby)
		cleanupPlayer(player)
		log("race: %s logged in on the track: moved to the lobby", player:getName())
	end
	return true
end

login:register()

local prevLoaded = O.onIslandLoaded
function O.onIslandLoaded()
	if prevLoaded then
		prevLoaded()
	end
	clearTrackItems()
end

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.orcsoberfest = AnnualEvents.internals.orcsoberfest or {}
AnnualEvents.internals.orcsoberfest.race = {
	TRACK = TRACK,
	RC = RC,
	kv = kv,
	R = R,
	seatOf = seatOf,
	wagonOf = wagonOf,
	finish = finish,
}
