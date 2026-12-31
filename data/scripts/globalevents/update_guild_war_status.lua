local updateGuildWarStatus = GlobalEvent("UpdateGuildWarStatus")

function updateGuildWarStatus.onThink(interval)
	local currentTime = os.time()
	-- Asynchronous: a synchronous write held the whole server for the database round trip once a minute.
	db.asyncQuery(string.format("UPDATE `guild_wars` SET `status` = 4, `ended` = %d WHERE `status` = 1 AND `ended` != 0 AND `ended` < %d", currentTime, currentTime), function()
		-- Also finds the wars that the website started or ended.
		Game.refreshGuildWars()
	end)
	return true
end

updateGuildWarStatus:interval(60000)
updateGuildWarStatus:register()
