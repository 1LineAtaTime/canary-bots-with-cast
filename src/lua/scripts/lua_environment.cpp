/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "lua/scripts/lua_environment.hpp"
#include "config/configmanager.hpp"

#include "declarations.hpp"
#include "lua/functions/lua_functions_loader.hpp"
#include "lua/scripts/script_environment.hpp"
#include "lua/global/lua_timer_event_descr.hpp"
#include "game/scheduling/dispatcher.hpp"
#include "lib/di/container.hpp"
#include "lib/logging/bot_log.hpp"

namespace {
	constexpr auto GARBAGE_SLICE_BUDGET = std::chrono::milliseconds(2);
	constexpr uint32_t GARBAGE_SLICE_INTERVAL_MS = 50;
	// One piece of a cycle can't be split, and it grows with the garbage since the last cycle. So the cycles follow the
	// garbage and not the clock. Measured with 200 awake bots: 27 to 49 ms after 40 MB, 12 to 14 ms after 8 MB, 7 to 9 ms
	// after 4 MB (then all cycles together take 2 % of the game thread; with a few awake bots far less).
	constexpr int GARBAGE_GROWTH_KB = 4096;
	constexpr uint32_t GARBAGE_LOG_CHECKS = 60;
}

bool LuaEnvironment::shuttingDown = false;

LuaEnvironment &LuaEnvironment::getInstance() {
	return inject<LuaEnvironment>();
}

static const std::unique_ptr<AreaCombat> &AreaCombatNull {};

LuaEnvironment::LuaEnvironment() :
	LuaScriptInterface("Main Interface") { }

LuaEnvironment::~LuaEnvironment() {
	if (!testInterface) {
	}

	LuaEnvironment::shuttingDown = true;
	closeState();
}

lua_State* LuaEnvironment::getLuaState() {
	if (LuaEnvironment::isShuttingDown()) {
		return luaState;
	}

	if (luaState == nullptr) {
		initState();
	}

	return luaState;
}

bool LuaEnvironment::initState() {
	luaState = luaL_newstate();
	shellAccessApplied = false;
	Lua::load(luaState);
	applyShellAccessSetting();
	runningEventId = EVENT_ID_USER;

	return true;
}

void LuaEnvironment::applyShellAccessSetting() {
	// The state can be created before config.lua is read (Game's members at startup);
	// CanaryServer::loadModules() calls this again once the setting is known.
	if (shellAccessApplied || !luaState || !g_configManager().isLoaded()) {
		return;
	}
	shellAccessApplied = true;
	if (g_configManager().getBoolean(ALLOW_LUA_SHELL_ACCESS)) {
		g_logger().warn("Lua scripts can start programs and load native code; set allowLuaShellAccess = false in config.lua to stop that");
	} else {
		Lua::closeShellAccess(luaState);
	}
}

bool LuaEnvironment::reInitState() {
	// TODO(lgrossi): get children, reload children
	closeState();
	return initState();
}

bool LuaEnvironment::closeState() {
	if (!luaState) {
		return false;
	}

	for (const auto &areaEntry : areaIdMap) {
		clearAreaObjects(areaEntry.first);
	}

	for (auto &timerEntry : timerEvents) {
		LuaTimerEventDesc timerEventDesc = std::move(timerEntry.second);
		for (const int32_t parameter : timerEventDesc.parameters) {
			luaL_unref(luaState, LUA_REGISTRYINDEX, parameter);
		}
		luaL_unref(luaState, LUA_REGISTRYINDEX, timerEventDesc.function);
	}

	areaIdMap.clear();
	timerEvents.clear();
	cacheFiles.clear();

	garbageCycle.reset();
	garbageStartKb = 0;
	lua_close(luaState);
	luaState = nullptr;
	return true;
}

LuaScriptInterface* LuaEnvironment::getTestInterface() {
	if (!testInterface) {
		testInterface = new LuaScriptInterface("Test Interface");
		testInterface->initState();
	}
	return testInterface;
}

const std::unique_ptr<AreaCombat> &LuaEnvironment::getAreaObject(uint32_t id) const {
	const auto it = areaMap.find(id);
	if (it == areaMap.end()) {
		return AreaCombatNull;
	}
	return it->second;
}

