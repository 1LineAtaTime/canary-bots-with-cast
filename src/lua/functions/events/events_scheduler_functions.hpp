/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#pragma once

class EventsSchedulerFunctions {
public:
	static void init(lua_State* L);

private:
	static int luaEventsSchedulergetEventSLoot(lua_State* L);
	static int luaEventsSchedulergetEventSBossLoot(lua_State* L);
	static int luaEventsSchedulergetEventSSkill(lua_State* L);
	static int luaEventsSchedulergetEventSExp(lua_State* L);
	static int luaEventsSchedulergetSpawnMonsterSchedule(lua_State* L);
	static int luaEventsSchedulersetSpawnMonsterSchedule(lua_State* L);

	static int luaEventsSchedulerIsActive(lua_State* L);
	static int luaEventsSchedulerGetEvent(lua_State* L);
	static int luaEventsSchedulerGetEvents(lua_State* L);
	static int luaEventsSchedulerGetActiveEvents(lua_State* L);
	static int luaEventsSchedulerForceStart(lua_State* L);
	static int luaEventsSchedulerForceStop(lua_State* L);
	static int luaEventsSchedulerClearOverride(lua_State* L);
	static int luaEventsSchedulerRecomputeRates(lua_State* L);
};
