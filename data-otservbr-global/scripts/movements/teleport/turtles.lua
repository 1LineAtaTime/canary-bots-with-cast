local setting = {
	[3206] = Position(32359, 32901, 7),
	[3207] = Position(32340, 32538, 7),
	[3208] = Position(32472, 32869, 7),
	[3209] = Position(32415, 32916, 7),
	[3210] = Position(32490, 32979, 7),
	[3211] = Position(32440, 32971, 7),
	[3212] = Position(32527, 32951, 7),
	[3213] = Position(32523, 32923, 7),
}

-- The turtle on Meriana (to the Laguna Islands) has no unique id on the map, so it is found by its position.
local merianaTurtle = Position(32340, 32537, 7)

local function ride(creature, item, position)
	local player = creature:getPlayer()
	if not player then
		return true
	end

	local uid = position == merianaTurtle and 3206 or item and item.uid
	if player:getStorageValue(Storage.Quest.U7_8.TheShatteredIsles.AccessToLagunaIsland) ~= 1 and uid == 3206 then
		local accessPosition = Position(32340, 32540, 7)
		player:teleportTo(accessPosition)
		position:sendMagicEffect(CONST_ME_TELEPORT)
		accessPosition:sendMagicEffect(CONST_ME_TELEPORT)
		return true
	end

	local toPosition = setting[uid]
	if not toPosition then
		return true
	end

	player:teleportTo(toPosition)
	position:sendMagicEffect(CONST_ME_TELEPORT)
	toPosition:sendMagicEffect(CONST_ME_TELEPORT)
	return true
end

local turtles = MoveEvent()
turtles.onStepIn = ride
turtles:type("stepin")

for index, value in pairs(setting) do
	turtles:uid(index)
end

turtles:register()

local turtleOfMeriana = MoveEvent()
turtleOfMeriana.onStepIn = ride
turtleOfMeriana:type("stepin")
turtleOfMeriana:position(merianaTurtle)
turtleOfMeriana:register()
