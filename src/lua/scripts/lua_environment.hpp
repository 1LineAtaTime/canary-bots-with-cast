/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#pragma once

#include "creatures/combat/combat.hpp"
#include "declarations.hpp"
#include "lua/scripts/lua_garbage_cycle.hpp"
#include "lua/scripts/luascript.hpp"
#include "items/weapons/weapons.hpp"

#include "lua/global/lua_timer_event_descr.hpp"

class AreaCombat;
class Combat;
class Cylinder;
class Game;
class GlobalFunctions;

class LuaEnvironment : public LuaScriptInterface {
public:
	static bool shuttingDown;

	LuaEnvironment();
	~LuaEnvironment() override;

	lua_State* getLuaState() override;

	// non-copyable
	LuaEnvironment(const LuaEnvironment &) = delete;
	LuaEnvironment &operator=(const LuaEnvironment &) = delete;

	static LuaEnvironment &getInstance();

	bool initState() override;
	bool reInitState() override;
	bool closeState() override;

	LuaScriptInterface* getTestInterface();

	const std::unique_ptr<AreaCombat> &getAreaObject(uint32_t id) const;
	uint32_t createAreaObject(LuaScriptInterface* interface);
	void clearAreaObjects(LuaScriptInterface* interface);
	static bool isShuttingDown() {
		return shuttingDown;
	}

	// Everything at once. Stops the server for as long as it takes: only for the shutdown.
	void collectGarbage() const;

	// Every second. Starts a cycle once the scripts have made enough garbage, and does its work in slices of a few
	// milliseconds, spread over the next seconds.
	void checkGarbage();

	// Applies allowLuaShellAccess once per state, as soon as config.lua is loaded.
	void applyShellAccessSetting();

private:
	bool shellAccessApplied = false;

	void executeTimerEvent(uint32_t eventIndex);
	void runGarbageSlice();

	std::unordered_map<uint32_t, LuaTimerEventDesc> timerEvents;
	uint32_t lastEventTimerId = 1;

	LuaGarbageCycle garbageCycle;
	uint64_t garbageSliceEventId = 0;
	int garbageStartKb = 0; // the heap size at which the next cycle begins

	// What the cycles of the last minute cost, for the log.
	struct {
		uint32_t checks = 0;
		uint32_t cycles = 0;
		uint32_t slices = 0;
		int64_t totalUs = 0;
		int64_t longestUs = 0;
		int64_t longestStepUs = 0;
		int heapKb = 0;
	} garbageWindow;

	phmap::flat_hash_map<uint32_t, std::unique_ptr<AreaCombat>> areaMap;
	phmap::flat_hash_map<LuaScriptInterface*, std::vector<uint32_t>> areaIdMap;
	uint32_t lastAreaId = 0;

	LuaScriptInterface* testInterface = nullptr;

	friend class LuaScriptInterface;
	friend class GlobalFunctions;
	friend class CombatSpell;
};

constexpr auto g_luaEnvironment = LuaEnvironment::getInstance;
