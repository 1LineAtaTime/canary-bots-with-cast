-- Every /cavebot command: { word, arguments, what it does }. The help, the answers to unfinished or mistyped
-- commands and the way to the bot engine all come from this list, so a new command has to be added here.
-- The engine's side is bot_command.cpp.
--
-- group.scope:  "all"  /cavebot <command>
--               "bot"  /cavebot <bot name> <command>
--               "own"  /cavebot <command>, about your own character; players may use it too
-- group.tests:  the overview only names these; /cavebot help <group> explains them, as every group
-- script = true the talkaction answers it itself (bot_cavebot.lua); the others go to the engine as typed
CavebotCommands = {
	groups = {
		{ id = "hunts", title = "Hunts and parties", scope = "all",
			{ "whohunts", "[hunt or bot name]", "who hunts where, with level, vocation and party; also sleeping bots" },
			{ "spawns", "[hunt name|id]", "the hunts with their town, level and first place; /botspawn takes you there" },
			{ "partyinfo", "", "all party hunts with their members" },
			{ "partystop", "<bot name>", "ends the party hunt of this bot" },
			{ "claims", "", "spawns that players have claimed", script = true },
			{ "clearclaim", "<player>", "ends a player's spawn claim" },
			{ "spawngroups", "", "hunts that share a spawn, and how many bots are there" },
			{ "danger", "list|add|clear|check", "places where bots died and that they avoid" },
			{ "seasonhunt", "", "the Nightmare Isle hunts: which portal is open and who went in" },
			{ "invites", "", "party invitations that bots are answering" },
			{ "assemblies", "", "parties that are still gathering" },
		},
		{ id = "bots", title = "All bots", scope = "all",
			{ "population", "", "bots per town and what they do, awake and asleep", script = true },
			{ "activity", "", "what bots choose to do: the configured chances and the real ones" },
			{ "schedule", "status|on|off|beds|hour <0-23>|hour off", "how many bots are online by the time of day" },
			{ "resident", "status|list [island]|check", "the bots that live on Rookgaard, Dawnport and Newhaven" },
			{ "guilds", "[rel <bot>;<bot>] | assist on|off|status | players on|off|status", "bot guilds, their alliances and helping each other" },
			{ "trade", "[status|on|off|table <item ids> [bots]]", "trading with players and the prices bots ask" },
			{ "lfg", "[status|on|off|hear <player>;<text>|parse <text>]", "bots answering party searches in the World Chat" },
			{ "event", "[status|on|off|force <event> [minutes]|unforce|spawn pumpkin|sites]", "bots at seasonal events" },
			{ "raid", "[status|members|start [1,2,3|4,5,6|deep] [weakest] [again]|hold <minutes> [deep]|home|stop|on|off|sweep|trace <bot>]", "the daily boss raids of about 38 bots: warzones 1-3 and 4-6 (deep)" },
			{ "efficiency", "[status|reset|set hunt|team|teamplayer|pvp <percent>|off]", "how many of their turns bots use in fights" },
			{ "roam", "", "bots strolling near players: who, where and why not" },
			{ "lootstats", "", "corpses opened and items taken" },
			{ "realism", "", "bots sleeping in beds and hidden rescues" },
			{ "shrines", "[town id]", "imbuing and reward shrines the bots know" },
			{ "fishspots", "", "fishing spots the bots know" },
			{ "hibernateall", "", "puts every bot to sleep that no player is watching" },
			{ "keepawake", "on [minutes]|off|status", "wakes all bots and keeps them awake (heavy load)" },
			{ "wakeproximity", "on|off [strict] [minutes]|status", "off: bots no longer wake up when a player is near" },
		},
		{ id = "server", title = "Bot system", scope = "all",
			{ "reload", "[debug,<number or names>|debug off]", "reloads the bot data; debug keeps only a few bots", script = true },
			{ "reloadconfig", "", "reads config.lua again" },
			{ "botcfg", "", "the bot settings as they are loaded" },
			{ "loglevel", "[trace|debug|info|warning|error|off]", "how much the bots write into the log" },
			{ "debugisolate", "on|off|status", "only pinned bots stay in the game" },
			{ "posflush", "[status|on|off|now|dump [number]]", "saving the positions of sleeping bots" },
			{ "botcost", "[status]|act on|off|buckets on|off", "bots that need the most processor time" },
			{ "audit", "on|off|status|config|flush|watch <bot>|unwatch <bot>|kinds <list>|mark <text>", "a record of everything the bots decide" },
			{ "datadump", "<name>", "writes the loaded hunts, routes and places into files" },
		},
		{ id = "data", title = "Hunts, routes and places (reload applies the changes)", scope = "all",
			{ "huntwp", '"<hunt>" [phase]', "waypoints of a hunt", script = true },
			{ "huntadd", '"<hunt>" <phase> <number> [type] [x,y,z]', "adds a waypoint to a hunt", script = true },
			{ "huntdel", '"<hunt>" <phase> <number>', "removes a waypoint of a hunt", script = true },
			{ "hunttarget", '"<hunt>"', "monsters of a hunt", script = true },
			{ "targetadd", '"<hunt>" <monster>', "adds a monster to a hunt", script = true },
			{ "targetdel", '"<hunt>" <monster>', "removes a monster from a hunt", script = true },
			{ "routewp", "<town> [from~to]", "routes of a town, or the waypoints of one", script = true },
			{ "routeadd", "<town> <from~to> <number> [type] [x,y,z]", "adds a waypoint to a town route", script = true },
			{ "routedel", "<town> <from~to> <number>", "removes a waypoint of a town route", script = true },
			{ "poi", "<town>", "places bots visit in a town", script = true },
			{ "poiadd", '<town> "<name>" <type> [x,y,z]', "adds a place", script = true },
			{ "poidel", '<town> "<name>"', "removes a place", script = true },
			{ "poiupdate", '<town> "<name>" [x,y,z]', "moves a place", script = true },
		},
		{ id = "map", title = "Map and ways", scope = "all",
			{ "route", "<x,y,z> [x,y,z] [wide]", "the whole way between two places, step by step" },
			{ "zplan", "<x,y,z> <x,y,z> [-v]", "the stairs, ropes and holes between two places" },
			{ "zgraph", "[x,y,z]", "stairs, ropes and holes near a place" },
			{ "npcapproach", "<NPC name>", "where bots stand to talk to an NPC" },
			{ "intown", "<x,y,z>", "whether a place counts as town, and why" },
			{ "townpick", "[on|off|x,y,z]", "which town a bot goes to from a place" },
			{ "tpscan", "<x,y,z> [radius]", "teleports and stairs around a place" },
			{ "levelgate", "[x,y,z]", "rooms behind level doors" },
			{ "wprank", "[hunt <id>|route <town id>|reset|dump]", "waypoints where bots get stuck" },
			{ "arrive", "[town id]", "where bots go after arriving by boat" },
			{ "splice", "<town id> [from to]", "short cuts in the routes of a town" },
			{ "zjob", "[cancel]", "the running map job, or the last result" },
			{ "dumpnav", "<x1,y1,x2,y2,z1,z2>|world [file]", "writes a part of the map for the offline path tool" },
		},
		{ id = "own", title = "For your own character, in the game", scope = "own",
			{ "party", "<vocations: ek,ed,ms,rp,em>|leave", "bots join your party, or leave it" },
			{ "claim", "[hunt]", "keeps the spawn you stand in free of bots for an hour" },
			{ "release", "", "gives the spawn back" },
			{ "unclaim", "", "the same as release" },
			{ "simulate", 'route <town> <from~to>|hunt "<hunt>" [phase]|poi <town>|pause|continue|stop', "takes you along a route or hunt (GM only)" },
		},
		{ id = "state", title = "What is this bot doing", scope = "bot",
			{ "status", "", "everything: place, health, hunt, route, journey" },
			{ "pos", "", "place and state" },
			{ "info", "", "more details" },
			{ "why", "[hunt|poi|reroll]", "its last decisions and what it turned down" },
			{ "routeinfo", "", "the way it is walking now" },
			{ "gear", "[refresh]", "what it wears; refresh equips it again" },
			{ "loot", "", "the corpse it is at" },
			{ "poi", "", "the nearest place it could visit" },
			{ "routes", "", "towns it can travel to" },
			{ "storages", "", "its quest storages", script = true },
			{ "supportlist", "", "its support spells and why it does not cast them" },
			{ "monk", "", "harmony, serene and virtue of a monk" },
			{ "fishinfo", "", "its fishing trip" },
			{ "idleclock", "", "how long it has been standing still" },
			{ "seen", "", "creatures its cast should show" },
			{ "houseinfo", "[house id|near]", "what the house it is in, or another one, has inside" },
			{ "houseexit", "[house id]", "how it gets out of the house" },
		},
		{ id = "orders", title = "Give this bot an order", scope = "bot",
			{ "wake", "", "wakes it up" },
			{ "hibernate", "", "puts it to sleep" },
			{ "active", "[x,y,z]", "logs it in, at your place or the given one" },
			{ "inactive", "", "logs it out" },
			{ "stop", "", "stops it for 5 minutes" },
			{ "resume", "", "ends stop" },
			{ "pin", "on|off|status", "it stays awake and waits for your orders" },
			{ "goto", "<x,y,z>", "walks there" },
			{ "teleport", "<x,y,z> [keephunt]", "is there at once" },
			{ "navigate", "<place>", "walks to a place in its town" },
			{ "sequence", "<place>,<place>,...", "walks to several places" },
			{ "travel", "<town> [waypoint]", "travels to another town" },
			{ "hunt", "[hunt name|id]", "starts a hunt" },
			{ "endhunt", "[now]", "finishes the hunt; now: leaves at once" },
			{ "partyhunt", "[hunt id]", "starts a party hunt" },
			{ "disbandparty", "", "ends its party" },
			{ "invitebot", "<bot name>", "invites another bot into its party" },
			{ "advstone", "[chest|dummy [weapon id]|waypoint]", "goes to the Adventurers' Guild" },
			{ "house", "[house id]", "visits a house" },
			{ "bed", "[house id]|status|wake|timer <seconds>", "sleeps in a bed" },
			{ "shrine", "[reward|imbuing]", "visits a shrine" },
			{ "event", "join cake|halloween|full_moon|stampede|fury_gates|lightbearer|grynch|santa|winterlight | leave | status", "goes to a seasonal event" },
			{ "fish", "", "goes fishing" },
			{ "fishice", "[waypoint]", "goes ice fishing" },
			{ "eat", "", "eats" },
			{ "potion", "[health]", "drinks a mana or health potion" },
			{ "rune", "", "makes a rune" },
			{ "support", "", "casts a support spell" },
			{ "roam", "status|end", "its stroll near a player" },
			{ "stairs", "up|down", "takes the nearest stairs" },
			{ "step", "n|e|s|w|ne|nw|se|sw", "takes one step" },
			{ "pk", "<name>", "attacks this player or bot" },
			{ "spar", "<bot name>|stop", "practises fighting with another bot" },
			{ "lure", "[number|off]", "how many monsters it gathers before it fights" },
		},
		{ id = "log", title = "Log of one bot", scope = "bot",
			{ "verbose", "on|off", "writes what it does into the log" },
			{ "log", "on|off", "the same as verbose" },
			{ "debug", "on|off|status|grid on|off|events on|off|snapshot <ms>", "a detailed stream, with a map in letters" },
			{ "roamcast", "on|off|status", "messages about its stroll in the cast" },
		},
		{ id = "tests", title = "Tests and measurements", scope = "all", tests = true,
			{ "runaway", "on|off|status|reset", "following monsters that run away" },
			{ "teamloot", "on|off|status|reset", "every bot of a team hunt opens corpses, not only the leader" },
			{ "botyield", "on|off|status|detour on|off|party on|off", "bots stepping aside for each other" },
			{ "inview", "on|off|status|travel on|off|tpscan [x,y,z [radius]]|test phase|landing|at <x,y,z> <bot>", "bots never appear on a player's screen" },
			{ "wakez", "on|off|status", "waking bots by floor" },
			{ "proxcam", "on|off|cap <number>|window <seconds>|status", "bots drawn to a watched bot" },
			{ "placeguard", "[status|dawnport|at <x,y,z> [level]|rebuild]", "places bots may not be put on" },
			{ "partypos", "status|force <seconds>|probe <bot>|<x,y,z>", "finding a free place beside the leader" },
			{ "roamanchor", "<x,y,z>|off", "a pretended player that bots stroll around" },
			{ "perfstat", "", "times of the bot loop" },
			{ "perfphases", "", "times of each part of the bot loop" },
			{ "perfreset", "", "starts a new measurement" },
			{ "probe", "list|clear", "bots that count as watched" },
			{ "cache", "", "how often stored answers are used again" },
			{ "pathbench", "[number]", "speed of the path search" },
			{ "pathtest", "[number]", "compares the path search with the server's" },
			{ "zstat", "[census]", "work of the way planner" },
			{ "zkernel", "[adj|ref]", "which planner is used" },
			{ "zparity", "[number]", "compares the two planners" },
			{ "zoracle", "[on|off|number]", "quick answers for places nobody can reach" },
			{ "zpass", "[parity [floor]]", "compares the walkable map with the real one" },
			{ "zbench", "<x,y,z> <x,y,z> [number] [cold]", "times one way" },
			{ "gangtest", "<victim>;<bot>[;<bot>...]", "bots attack someone together" },
			{ "pvpmatrix", "<attacker>;<target>;<ally>", "checks the PvP rules with three pinned bots" },
			{ "pvpmark", "<attacker>;<target>", "as if the first had attacked the second" },
			{ "pvpclear", "<test character>", "removes its marks and skull" },
			{ "fleetest", "<attacker>;<bot>", "the second bot flees from the first" },
			{ "pvparena", "<x,y,z>;<number>", "finds open places for PvP tests" },
			{ "harness", "provision <character>;items=<id>x<count>,...", "gives a test character items (test databases only)" },
		},
		{ id = "bottests", title = "Tests with one bot", scope = "bot", tests = true,
			{ "scan", "[radius]", "stairs and holes around it" },
			{ "scandoors", "[radius]", "closed doors around it" },
			{ "tileinfo", "<x,y,z>", "items and flags of a tile" },
			{ "use", "<x,y,z>", "uses the item on a tile" },
			{ "placeitem", "<item id> <x,y,z>", "puts an item on the map" },
			{ "removeitem", "<item id> <x,y,z>", "removes an item from the map" },
			{ "probe", "on|off|status|watch on|off|teleport <x,y,z>", "counts as watched by a player" },
			{ "roamregion", "", "where it could stroll" },
			{ "debug_kills", "<number>", "ends its hunts after this many kills; 0: by time" },
			{ "huntabort", "<hunt id> [times]", "starts a hunt and breaks it off" },
			{ "huntpatrol", "<hunt id>", "starts a hunt at its first waypoint" },
			{ "partytest", "<vocations> [min,max] [teleport]", "gathers a party as if it were a player" },
			{ "bedlogout", "", "logs out in a bed" },
			{ "rescue", "", "is brought to the temple" },
			{ "mwall", "<x,y,z>", "throws a magic wall" },
			{ "monkdrill", "<drill>", "practises monk spells" },
			{ "setlevel", "<level>", "changes its level" },
			{ "aipause", "on|off", "freezes it" },
			{ "testhp", "<hitpoints>", "sets its health" },
			{ "testmonster", "<monster>[;<health %>[;<x,y,z>]]", "puts a monster beside it" },
			{ "testdie", "", "dies" },
			{ "efficiency", "<percent>|off", "how many of its turns it uses in fights" },
			{ "pvphand", "dove|white|yellow|red [secure|open]", "its PvP mode, while aipause is on" },
			{ "pvpskull", "none|white|red|black", "gives it a skull" },
			{ "pvpstep", "n|e|s|w", "takes one step by the PvP rules" },
			{ "pvpclear", "", "removes its marks and skull" },
			{ "pvpstate", "", "its PvP mode, skull and target" },
			{ "pvpwar", "", "loads the wars of its guild again" },
			{ "pvpfrags", "[reset]", "its unjustified kills" },
			{ "pvpparty", "<player>", "joins the party of this player" },
			{ "pvpvigilante", "<player>", "goes after this player as if after a player killer" },
		},
	},

	-- Other names of a command, and words that only the server itself sends.
	aliases = { icefish = "fishice", listclaims = "claims", proximity = "population" },
	internal = { "verb", "savebase", "claimspawn", "releasespawn", "resolve" },
}

