-- =============================================================================
-- /questaccess  (god group)
--
-- Grants the caller full access to every gated quest area:
--   * all classic integer-storage quest gates, reusing freequests.lua's table
--     (exposed as the FreeQuestAccessTable global) -- Warzones, Ferumbras,
--     Grave Danger, Cults of Tibia, Kilmaresh, Grimvale, Wrath teleports, etc.
--   * newer storage gates not in that table (e.g. Primal Ordeal / Gnomprona),
--     resolved behind pcall so a missing path on older data is skipped
--   * KV-based modern quests: Soul War (teleport-access, 5 mini-bosses,
--     Megalomania room + reward portal, Spite phantom gate) and Rotten Blood
--     (sanctum/boss access, taints, per-boss cooldowns)
--
-- Idempotent and re-runnable; affects only the caller.
-- =============================================================================

local extraStorages = {
	{ name = "PrimalOrdeal.MagmaBubbleKilled", value = 1, resolve = function()
		return Storage.Quest.U12_90.PrimalOrdeal.Bosses.MagmaBubbleKilled
	end },
}

local function grantClassicStorages(player)
	local count = 0
	if FreeQuestAccessTable then
		for _, q in ipairs(FreeQuestAccessTable) do
			if q.storage and player:getStorageValue(q.storage) ~= q.storageValue then
				player:setStorageValue(q.storage, q.storageValue)
				count = count + 1
			end
		end
	else
		logger.warn("[questaccess] FreeQuestAccessTable is nil; classic quest storages NOT granted")
	end
	for _, q in ipairs(extraStorages) do
		local ok, storage = pcall(q.resolve)
		if ok and storage then
			player:setStorageValue(storage, q.value)
			count = count + 1
		else
			logger.warn("[questaccess] skipped extra storage '" .. q.name .. "' (not found on this data set)")
		end
	end
	return count
end

local function grantKvAccess(player)
	-- Soul War (mini-boss keys have a literal apostrophe + capitals -- copy exactly)
	local sw = player:kv():scoped("quest"):scoped("soul-war")
	sw:set("teleport-access", true)
	sw:set("Goshnar's Malice", true)
	sw:set("Goshnar's Hatred", true)
	sw:set("Goshnar's Spite", true)
	sw:set("Goshnar's Cruelty", true)
	sw:set("Goshnar's Greed", true)
	sw:set("goshnar's-megalomania-killed", true)
	sw:set("hazardous-phantom-death", 20)
	-- Furious Crater (Goshnar's Cruelty) pulsating-energy floor teleports (fog portals).
	-- Build the scope fresh off player:kv() exactly like the game's pulsatingEnergyKV()
	-- accessor -- reusing the already-written `sw` handle did not persist these keys.
	local pe = player:kv():scoped("quest"):scoped("soul-war"):scoped("furius-crater"):scoped("pulsating-energy")
	pe:set("first-floor-access", true)
	pe:set("second-floor-access", true)
	pe:set("third-floor-access", true)
	pe:set("access-counter", 70)

	-- Rotten Blood
	local rb = player:kv():scoped("rotten-blood-quest")
	rb:set("access", 5)
	rb:set("taints", 4)
	local future = os.time() + 72 * 60 * 60
	for _, boss in ipairs({ "murcion", "chagorz", "ichgahal", "vemiath" }) do
		rb:scoped(boss):set("cooldown", future)
	end
end

local questAccess = TalkAction("/questaccess")

function questAccess.onSay(player, words, param)
	local storageCount = grantClassicStorages(player)
	grantKvAccess(player)
	player:sendTextMessage(
		MESSAGE_EVENT_ADVANCE,
		"Quest access granted: " .. storageCount .. " classic quest storages + Soul War / Rotten Blood access flags."
	)
	logger.info("[questaccess] granted " .. storageCount .. " classic storages + KV access flags to '" .. player:getName() .. "' (guid " .. player:getGuid() .. ")")
	return true
end

questAccess:separator(" ")
questAccess:groupType("god")
questAccess:register()
