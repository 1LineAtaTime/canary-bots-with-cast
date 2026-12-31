-- The Dream Scar arena champions, in the order they follow each other: one step at every server save.
DreamScar = {
	bosses = {
		{ name = "Plagueroot", map = "plagueroot", storageTimer = Storage.Quest.U12_00.TheDreamCourts.DreamScarGlobal.PlagueRootTimer },
		{ name = "Malofur Mangrinder", map = "malofur_mangrinder", storageTimer = Storage.Quest.U12_00.TheDreamCourts.DreamScarGlobal.MalofurTimer },
		{ name = "Maxxenius", map = "maxxenius", storageTimer = Storage.Quest.U12_00.TheDreamCourts.DreamScarGlobal.MaxxeniusTimer },
		{ name = "Alptramun", map = "alptramun", storageTimer = Storage.Quest.U12_00.TheDreamCourts.DreamScarGlobal.AlptramunTimer },
		{ name = "Izcandar the Banished", map = "izcandar_the_banished", storageTimer = Storage.Quest.U12_00.TheDreamCourts.DreamScarGlobal.IzcandarTimer },
	},
}

--- Get the champion of the arena. The first call after a server save moves the rotation on by one;
--- a restart between two server saves keeps the champion. The result is kept until the next restart,
--- so the arena map, the lever and the teleport always agree.
---@return table The champion: { name, map, storageTimer }
function DreamScar.getBoss()
	if DreamScar.current then
		return DreamScar.current
	end

	local kv = KV.scoped("quest"):scoped("the-dream-courts"):scoped("dream-scar")
	local lastServerSave = GetLastServerSave()
	local index = kv:get("boss-index")
	if not index or not DreamScar.bosses[index] then
		index = math.random(#DreamScar.bosses)
		kv:set("boss-index", index)
		kv:set("server-save", lastServerSave)
	elseif kv:get("server-save") ~= lastServerSave then
		index = index % #DreamScar.bosses + 1
		kv:set("boss-index", index)
		kv:set("server-save", lastServerSave)
	end

	DreamScar.current = DreamScar.bosses[index]
	return DreamScar.current
end
