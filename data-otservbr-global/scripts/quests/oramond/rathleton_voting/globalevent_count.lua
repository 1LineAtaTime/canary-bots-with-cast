-- Counts the Rathleton votes when a new voting period has begun: at startup and one minute after
-- every server save, so a server that does not restart at the save counts on time as well.
local startup = GlobalEvent("RathletonVotingStartup")

function startup.onStartup()
	OramondVoting.update()
	OramondVoting.apply()
	for _, topicId in ipairs(OramondVoting.topicOrder) do
		logger.info("[OramondVoting] {}", OramondVoting.resultLine(topicId))
	end
	return true
end

startup:register()

local afterSave = GlobalEvent("RathletonVotingCount")

function afterSave.onTime(interval)
	if not OramondVoting.update() then
		OramondVoting.apply() -- the save may have cleaned the map
	end
	return true
end

local saveHour, saveMinute = configManager.getString(configKeys.GLOBAL_SERVER_SAVE_TIME):match("^(%d+):(%d+)")
local countMinute = ((tonumber(saveHour) or 0) * 60 + (tonumber(saveMinute) or 0) + 1) % (24 * 60)
afterSave:time(string.format("%02d:%02d", math.floor(countMinute / 60), countMinute % 60))
afterSave:register()
