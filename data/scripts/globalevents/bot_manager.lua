-- ============================================================================
-- Bot Manager -- Load bots on startup
-- Bots load at their last saved position (players.posx/y/z from normal server save).
-- Inactive bots are truly offline — removed from the world when deactivated.
-- Use /cavebot <name> active|inactive to control bots.
-- ============================================================================

-- Staging position — kept as fallback for brand-new bots with no prior loginPosition.
-- INACTIVE_STAGING_POS is no longer used as the "home" for inactive bots.
-- local INACTIVE_STAGING_POS = Position(31970, 32283, 7)

local function getRecentPlayerLevels(referencePlayerGuids)
	local recentLoginSeconds = 30 * 24 * 60 * 60
	local query = "SELECT DISTINCT p.`level` FROM `players` p INNER JOIN `accounts` a ON a.`id` = p.`account_id`"
		.. " WHERE p.`account_id` <> " .. BOT_CONFIG.BOT_ACCOUNT_ID
		.. " AND p.`deletion` = 0 AND p.`group_id` = 1 AND a.`type` = 1"
		.. " AND p.`lastlogin` >= UNIX_TIMESTAMP() - " .. recentLoginSeconds
	if referencePlayerGuids then
		query = query .. " AND p.`id` IN (" .. table.concat(referencePlayerGuids, ",") .. ")"
	end
	local resultId = db.storeQuery(query)
	local levels = {}
	if resultId then
		repeat
			levels[#levels + 1] = Result.getNumber(resultId, "level")
		until not Result.next(resultId)
		Result.free(resultId)
	end
	return levels
end

-- Resolve references against saved levels once, before scheduling any loads.
local function selectNearestPopulation(bots, referenceConfig, target)
	local byGuid, references = {}, {}
	for _, bot in ipairs(bots) do byGuid[bot.id] = bot end
	local playerLevelGap, referencePlayerGuids
	for offset, token in (referenceConfig .. ","):gmatch("()(.-),") do
		local playerSpec = offset == 1 and token:match("^%s*players(%S*)%s*$")
		if playerSpec then
			local gapSpec, guidList = playerSpec:match("^([^@]*)@(.+)$")
			gapSpec = gapSpec or playerSpec
			if gapSpec == "" then
				playerLevelGap = math.huge -- Rank all candidates when no level gap is configured.
			else
				local digits = gapSpec:match("^:([1-9]%d*)$")
				playerLevelGap = digits and tonumber(digits)
				if not playerLevelGap or playerLevelGap == math.huge then
					return nil, "player level gap must be a positive integer when configured"
				end
			end
			if guidList then
				referencePlayerGuids = {}
				for guid in (guidList .. "+"):gmatch("(.-)%+") do
					if not guid:match("^[1-9]%d*$") then
						return nil, "player references must be positive character GUIDs separated by +"
					end
					referencePlayerGuids[#referencePlayerGuids + 1] = guid
				end
			end
		else
			local digits = token:match("^%s*(%d+)%s*$")
			local guid = digits and tonumber(digits)
			if not guid or not byGuid[guid] then
				return nil, "expected an available bot GUID or an initial players reference"
			end
			references[guid] = byGuid[guid].level
		end
	end
	local referenceCount = 0
	for _ in pairs(references) do referenceCount = referenceCount + 1 end
	if target < referenceCount then
		return nil, "botPlayersOnline must include every reference bot"
	end
	local referenceLevels = references
	if playerLevelGap then
		referenceLevels = getRecentPlayerLevels(referencePlayerGuids)
		if #referenceLevels == 0 then
			logger.warn("[BotManager] No recent player levels available; only explicitly requested reference bots can load.")
		end
	end
	for _, bot in ipairs(bots) do
		bot.distance = math.huge
		for _, level in pairs(referenceLevels) do
			bot.distance = math.min(bot.distance, math.abs(bot.level - level))
		end
	end
	table.sort(bots, function(a, b)
		local aReference, bReference = references[a.id] ~= nil, references[b.id] ~= nil
		if aReference ~= bReference then return aReference end
		if a.distance ~= b.distance then return a.distance < b.distance end
		return a.id < b.id
	end)
	local names = {}
	for i = 1, math.min(target, #bots) do
		local bot = bots[i]
		if playerLevelGap and not references[bot.id] and (bot.distance == math.huge or bot.distance > playerLevelGap) then
			break
		end
		names[i] = bot.name
	end
	return names
end

-- Quest/access storages (wagons, shrines, levers, teleports). Applied to each bot right after
-- Game.loadBotPlayer succeeds, BEFORE an earlier batch can hibernate and leave BotPlayers
-- (#11/#12 durability, #57): a hibernating bot keeps the same Player object in the hibernation
-- pool, so its storages must already be set on it here.
local questAccessCount = 0
local questAccessFailures = 0
local botQuestStorages
local function initializeBotQuestAccess(player)
	if not botQuestStorages then
		botQuestStorages = {
			-- The New Frontier (Farmine access — full quest complete)
			[Storage.Quest.U8_54.TheNewFrontier.Questline] = 29,  -- final state per freequests
			[Storage.Quest.U8_54.TheNewFrontier.Mission01] = 3,
			[Storage.Quest.U8_54.TheNewFrontier.Mission02[1]] = 4,
			[Storage.Quest.U8_54.TheNewFrontier.Mission02.Beaver1] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.Mission02.Beaver2] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.Mission02.Beaver3] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.Mission03] = 3,
			[Storage.Quest.U8_54.TheNewFrontier.Mission04] = 2,
			[Storage.Quest.U8_54.TheNewFrontier.Mission05[1]] = 2,
			[Storage.Quest.U8_54.TheNewFrontier.Mission05.KingTibianus] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.Mission05.Leeland] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.Mission05.Angus] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.Mission05.Wyrdin] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.Mission05.Telas] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.Mission05.Humgolf] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.Mission06] = 5,
			[Storage.Quest.U8_54.TheNewFrontier.Mission07[1]] = 2,
			[Storage.Quest.U8_54.TheNewFrontier.Mission08] = 2,
			[Storage.Quest.U8_54.TheNewFrontier.Mission09[1]] = 3,
			[Storage.Quest.U8_54.TheNewFrontier.Mission10[1]] = 2,
			[Storage.Quest.U8_54.TheNewFrontier.Mission10.MagicCarpetDoor] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.TomeofKnowledge] = 12,  -- all 10 tome rewards from Cael (Snake Teleport, Corruption Hole, Zao Palace, etc.)
			[Storage.Quest.U8_54.TheNewFrontier.ZaoPalaceDoors] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.SnakeHeadTeleport] = 1,
			[Storage.Quest.U8_54.TheNewFrontier.CorruptionHole] = 1,
			-- Children of the Revolution (Dragonblaze Peaks / Muggy Plains teleport access — quest shown complete)
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.Questline] = 21,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.Mission00] = 2,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.Mission01] = 3,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.Mission02] = 5,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.Mission03] = 3,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.Mission04] = 6,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.Mission05] = 3,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.SpyBuilding01] = 1,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.SpyBuilding02] = 1,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.SpyBuilding03] = 1,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.StrangeSymbols] = 1,
			[Storage.Quest.U8_54.ChildrenOfTheRevolution.teleportAccess] = 1,
			-- Wrath of the Emperor (Zao teleport network — mystic flames at (33136,31248/9,6) need TeleportAccess.Rebel + BossRoom)
			[Storage.Quest.U8_6.WrathOfTheEmperor.Questline] = 29,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission01] = 3,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission02] = 3,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission03] = 3,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission04] = 3,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission05] = 3,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission06] = 5,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission07] = 6,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission08] = 2,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission09] = 2,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission10] = 6,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission11] = 2,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Mission12] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.TeleportAccess.Rebel] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.TeleportAccess.Zlak] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.TeleportAccess.Zizzle] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.TeleportAccess.SleepingDragon] = 2,
			[Storage.Quest.U8_6.WrathOfTheEmperor.TeleportAccess.InnerSanctum] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.TeleportAccess.AwarnessEmperor] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.TeleportAccess.Wote10] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.TeleportAccess.BossRoom] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Bosses.Fury] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Bosses.Wrath] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Bosses.Scorn] = 1,
			[Storage.Quest.U8_6.WrathOfTheEmperor.Bosses.Spite] = 1,
			-- Threatened Dreams (Feyrist shrine access)
			[Storage.Quest.U11_40.ThreatenedDreams.Mission01[1]] = 16,
			-- In Service of Yalahar (all 6 city gates: Alchemist/Trade/Arena/Cemetery/Sunken/Factory — quest shown complete)
			[Storage.Quest.U8_4.InServiceOfYalahar.TheWayToYalahar] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.Questline] = 51,  -- >= 45 unlocks all gate mechanisms
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission01] = 6,
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission02] = 8,
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission03] = 6,
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission04] = 6,
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission05] = 8,
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission06] = 5,
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission07] = 5,
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission08] = 4,
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission09] = 2,
			[Storage.Quest.U8_4.InServiceOfYalahar.Mission10] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SewerPipe01] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SewerPipe02] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SewerPipe03] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SewerPipe04] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.DiseasedDan] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.DiseasedBill] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.DiseasedFred] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.AlchemistFormula] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.BadSide] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.GoodSide] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.MrWestDoor] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.MrWestStatus] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.TamerinStatus] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.MorikSummon] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.QuaraState] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.QuaraSplasher] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.QuaraSharptooth] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.QuaraInky] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.MatrixState] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.NotesPalimuth] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.NotesAzerus] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.DoorToAzerus] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.DoorToBog] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.DoorToLastFight] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.DoorToMatrix] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.DoorToQuara] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SearoutesAroundYalahar.TownsCounter] = 5,
			[Storage.Quest.U8_4.InServiceOfYalahar.SearoutesAroundYalahar.AbDendriel] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SearoutesAroundYalahar.Darashia] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SearoutesAroundYalahar.Venore] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SearoutesAroundYalahar.Ankrahmun] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SearoutesAroundYalahar.PortHope] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SearoutesAroundYalahar.Thais] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SearoutesAroundYalahar.LibertyBay] = 1,
			[Storage.Quest.U8_4.InServiceOfYalahar.SearoutesAroundYalahar.Carlin] = 1,
			-- Forgotten Knowledge (Thais fire portal hub + all element teleports — quest shown complete)
			[Storage.Quest.U11_02.ForgottenKnowledge.Tomes] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessDeath] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessViolet] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessEarth] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessFire] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessIce] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessGolden] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessLast] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessPortals] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessMachine] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.AccessLavaTeleport] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.LadyTenebrisKilled] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.LloydKilled] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.ThornKnightKilled] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.DragonkingKilled] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.HorrorKilled] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.TimeGuardianKilled] = 1,
			[Storage.Quest.U11_02.ForgottenKnowledge.LastLoreKilled] = 1,
			-- The Secret Library (full questline complete — Asura Palace mirror, Lotus/Eye Key chests, library teleport)
			[Storage.Quest.U11_80.TheSecretLibrary.Questlog] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.LibraryPermission] = 7,  -- 7 = quest done, unlocks library teleport at (32177,31925,7)
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.Questline] = 7,   -- max value (mission complete)
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.FlammingOrchid] = 1,  -- required for Asura Palace mirror (aid 4910)
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.SkeletonNotes] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.StrandHair] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.LotusKey] = 1,     -- chest collected flag (key item: 28476)
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.EyeKey] = 1,       -- chest collected flag (key item: 28477)
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.ScribbledNotes] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.EbonyPiece] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.PeacockBallad] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.BlackSkull] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.SilverChimes] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.Asuras.Fragrance] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.FalconBastion.Questline] = 3,
			[Storage.Quest.U11_80.TheSecretLibrary.FalconBastion.FalconBastionAccess] = 1,
			-- KillingBosses gates the Falcon Bastion doors (>=4), boats (>=3) and boss
			-- entrance (>=5) via actions_doors.lua/movements_bossEntrance.lua. 5 = all open.
			-- Required by the "Falcons" hunt route (use: waypoints land on these doors).
			[Storage.Quest.U11_80.TheSecretLibrary.FalconBastion.KillingBosses] = 5,
			[Storage.Quest.U11_80.TheSecretLibrary.Darashia.Questline] = 9,
			[Storage.Quest.U11_80.TheSecretLibrary.LiquidDeath.Questline] = 8,
			[Storage.Quest.U11_80.TheSecretLibrary.MoTA.Questline] = 8,
			[Storage.Quest.U11_80.TheSecretLibrary.MoTA.LeverPermission] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.MoTA.FinalBasin] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.MoTA.SkullSample] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.MoTA.YellowGem] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.MoTA.GreenGem] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.MoTA.RedGem] = 1,
			[Storage.Quest.U11_80.TheSecretLibrary.SmallIslands.Questline] = 4,
			-- Kilmaresh (Issavi sphynx caves / Cobra Bastion region access — mirrors freequests).
			[Storage.Quest.U12_20.KilmareshQuest.AccessDoor] = 1,
			[Storage.Quest.U12_20.KilmareshQuest.Second.Investigating] = 1,
			[Storage.Quest.U12_20.KilmareshQuest.Sixth.GryphonMask] = 1,
			[Storage.Quest.U12_20.KilmareshQuest.Sixth.MirrorMask] = 1,
			[Storage.Quest.U12_20.KilmareshQuest.Sixth.IvoryMask] = 1,
			[Storage.Quest.U12_20.KilmareshQuest.Sixth.SilverMask] = 1,
			-- Ferumbras Ascension (seal-room hunt access — mirrors freequests + main entrance Access).
			[Storage.Quest.U10_90.FerumbrasAscension.Access] = 1,
			[Storage.Quest.U10_90.FerumbrasAscension.FirstDoor] = 1,
			[Storage.Quest.U10_90.FerumbrasAscension.MonsterDoor] = 1,
			[Storage.Quest.U10_90.FerumbrasAscension.TarbazDoor] = 1,
			[Storage.Quest.U10_90.FerumbrasAscension.HabitatsAccess] = 1,
			[Storage.Quest.U10_90.FerumbrasAscension.TheLordOfTheLiceAccess] = 1,
			[Storage.Quest.U10_90.FerumbrasAscension.Statue] = 1,
			-- The Lost Brother (single-storage quest)
			[Storage.Quest.U10_80.TheLostBrotherQuest] = 3,
			-- Lion's Rock (Darashia inner sanctum — entrance teleport at (33128,32308,8)
			-- gates on Questline >= 4; 11 is the final post-reward value)
			[Storage.Quest.U10_70.LionsRock.Questline] = 11,
			[Storage.Quest.U10_70.LionsRock.OuterSanctum.Skeleton] = 1,
			[Storage.Quest.U10_70.LionsRock.OuterSanctum.LionsStrength] = 1,
			[Storage.Quest.U10_70.LionsRock.OuterSanctum.LionsBeauty] = 1,
			[Storage.Quest.U10_70.LionsRock.OuterSanctum.LionsTears] = 1,
			[Storage.Quest.U10_70.LionsRock.InnerSanctum.SnakeSign] = 1,
			[Storage.Quest.U10_70.LionsRock.InnerSanctum.LizardSign] = 1,
			[Storage.Quest.U10_70.LionsRock.InnerSanctum.ScorpionSign] = 1,
			[Storage.Quest.U10_70.LionsRock.InnerSanctum.HyenaSign] = 1,
			[Storage.Quest.U10_70.LionsRock.InnerSanctum.Message] = 1,
			-- Wagon Ticket (Kazordoon ore wagons — year 2099)
			[Storage.WagonTicket] = 2147483647,  -- max INT32 (~year 2038)
		}
	end
	for key, value in pairs(botQuestStorages) do
		player:setStorageValue(key, value)
	end
	questAccessCount = questAccessCount + 1
