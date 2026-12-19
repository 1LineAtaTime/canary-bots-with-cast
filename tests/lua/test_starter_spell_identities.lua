-- The client proficiency table identifies starter spells by their registered IDs.

local root = arg[1] or "."
local catalogue = {
	{ "lesser_ethereal_spear", 270, "Lesser Ethereal Spear", "exori infir con" },
	{ "lesser_front_sweep", 271, "Lesser Front Sweep", "exori infir min" },
	{ "apprentice's_strike", 169, "Apprentice's Strike", "exori min flam" },
}

local function noop() end

local function loadSpell(spec, ids, words)
	local record = {}
	local env = setmetatable({
		Combat = function() return { setParameter = noop, setCallback = noop, setArea = noop } end,
		createCombatArea = function() return {} end,
		Spell = function(kind)
			assert(kind == "instant")
			return setmetatable({
				id = function(_, id) record.id = id end,
				name = function(_, name) record.name = name end,
				words = function(_, words) record.words = words end,
				register = function(self)
					assert(type(self.onCastSpell) == "function")
					assert(record.id == spec[2], spec[1] .. " registered the wrong client ID")
					assert(record.name == spec[3] and record.words == spec[4], spec[1] .. " changed its spell identity")
					assert(not ids[record.id] and not words[record.words], "duplicate starter spell identity")
					ids[record.id], words[record.words] = true, true
				end,
			}, { __index = function() return noop end })
		end,
	}, { __index = function(_, key) return key end })
	setfenv(assert(loadfile(root .. "/data/scripts/spells/attack/" .. spec[1] .. ".lua")), env)()
	assert(ids[spec[2]] and words[spec[4]], spec[1] .. " failed to register")
end

local cases = 0
local function verify(order)
	local ids, words = {}, {}
	for _, spell in ipairs(order) do
		loadSpell(spell, ids, words)
	end
	cases = cases + 1
end

for _, first in ipairs(catalogue) do
	verify({ first })
	for _, second in ipairs(catalogue) do
		if first ~= second then
			verify({ first, second })
			for _, third in ipairs(catalogue) do
				if first ~= third and second ~= third then
					verify({ first, second, third })
				end
			end
		end
	end
end

print(string.format("Starter spell identities passed across %d registration orders and subsets", cases))