uint32_t LuaEnvironment::createAreaObject(LuaScriptInterface* interface) {
	areaMap[++lastAreaId] = std::make_unique<AreaCombat>();
	areaIdMap[interface].push_back(lastAreaId);
	return lastAreaId;
}

void LuaEnvironment::clearAreaObjects(LuaScriptInterface* interface) {
	const auto it = areaIdMap.find(interface);
	if (it == areaIdMap.end()) {
		return;
	}

	for (uint32_t id : it->second) {
		auto itt = areaMap.find(id);
		if (itt != areaMap.end()) {
			areaMap.erase(itt);
		}
	}
	it->second.clear();
}

void LuaEnvironment::executeTimerEvent(uint32_t eventIndex) {
	const auto it = timerEvents.find(eventIndex);
	if (it == timerEvents.end()) {
		return;
	}

	LuaTimerEventDesc timerEventDesc = std::move(it->second);
	timerEvents.erase(it);

	// push function
	lua_rawgeti(luaState, LUA_REGISTRYINDEX, timerEventDesc.function);

	// push parameters
	for (const auto parameter : std::views::reverse(timerEventDesc.parameters)) {
		lua_rawgeti(luaState, LUA_REGISTRYINDEX, parameter);
	}

	// call the function
	if (reserveScriptEnv()) {
		ScriptEnvironment* env = getScriptEnv();
		env->setTimerEvent();
		env->setScriptId(timerEventDesc.scriptId, this);
		callFunction(timerEventDesc.parameters.size());
	} else {
		g_logger().error("[LuaEnvironment::executeTimerEvent - Lua file {}] "
		                 "Call stack overflow. Too many lua script calls being nested",
		                 getLoadingFile());
	}

	// free resources
	luaL_unref(luaState, LUA_REGISTRYINDEX, timerEventDesc.function);
	for (const auto parameter : timerEventDesc.parameters) {
		luaL_unref(luaState, LUA_REGISTRYINDEX, parameter);
	}
}

void LuaEnvironment::collectGarbage() const {
	// prevents recursive collects
	static bool collecting = false;
	if (!collecting) {
		collecting = true;

		// we must collect two times because __gc metamethod
		// is called on uservalues only the second time
		for (int i = -1; ++i < 2;) {
			lua_gc(luaState, LUA_GCCOLLECT, 0);
		}

		collecting = false;
	}
}

void LuaEnvironment::checkGarbage() {
	if (!luaState) {
		return;
	}

	if (++garbageWindow.checks >= GARBAGE_LOG_CHECKS) {
		const auto &w = garbageWindow;
		if (w.cycles > 0) {
			botlog::debug("[LUA_GC] window={}s cycles={} slices={} total={:.1f}ms longest={:.1f}ms longest_step={:.1f}ms heap={}KB", w.checks, w.cycles, w.slices, w.totalUs / 1000.0, w.longestUs / 1000.0, w.longestStepUs / 1000.0, w.heapKb);
		}
		garbageWindow = {};
	}

	if (garbageCycle.running()) {
		if (garbageSliceEventId == 0) {
			runGarbageSlice(); // its next slice got lost
		}
	} else if (lua_gc(luaState, LUA_GCCOUNT, 0) >= garbageStartKb) {
		garbageCycle.start(luaState);
		runGarbageSlice();
	}
}

void LuaEnvironment::runGarbageSlice() {
	garbageSliceEventId = 0;
	if (!luaState || !garbageCycle.running()) {
		return;
	}

	if (!garbageCycle.runSlice(luaState, GARBAGE_SLICE_BUDGET)) {
		garbageSliceEventId = g_dispatcher().scheduleEvent(
			GARBAGE_SLICE_INTERVAL_MS, [] { g_luaEnvironment().runGarbageSlice(); }, "LuaEnvironment::runGarbageSlice"
		);
		return;
	}

	const auto &report = garbageCycle.report();
	garbageStartKb = report.heapAfterKb + GARBAGE_GROWTH_KB;
	garbageWindow.cycles++;
	garbageWindow.slices += report.slices;
	garbageWindow.totalUs += report.totalUs;
	garbageWindow.longestUs = std::max(garbageWindow.longestUs, report.longestUs);
	garbageWindow.longestStepUs = std::max(garbageWindow.longestStepUs, report.longestStepUs);
	garbageWindow.heapKb = report.heapAfterKb;
}
