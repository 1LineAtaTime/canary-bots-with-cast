-- The Voting Results board in the Rathleton Magistrate.
local votingResults = Action()

function votingResults.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	for _, topicId in ipairs(OramondVoting.topicOrder) do
		player:sendTextMessage(MESSAGE_LOOK, OramondVoting.resultLine(topicId))
	end
	return true
end

votingResults:id(21331, 21332)
votingResults:register()
