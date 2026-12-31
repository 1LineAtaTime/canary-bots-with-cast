/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "lua/functions/core/libs/logger_functions.hpp"

#include "lib/logging/bot_log.hpp"
#include "lua/functions/lua_functions_loader.hpp"

namespace {
	// BotLog.<level>(text, ...): same arguments as logger.<level>, formatted only when the level is on.
	int writeBotLog(lua_State* L, botlog::Level level) {
		if (!Lua::isString(L, 1)) {
			Lua::reportErrorFunc("First parameter needs to be a string");
			return 0;
		}
		if (botlog::enabled(level)) {
			botlog::write(level, lua_gettop(L) > 1 ? Lua::getFormatedLoggerMessage(L) : Lua::getString(L, 1));
		}
		return 0;
	}
}

void LoggerFunctions::init(lua_State* L) {
	// Kept for compatibility purposes only, it's deprecated
	Lua::registerTable(L, "Spdlog");
	Lua::registerMethod(L, "Spdlog", "info", LoggerFunctions::luaSpdlogInfo);
	Lua::registerMethod(L, "Spdlog", "warn", LoggerFunctions::luaSpdlogWarn);
	Lua::registerMethod(L, "Spdlog", "error", LoggerFunctions::luaSpdlogError);
	Lua::registerMethod(L, "Spdlog", "debug", LoggerFunctions::luaSpdlogDebug);

	Lua::registerTable(L, "logger");
	Lua::registerMethod(L, "logger", "info", LoggerFunctions::luaLoggerInfo);
	Lua::registerMethod(L, "logger", "warn", LoggerFunctions::luaLoggerWarn);
	Lua::registerMethod(L, "logger", "error", LoggerFunctions::luaLoggerError);
	Lua::registerMethod(L, "logger", "debug", LoggerFunctions::luaLoggerDebug);
	Lua::registerMethod(L, "logger", "trace", LoggerFunctions::luaLoggerTrace);

	// FORK(bot): the playerbots' own level, see lib/logging/bot_log.hpp
	Lua::registerTable(L, "BotLog");
	Lua::registerMethod(L, "BotLog", "debug", LoggerFunctions::luaBotLogDebug);
	Lua::registerMethod(L, "BotLog", "info", LoggerFunctions::luaBotLogInfo);
	Lua::registerMethod(L, "BotLog", "warn", LoggerFunctions::luaBotLogWarn);
	Lua::registerMethod(L, "BotLog", "error", LoggerFunctions::luaBotLogError);
	Lua::registerMethod(L, "BotLog", "slow", LoggerFunctions::luaBotLogSlow);
	Lua::registerMethod(L, "BotLog", "enabled", LoggerFunctions::luaBotLogEnabled);
	Lua::registerMethod(L, "BotLog", "getLevel", LoggerFunctions::luaBotLogGetLevel);
	Lua::registerMethod(L, "BotLog", "setLevel", LoggerFunctions::luaBotLogSetLevel);
	Lua::registerMethod(L, "BotLog", "setBotsLoaded", LoggerFunctions::luaBotLogSetBotsLoaded);
}

int LoggerFunctions::luaSpdlogInfo(lua_State* L) {
	// Spdlog.info(text)
	if (Lua::isString(L, 1)) {
		g_logger().info(Lua::getString(L, 1));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LoggerFunctions::luaSpdlogWarn(lua_State* L) {
	// Spdlog.warn(text)
	if (Lua::isString(L, 1)) {
		g_logger().warn(Lua::getString(L, 1));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LoggerFunctions::luaSpdlogError(lua_State* L) {
	// Spdlog.error(text)
	if (Lua::isString(L, 1)) {
		g_logger().error(Lua::getString(L, 1));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LoggerFunctions::luaSpdlogDebug(lua_State* L) {
	// Spdlog.debug(text)
	if (Lua::isString(L, 1)) {
		g_logger().debug(Lua::getString(L, 1));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Logger
int LoggerFunctions::luaLoggerInfo(lua_State* L) {
	// logger.info(text)
	if (Lua::isString(L, 1)) {
		g_logger().info(Lua::getFormatedLoggerMessage(L));
	} else {
		Lua::reportErrorFunc("First parameter needs to be a string");
	}
	return 1;
}

int LoggerFunctions::luaLoggerWarn(lua_State* L) {
	// logger.warn(text)
	if (Lua::isString(L, 1)) {
		g_logger().warn(Lua::getFormatedLoggerMessage(L));
	} else {
		Lua::reportErrorFunc("First parameter needs to be a string");
	}
	return 1;
}

int LoggerFunctions::luaLoggerError(lua_State* L) {
	// logger.error(text)
	if (Lua::isString(L, 1)) {
		g_logger().error(Lua::getFormatedLoggerMessage(L));
	} else {
		Lua::reportErrorFunc("First parameter needs to be a string");
	}

	return 1;
}

int LoggerFunctions::luaLoggerDebug(lua_State* L) {
	// logger.debug(text)
	if (Lua::isString(L, 1)) {
		g_logger().debug(Lua::getFormatedLoggerMessage(L));
	} else {
		Lua::reportErrorFunc("First parameter needs to be a string");
	}
	return 1;
}

int LoggerFunctions::luaLoggerTrace(lua_State* L) {
	// logger.trace(text)
	if (Lua::isString(L, 1)) {
		g_logger().trace(Lua::getFormatedLoggerMessage(L));
	} else {
		Lua::reportErrorFunc("First parameter needs to be a string");
	}
	return 1;
}

// BotLog
int LoggerFunctions::luaBotLogDebug(lua_State* L) {
	// BotLog.debug(text, ...)
	return writeBotLog(L, botlog::Level::debug);
}

int LoggerFunctions::luaBotLogInfo(lua_State* L) {
	// BotLog.info(text, ...)
	return writeBotLog(L, botlog::Level::info);
}

int LoggerFunctions::luaBotLogWarn(lua_State* L) {
	// BotLog.warn(text, ...)
	return writeBotLog(L, botlog::Level::warn);
}

int LoggerFunctions::luaBotLogError(lua_State* L) {
	// BotLog.error(text, ...)
	return writeBotLog(L, botlog::Level::error);
}

int LoggerFunctions::luaBotLogSlow(lua_State* L) {
	// BotLog.slow(durationMs, text)
	botlog::slow(Lua::getNumber<int64_t>(L, 1), "{}", Lua::getString(L, 2));
	return 0;
}

int LoggerFunctions::luaBotLogEnabled(lua_State* L) {
	// BotLog.enabled(): true when debug lines are printed; ask before building an expensive line
	Lua::pushBoolean(L, botlog::enabled(botlog::Level::debug));
	return 1;
}

int LoggerFunctions::luaBotLogGetLevel(lua_State* L) {
	// BotLog.getLevel()
	Lua::pushString(L, botlog::getLevel());
	return 1;
}

int LoggerFunctions::luaBotLogSetLevel(lua_State* L) {
	// BotLog.setLevel(name): false when the name is unknown; lasts until the next config reload or restart
	Lua::pushBoolean(L, botlog::setLevel(Lua::getString(L, 1)));
	return 1;
}

int LoggerFunctions::luaBotLogSetBotsLoaded(lua_State* L) {
	// BotLog.setBotsLoaded(loaded)
	botlog::setBotsLoaded(Lua::getBoolean(L, 1));
	return 0;
}
