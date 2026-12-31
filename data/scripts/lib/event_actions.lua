--[[
	Fork-only GM test actions for /event (not part of the upstream /event command).

	An event's script (or a fork-only file next to it) registers:

	EventActions.register("winterlight", {
	    aliases = { "percht" },                   -- extra names for the event id
	    info = function(player, args, rest) return "line" or { "line", ... } end,
	    areas = { { name = "arena", box = {from=..., to=...} | pos = {...} | positions = {...} }, ... }
	            or function() return <that list> end,
	    actions = { name = { usage = "[player]", run = function(player, args, rest) return "text" end }, ... },
	})

	and data/scripts/talkactions/god/event.lua answers, before its own verbs:
	  /event <action> <id> [args]   runs the action ("/event perchtitems winterlight Bob")
	  /event info <id> [args]       the scheduler's info, then the event's info lines, areas and actions
	start/stop/clear/list/date stay the scheduler's (EventCommands hooks).
]]

EventActions = EventActions or { specs = {}, alias = {} }

local SCHEDULER_VERBS = { list = true, date = true, start = true, stop = true, clear = true, info = true }

function EventActions.register(id, spec)
	local cur = EventActions.specs[id] or { actions = {} }
	for k, v in pairs(spec or {}) do
		if k == "actions" then
			for name, action in pairs(v) do
				if SCHEDULER_VERBS[name] then
					logger.warn("[EventActions] {} action '{}' shadows an /event verb - ignored", id, name)
				else
					cur.actions[name] = action
				end
			end
		elseif k == "aliases" then
			for _, a in ipairs(v) do
				EventActions.alias[a:lower()] = id
			end
			cur.aliases = v
		else
			cur[k] = v
		end
	end
	EventActions.specs[id] = cur
end

function EventActions.resolve(name)
	if not name then
		return nil
	end
	local n = name:lower()
	if EventActions.specs[n] then
		return n
	end
	return EventActions.alias[n]
end

local function median(list)
	table.sort(list)
	return list[math.floor((#list + 1) / 2)]
end

local function areaLine(a)
	local xs, ys, zs = {}, {}, {}
	local function add(p)
		if p and p.x and p.y and p.z then
			xs[#xs + 1], ys[#ys + 1], zs[#zs + 1] = p.x, p.y, p.z
		end
	end
	for _, p in ipairs(a.positions or {}) do
		add(p)
	end
	if a.box and a.box.from then
		local from, to = a.box.from, a.box.to or a.box.from
		for z = math.min(from.z, to.z), math.max(from.z, to.z) do
			add({ x = math.floor((from.x + to.x) / 2), y = math.floor((from.y + to.y) / 2), z = z })
		end
	end
	add(a.pos)
	if #xs == 0 then
		return nil
	end
	local zmin, zmax = math.huge, -math.huge
	for _, z in ipairs(zs) do
		zmin, zmax = math.min(zmin, z), math.max(zmax, z)
	end
	local extra = {}
	if a.positions and #xs > 1 then
		extra[#extra + 1] = #xs .. " points"
	end
	if a.box then
		extra[#extra + 1] = "box centre"
	end
	if zmin ~= zmax then
		extra[#extra + 1] = string.format("z %d..%d", zmin, zmax)
	end
	return string.format("  %s: %d,%d,%d%s", a.name or "?", median(xs), median(ys), median(zs), #extra > 0 and (" (" .. table.concat(extra, ", ") .. ")") or "")
end

local function call(fn, player, args, rest)
	local ok, res = pcall(fn, player, args, rest)
	if not ok then
		logger.error("[EventActions] handler failed: {}", tostring(res))
		return "failed: " .. tostring(res)
	end
	return res
end

-- The extra lines /event info <id> [args] shows for an event with registered actions.
function EventActions.infoLines(player, id, args, rest)
	local spec = EventActions.specs[id]
	if not spec then
		return {}
	end
	local lines = {}
	if spec.info then
		local res = call(spec.info, player, args, rest)
		if type(res) == "table" then
			for _, line in ipairs(res) do
				lines[#lines + 1] = tostring(line)
			end
		elseif res then
			lines[#lines + 1] = tostring(res)
		end
	end
	local areas = spec.areas
	if type(areas) == "function" then
		areas = call(areas)
	end
	if type(areas) == "table" and #areas > 0 then
		lines[#lines + 1] = "areas (median x,y,z - /pos x,y,z goes there):"
		for _, a in ipairs(areas) do
			lines[#lines + 1] = areaLine(a)
		end
	end
	local names = {}
	for name, action in pairs(spec.actions) do
		names[#names + 1] = name .. ((action.usage and action.usage ~= "") and (" " .. action.usage) or "")
	end
	table.sort(names)
	if #names > 0 then
		lines[#lines + 1] = "test actions: " .. table.concat(names, " | ")
	end
	return lines
end

-- /event <action> <id> [args]: the action's text, or nil when it is not a registered action
-- (/event then answers as usual). Returns text, event id.
function EventActions.run(player, param)
	param = tostring(param or ""):gsub("^%s+", ""):gsub("%s+$", "")
	local action, name = param:match("^(%S+)%s+(%S+)")
	if not action or SCHEDULER_VERBS[action:lower()] then
		return nil
	end
	local id = EventActions.resolve(name)
	local spec = id and EventActions.specs[id]
	local entry = spec and spec.actions[action:lower()]
	if not entry then
		return nil
	end
	local args = {}
	for word in param:gmatch("%S+") do
		args[#args + 1] = word
	end
	table.remove(args, 1)
	table.remove(args, 1)
	local rest = param:match("^%S+%s+%S+%s+(.*)$") or ""
	return tostring(call(entry.run, player, args, rest) or "done"), id
end
