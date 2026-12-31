-- /botspawn: teleports a GOD to the first waypoint of a bot hunt's round, or lists the hunts.
--   /botspawn <id|part of the name>
--   /botspawn list [part of the name]
--
-- The hunts come from the bot engine ("/cavebot spawns"), so they are always the ones the bots use.

local botspawn = TalkAction("/botspawn")

local function findHunts(search)
	return tostring(Game.botCommand("_global", "spawns " .. search, "talkaction"))
end

function botspawn.onSay(player, words, param)
	if not player:getGroup():getAccess() then
		player:sendTextMessage(MESSAGE_STATUS, "You need God access to use /botspawn.")
		return true
	end

	param = param:match("^%s*(.-)%s*$")
	if param == "" then
		player:sendTextMessage(MESSAGE_STATUS, "Usage: /botspawn <id|name> or /botspawn list [name]")
		return true
	end

	local filter = param:lower() == "list" and "" or param:lower():match("^list%s+(.+)$")
	if filter then
		local count = 0
		for line in findHunts(filter):gmatch("[^\n]+") do
			count = count + 1
			if count <= 90 or player:isServerConsole() then
				player:sendTextMessage(MESSAGE_STATUS, line)
			end
		end
		-- The client keeps 100 lines.
		if count > 90 and not player:isServerConsole() then
			player:sendTextMessage(MESSAGE_STATUS, string.format("... and %d more. Add a part of the name: /botspawn list dragon", count - 90))
		end
		return true
	end

	-- The id, or the shortest name that has the text in it.
	local best
	for id, name, x, y, z in findHunts(param):gmatch("script (%d+) '([^\n]*)' %(town [^\n]*%) at (%d+),(%d+),(%d+)") do
		if id == param then
			best = { name = name, position = Position(tonumber(x), tonumber(y), tonumber(z)) }
			break
		end
		if not best or #name < #best.name then
			best = { name = name, position = Position(tonumber(x), tonumber(y), tonumber(z)) }
		end
	end
	if not best then
		player:sendTextMessage(MESSAGE_STATUS, string.format("No hunt matches '%s'. /botspawn list shows all of them.", param))
		return true
	end

	player:teleportTo(best.position)
	player:sendTextMessage(MESSAGE_STATUS, string.format("You are at %s, %d, %d, %d.", best.name, best.position.x, best.position.y, best.position.z))
	return true
end

botspawn:separator(" ")
botspawn:groupType("god")
botspawn:register()