local Commands = CavebotCommands

local function describe(group, entry)
	local usage = "/cavebot " .. (group.scope == "bot" and "<bot name> " or "") .. entry[1]
	return usage .. (entry[2] ~= "" and " " .. entry[2] or "") .. " - " .. entry[3]
end

-- The entry of a word: Commands.find("status", "bot"). Without a scope, the first one.
function Commands.find(word, scope)
	word = Commands.aliases[word] or word
	for _, group in ipairs(Commands.groups) do
		if not scope or group.scope == scope then
			for _, entry in ipairs(group) do
				if entry[1] == word then
					return entry, group
				end
			end
		end
	end
end

local function distance(a, b)
	local row = {}
	for j = 0, #b do
		row[j] = j
	end
	for i = 1, #a do
		local diagonal = row[0]
		row[0] = i
		for j = 1, #b do
			local cost = a:byte(i) == b:byte(j) and 0 or 1
			diagonal, row[j] = row[j], math.min(row[j] + 1, row[j - 1] + 1, diagonal + cost)
		end
	end
	return row[#b]
end

-- Lines for a word that is unfinished, mistyped or needs explaining: a command, a group, or whatever is similar.
-- scope "bot" looks only at commands of one bot; bots are names that may have been meant.
function Commands.explain(word, scope, bots)
	word = word:lower()
	word = Commands.aliases[word] or word
	local exact, similar, near = {}, {}, {}
	for _, group in ipairs(Commands.groups) do
		if group.id == word then
			exact[#exact + 1] = group.title .. ":"
		end
		if group.id == word or not scope or group.scope == scope then
			for _, entry in ipairs(group) do
				if group.id == word then
					exact[#exact + 1] = "  " .. describe(group, entry)
				elseif entry[1] == word then
					exact[#exact + 1] = describe(group, entry)
				elseif #word >= 2 and entry[1]:find(word, 1, true) then
					similar[#similar + 1] = "  " .. describe(group, entry)
				elseif #word >= 4 and distance(entry[1], word) <= 2 then
					near[#near + 1] = "  " .. describe(group, entry)
				end
			end
		end
	end
	if #exact > 0 then
		return exact
	end

	local lines = { string.format('There is no command%s "%s". "/cavebot help" lists all commands.', scope and "" or " or bot", word) }
	local found = #similar > 0 and similar or near
	if #found > 0 then
		lines[#lines + 1] = "Similar commands:"
		for _, line in ipairs(found) do
			lines[#lines + 1] = line
		end
	end
	if bots and #bots > 0 then
		lines[#lines + 1] = "Bots, with their full name: " .. table.concat(bots, ", ")
	end
	return lines
end

-- All commands, or those of one scope. In the game only their words: the chat keeps about 100 lines.
function Commands.overview(full, scope)
	local lines = {}
	for _, wanted in ipairs({ "all", "own", "bot" }) do
		if not scope or scope == wanted then
			if wanted == "bot" and not scope then
				lines[#lines + 1] = "For one bot, /cavebot <bot name> <command>:"
			end
			for _, group in ipairs(Commands.groups) do
				if group.scope == wanted then
					lines[#lines + 1] = string.format("%s (/cavebot help %s)", group.title, group.id)
					if full and not group.tests then
						for _, entry in ipairs(group) do
							lines[#lines + 1] = string.format("  %s%s - %s", entry[1], entry[2] ~= "" and " " .. entry[2] or "", entry[3])
						end
					else
						local words = {}
						for _, entry in ipairs(group) do
							words[#words + 1] = entry[1]
						end
						for i = 1, #words, 10 do
							lines[#lines + 1] = "  " .. table.concat(words, ", ", i, math.min(i + 9, #words))
						end
					end
				end
			end
		end
	end
	lines[#lines + 1] = "/cavebot help <command> explains one command."
	return lines
end
