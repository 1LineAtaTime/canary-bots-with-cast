-- =============================================================================
-- Auto-grant GOD quest/access on login (companion to the /questaccess talkaction).
--
-- Fires for the TARGET_GUID character only, once (self-guarded by a KV flag),
-- and applies the identical grant: classic storages via FreeQuestAccessTable +
-- Primal Ordeal storage + Soul War / Rotten Blood KV access. Harmless for every
-- other player. Bump GRANT_VERSION to re-run after editing the grant.
-- =============================================================================

local TARGET_GUID = 6 -- GOD (players.id = 6)
local GRANT_VERSION = 3 -- bumped: furious-crater floor-access now set via fresh scope chain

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
		logger.warn("[GodGrantAccess] FreeQuestAccessTable is nil; classic quest storages NOT granted")
	end
	for _, q in ipairs(extraStorages) do
		local ok, storage = pcall(q.resolve)
		if ok and storage then
			player:setStorageValue(storage, q.value)
			count = count + 1
		else
			logger.warn("[GodGrantAccess] skipped extra storage '" .. q.name .. "' (not found on this data set)")
		end
	end
	return count
end

local function grantKvAccess(player)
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

	local rb = player:kv():scoped("rotten-blood-quest")
	rb:set("access", 5)
	rb:set("taints", 4)
	local future = os.time() + 72 * 60 * 60
	for _, boss in ipairs({ "murcion", "chagorz", "ichgahal", "vemiath" }) do
		rb:scoped(boss):set("cooldown", future)
	end
end

local grantAccess = CreatureEvent("GodGrantAccess")

function grantAccess.onLogin(player)
	if player:getGuid() ~= TARGET_GUID then
		return true
	end

	local flag = player:kv():scoped("god-access")
	if (flag:get("granted") or 0) >= GRANT_VERSION then
		return true
	end

	local storageCount = grantClassicStorages(player)
	grantKvAccess(player)
	flag:set("granted", GRANT_VERSION)

	player:sendTextMessage(
		MESSAGE_EVENT_ADVANCE,
		"Quest access granted: " .. storageCount .. " classic quest storages + Soul War / Rotten Blood access flags."
	)
	logger.info("[GodGrantAccess] granted " .. storageCount .. " classic storages + KV access flags to '" .. player:getName() .. "' (guid " .. player:getGuid() .. ")")
	return true
end

grantAccess:register()