end

-- Startup: load all bot players from database
local botStartup = GlobalEvent("BotStartup")

function botStartup.onStartup()
	-- Clear stale cast_broadcasters from previous run/crash. Runs even with bots disabled:
	-- human casts lost at shutdown or in a crash rely on it (CastPublisher, issue #13).
	db.query("DELETE FROM `cast_broadcasters`")

	if BOT_CONFIG.MASTER_DISABLE then
		logger.warn("[BotManager] MASTER_DISABLE=true — bot startup skipped (lag-investigation Test 1)")
		return true
	end
	logger.info("[BotManager] Starting bot system...")

	-- BOT_LIVENESS_PACK Phase C.1: visual-identity reroll. Every server restart
	-- shuffles each bot's looktype + addons + colors + mount + mount colors.
	-- Bots ALREADY own the full catalog (mounts + outfits via player_storage seeded
	-- by tools/bot_population_generator/generate.py) — these UPDATEs just pick a
	-- different row from the owned set. Runs BEFORE Game.loadBotPlayer below so
	-- the in-memory Player object reads the fresh values on load. ~3 sync queries,
	-- ~150ms total blocking time (negligible vs the rest of startup).
	-- Only triggers at GLOBALEVENT_STARTUP — /cavebot reload does NOT hit this
	-- path (it goes through createBotEngine + bot re-registration without touching
	-- this onStartup), which matches the user's "reroll every daily restart" intent.
	if configManager.getBoolean(configKeys.BOT_PERSONALITY_REROLL_ON_RESTART) then
		logger.info("[BotManager] Rerolling visual identity (looktype + addons + colors + mount) for all bots...")
		-- 1. Pick a random OWNED outfit (lookType<<16|addons) per bot from player_storage.
		--    MySQL 8.0 window function — runs in <100ms for ~123k storage rows.
		db.query([[
			UPDATE players p
			INNER JOIN (
				SELECT player_id, value,
				       ROW_NUMBER() OVER (PARTITION BY player_id ORDER BY RAND()) AS rn
				  FROM player_storage
				 WHERE `key` BETWEEN 10001001 AND 10001500
			) s ON p.id = s.player_id AND s.rn = 1
			   SET p.looktype = FLOOR(s.value / 65536),
			       p.lookaddons = FLOOR(RAND() * 4)
			 WHERE p.account_id = ]] .. BOT_CONFIG.BOT_ACCOUNT_ID)
		-- 2. Randomize the four outfit-color bytes + four mount-color bytes (palette 0..132).
		db.query([[
			UPDATE players SET
			  lookbody      = FLOOR(RAND() * 133),
			  lookfeet      = FLOOR(RAND() * 133),
			  lookhead      = FLOOR(RAND() * 133),
			  looklegs      = FLOOR(RAND() * 133),
			  lookmountbody = FLOOR(RAND() * 133),
			  lookmountfeet = FLOOR(RAND() * 133),
			  lookmounthead = FLOOR(RAND() * 133),
			  lookmountlegs = FLOOR(RAND() * 133)
			WHERE account_id = ]] .. BOT_CONFIG.BOT_ACCOUNT_ID)
		-- 3. Pick a random mount id 1..235 as the current mount. mountChancePct (in
		--    bot_engine.cpp activateBot) decides whether the bot is actually mounted.
		db.query([[
			UPDATE player_storage ps
			INNER JOIN players p ON p.id = ps.player_id
			   SET ps.value = FLOOR(1 + RAND() * 235)
			 WHERE p.account_id = ]] .. BOT_CONFIG.BOT_ACCOUNT_ID .. [[
			   AND ps.`key` = 10002011]])
		logger.info("[BotManager] Visual identity reroll complete.")
	end

	-- Ensure staging tile exists for brand-new bots that have no prior loginPosition
	Game.createTile(Position(31970, 32283, 7), true)

	-- Fetch the full pool: either rank by current reference levels or stratify
	-- across IDs so a smaller population still covers the seeded level range.
	local query = "SELECT `id`, `name`, `level` FROM `players` WHERE `account_id` = " .. BOT_CONFIG.BOT_ACCOUNT_ID
		.. " AND `deletion` = 0 ORDER BY `id` ASC"

	local resultId = db.storeQuery(query)

	if not resultId then
		logger.warn("[BotManager] No bot players found in database (account_id=" ..
			BOT_CONFIG.BOT_ACCOUNT_ID .. ")")
		return true
	end

	local referenceConfig = configManager.getString(configKeys.BOT_POPULATION_REFERENCE_BOTS)
	local nearestMode = referenceConfig:match("%S") ~= nil
	local allBotNames, bots = {}, {}
	repeat
		local name = Result.getString(resultId, "name")
		table.insert(allBotNames, name)
		if nearestMode then
			table.insert(bots, { id = Result.getNumber(resultId, "id"), name = name, level = Result.getNumber(resultId, "level") })
		end
	until not Result.next(resultId)
	Result.free(resultId)

	-- Stratified selection: evenly-spaced indices across [1, total] so we get diverse levels
	-- + vocations regardless of TARGET_ONLINE. Deterministic across restarts so
	-- bot_state_persistence rows stay coherent.
	local total = #allBotNames
	local target = BOT_CONFIG.TARGET_ONLINE
	local botNames = {}
	if nearestMode then
		local selectionError
		botNames, selectionError = selectNearestPopulation(bots, referenceConfig, target)
		if not botNames then
			logger.error("[BotManager] Population selection stopped: " .. selectionError)
			return true
		end
		logger.info("[BotManager] Selected " .. #botNames .. " bots by nearest reference level (references included).")
	end

	-- 2026-05-28 test override: when target == 1 AND BOT_CONFIG.SINGLE_BOT_NAME is set,
	-- load that specific bot (useful for isolated cast-watch perf testing on a chosen
	-- high-level character rather than the lowest-id bot stratification picker would return).
	if not nearestMode and target == 1 and BOT_CONFIG.SINGLE_BOT_NAME and BOT_CONFIG.SINGLE_BOT_NAME ~= "" then
		local found = false
		for _, n in ipairs(allBotNames) do
			if n == BOT_CONFIG.SINGLE_BOT_NAME then
				table.insert(botNames, n)
				found = true
				break
			end
		end
		if not found then
			logger.warn("[BotManager] SINGLE_BOT_NAME '" .. BOT_CONFIG.SINGLE_BOT_NAME ..
				"' not in DB; falling back to stratified pick")
		end
	end

	if not nearestMode and #botNames == 0 then
		if target >= total then
			botNames = allBotNames
		else
			for i = 0, target - 1 do
				local idx = math.floor(i * total / target) + 1
				table.insert(botNames, allBotNames[idx])
			end
		end

		-- 2026-05-28 extension: when target > 1 AND SINGLE_BOT_NAME is set, ensure the
		-- named bot is in the picked set. If missing, replace the last entry with it.
		-- Keeps the stratified diversity while guaranteeing the cast-watched bot is loaded.
		if target > 1 and BOT_CONFIG.SINGLE_BOT_NAME and BOT_CONFIG.SINGLE_BOT_NAME ~= "" then
			local already = false
			for _, n in ipairs(botNames) do
				if n == BOT_CONFIG.SINGLE_BOT_NAME then already = true; break end
			end
			if not already then
				-- Verify the named bot exists in DB
				local existsInDB = false
				for _, n in ipairs(allBotNames) do
					if n == BOT_CONFIG.SINGLE_BOT_NAME then existsInDB = true; break end
				end
				if existsInDB then
					botNames[#botNames] = BOT_CONFIG.SINGLE_BOT_NAME
					logger.info("[BotManager] Forced inclusion of '" .. BOT_CONFIG.SINGLE_BOT_NAME ..
						"' replacing last stratified pick")
				else
					logger.warn("[BotManager] SINGLE_BOT_NAME '" .. BOT_CONFIG.SINGLE_BOT_NAME ..
						"' not in DB; using stratified pick as-is")
				end
			end
		end
	end

	logger.info("[BotManager] Found " .. total .. " bots in database, loading "
		.. #botNames .. (nearestMode and " (nearest reference levels)" or " (stratified across level/vocation)") .. " as INACTIVE...")

	-- Yield after every load. Back off when registration is expensive or a
	-- timer runs late, then recover gradually as the dispatcher catches up.
	local batchSize = 50 -- Progress and online visibility updates only.
	local minDelayMs, maxDelayMs = 100, 1000
	local nextDelayMs = minDelayMs
	local loadedCount, failedCount = 0, 0
	local loadStartedAt = Game.monotonicMs()
	local function loadNextBot(i, attempt, delay)
		local name = botNames[i]
		if not name then return end
		local due = Game.monotonicMs() + delay
		addEvent(function()
			if Game.getGameState() == GAME_STATE_SHUTDOWN then return end
			local started = Game.monotonicMs()
			local ok, player = pcall(Game.loadBotPlayer, name)
			if not ok then
				logger.error("[BotManager] Error loading bot '{}': {}", name, tostring(player))
				player = nil
			end
			if not player and attempt < 3 then
				loadNextBot(i, attempt + 1, 1000)
				return
			end
			if player then
				local guid = player:getGuid()
				BotPlayers[guid] = player
				loadedCount = loadedCount + 1

				-- Register death handler
				player:registerEvent("BotDeath")
				-- Before anything can hibernate it (#57). Protected: an error here (e.g. a renamed
				-- Storage constant) must not abort the startup -- and would repeat for every bot.
				local qaOk, qaErr = pcall(initializeBotQuestAccess, player)
				if not qaOk then
					questAccessFailures = questAccessFailures + 1
					if questAccessFailures <= 3 then
						logger.error("[BotManager] initializeBotQuestAccess failed for '{}': {}", name, tostring(qaErr))
					end
				end

				-- Log every 10th bot
				if i % 10 == 0 or i == #botNames then
					logger.info("[BotManager] Loaded bot " .. i .. "/" .. #botNames .. ": " .. name)
				end
			else
				failedCount = failedCount + 1
				logger.warn("[BotManager] Failed to load bot: " .. name)
			end

			-- Finalize online visibility and restore persisted states after loading.
			if i == #botNames then
				-- PERF_INVESTIGATION_2026-05-28: sync bot rows into players_online
				-- exactly once after loading completes. Previously Game::updatePlayersOnline
				-- enumerated every active bot guid into a sync INSERT/DELETE pair on the
				-- dispatcher every 10 minutes; at bots=500 that was ~500ms of dispatcher
				-- blockage. The C++ sweep no longer touches bot rows (account_id=65000
				-- filter in DELETE); we replace the whole bot row set here via async
				-- queries so the dispatcher is never blocked, and re-sync on /cavebot
				-- reload too (this same loading path runs on reload).
				if configManager.getBoolean(configKeys.BOT_PLAYERS_SHOW_AS_ONLINE) then
					local botGuids = {}
					for guid, _ in pairs(BotPlayers) do
						table.insert(botGuids, tostring(guid))
					end
					if #botGuids > 0 then
						local guidList = table.concat(botGuids, ",")
						db.botAsyncQuery(string.format(
							"DELETE FROM `players_online` WHERE `player_id` IN (SELECT `id` FROM `players` WHERE `account_id` = 65000) AND `player_id` NOT IN (%s)",
							guidList))
						local valueRows = {}
						for _, g in ipairs(botGuids) do
							table.insert(valueRows, "(" .. g .. ")")
						end
						db.botAsyncQuery("INSERT IGNORE INTO `players_online` (`player_id`) VALUES " .. table.concat(valueRows, ","))
						logger.info("[BotManager] Synced " .. #botGuids .. " bot rows to players_online (async)")
					end
				end

				addEvent(function()
					-- Quest/access storages are set per bot right after its load (#57).
					logger.info("[BotManager] Initialized quest/access storages for {} loaded bots.", questAccessCount)
					if questAccessFailures > 0 then
						logger.error("[BotManager] initializeBotQuestAccess FAILED on {} bot(s) (first 3 errors logged above)", questAccessFailures)
					end
					-- Report what actually loaded, not what was planned.
					logger.info("[BotManager] All {} of {} bots loaded as INACTIVE ({} failed) in {}s.",
						loadedCount, #botNames, failedCount, string.format("%.1f", (Game.monotonicMs() - loadStartedAt) / 1000))
					logger.info("[BotManager] Use '/cavebot <name> active' to activate a bot at your position.")

					-- Check for persisted state restore (500ms after last bot is registered)
					addEvent(function()
						if Game.getGameState() == GAME_STATE_SHUTDOWN then return end
						local cfgResult = db.storeQuery(
							"SELECT `config_value` FROM `bot_startup_config` WHERE `config_key` = 'should_restore_states'"
						)
						if cfgResult then
							local val = Result.getString(cfgResult, "config_value")
							Result.free(cfgResult)
							if val == "1" then
								logger.info("[BotManager] Restore flag set — restoring persisted bot states...")
								-- Finish on the dispatcher before a shutdown can arm the next snapshot.
								if not Game.botRestoreStates() then
									logger.error("[BotManager] Restore failed. Keeping the restore flag.")
								elseif not db.query("UPDATE `bot_startup_config` SET `config_value`='0' WHERE `config_key`='should_restore_states'") then
									logger.error("[BotManager] Could not clear the restore flag.")
								else
									logger.info("[BotManager] Bot state restore complete. Restore flag cleared.")
								end
							else
								logger.info("[BotManager] No restore flag — bots activating fresh.")
							end
						else
							logger.warn("[BotManager] bot_startup_config not found — bots activate fresh.")
						end
					end, 500)
				end, 2000)
			end
			if i % batchSize == 0 or i == #botNames then
				if configManager.getBoolean(configKeys.BOT_PLAYERS_SHOW_AS_ONLINE) then
					db.botAsyncQuery("INSERT IGNORE INTO `players_online` (`player_id`) SELECT `player_id` FROM `bot_active_players`")
				end
				logger.info("[BOT_BATCH] completed " .. i .. "/" .. #botNames .. "; loaded=" .. loadedCount)
			end
			if i < #botNames then
				-- The first event always fires late: onStartup runs inside the server's own startup
				-- task, which keeps the dispatcher busy until the world is up. That is not pressure.
				local lateMs = i > 1 and math.max(0, started - due) or 0
				local pressureMs = math.max(lateMs, Game.monotonicMs() - started)
				-- Leave four times the measured load cost or scheduling lag for
				-- other work. Cap the wait so a busy server still makes progress.
				nextDelayMs = math.max(minDelayMs, math.floor(nextDelayMs / 2), math.min(maxDelayMs, pressureMs * 4))
				loadNextBot(i + 1, 1, nextDelayMs)
			end
		end, delay)
	end
	loadNextBot(1, 1, minDelayMs)

	return true
end

botStartup:register()

-- Population manager: DISABLED — only polls bot_commands table for admin control
-- Max bytes of a command result persisted to bot_commands.result.
-- The column is TEXT (65535 BYTES), and db.escapeString can at worst double the length, so
-- 32000 is the largest provably safe cap. The previous value was 4096, which silently truncated
-- longer replies with no error -- the perf harness reads structured output back through this
-- channel, and a half-JSON reply parses as garbage rather than failing loudly.
local BOT_CMD_RESULT_MAX = 32000

local botManager = GlobalEvent("BotManager")

function botManager.onThink(interval)
	if Game.getGameState() == GAME_STATE_SHUTDOWN then return true end
	-- Global command queue poll (so MySQL-based commands still work).
	-- JITTER FIX 2026-06-10: async — the sync db.storeQuery blocked the dispatcher
	-- for the full round-trip incl. databaseLock convoy behind worker-thread DB
	-- bursts (measured 376ms and 643ms tonight via DB_SYNC_SLOW). Command
	-- processing becomes eventually-consistent within the same 10s window.
	db.botAsyncStoreQuery(
		"SELECT `id`, `bot_name`, `command` FROM `bot_commands` WHERE `processed` = 0 ORDER BY `id` ASC LIMIT 10",
		function(cmdResult)
	if Game.getGameState() == GAME_STATE_SHUTDOWN then
		if cmdResult then Result.free(cmdResult) end
		return
	end
	if cmdResult then
		repeat
			local cmdId = Result.getNumber(cmdResult, "id")
			local botName = Result.getString(cmdResult, "bot_name")
			local cmd = Result.getString(cmdResult, "command")

			local resultText
			-- Global reload: parse `reload [debug,N | debug off]`
			-- _global / reload              → plain hot-reload, preserve current active set
			-- _global / reload debug,1      → hot-reload + activate 1 bot with debug stream
			-- _global / reload debug off    → hot-reload + activate all bots, clear debug
			local low = cmd:lower()
			if botName == "_global" and (low == "reload" or low:match("^reload%s")) then
				local opts = { source = "queue" }
				-- Parse from `cmd` (original case), NOT `low` — bot names must survive.
				local dbgSpec, dbgNames = BotSystem.parseDebugSpec(cmd)
				if dbgSpec then
					opts.debugCount = dbgSpec
					opts.debugBotNames = dbgNames
				end
				local rv = BotSystem.executeReload(opts)
				resultText = (rv and rv.message) or "reload returned nil"
			elseif low == "storages" then
				resultText = BotStorages.dump(botName)
			else
				-- 3rd arg labels the BOT_TEST_HARNESS `cmd` audit record only.
				resultText = Game.botCommand(botName, cmd, "queue") or ""
				-- Reply text is data, not a format string: JSON replies carry braces.
				logger.info("[BotManager] Command '{}' for '{}': {}", cmd, botName, resultText)
			end

			-- Persist result + timestamp (mark processed in same statement)
			db.botAsyncQuery(string.format(
				"UPDATE `bot_commands` SET `processed` = 1, `result` = %s, `executed_at` = %d WHERE `id` = %d",
				db.escapeString(resultText:sub(1, BOT_CMD_RESULT_MAX)), os.time(), cmdId))
		until not Result.next(cmdResult)
		Result.free(cmdResult)
	end
	end)

	return true
end

botManager:interval(BOT_CONFIG.MANAGER_INTERVAL)
botManager:register()
