local dreamCourtsEvent = GlobalEvent("DreamCourts")

function dreamCourtsEvent.onStartup()
	local boss = DreamScar.getBoss()
	Game.loadMap(DATA_DIRECTORY .. "/world/quest/the_dream_courts/" .. boss.map .. ".otbm")
	logger.info("[World Change] The Dream Courts today's boss is: {}!", boss.name)

	return true
end

dreamCourtsEvent:register()
