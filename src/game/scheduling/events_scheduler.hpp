/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#pragma once

#include "game/scheduling/event_rules.hpp"
#include "lib/di/container.hpp"
#include "utils/tools.hpp"

#ifndef USE_PRECOMPILED_HEADERS
	#include <ctime>
	#include <map>
	#include <optional>
	#include <string>
	#include <vector>
#endif

struct EventRates {
	uint16_t exprate = 100;
	uint32_t lootrate = 100;
	uint32_t bosslootrate = 100;
	uint32_t spawnrate = 100;
	uint16_t skillrate = 100;
	uint8_t forgeChance = 100;
	uint8_t bosscooldown = 100;
	bool doubleBestiary {};
	bool doubleBossTiary {};
	bool fastExercise {};
	// Double Daily Reward: read by the daily reward system (data/libs/systems/daily_reward.lua) through KV eventscheduler/daily-reward-multiplier
	uint16_t dailyRewardRate = 100;
};

// One entry of events.json. Entries sharing an id are one event with several windows.
struct ScheduledEvent {
	std::string id;
	std::string name;
	std::string script;
	event_rules::Rule rule;
	EventRates rates;
	int rewardDays = 0;
	bool hidden = false;
	bool enabled = true;
	// client calendar
	std::string description;
	std::string colorDark;
	std::string colorLight;
	int displayPriority = 0;
	bool isSeasonal = false;
	bool specialEvent = false;
};

struct EventWindow {
	std::time_t start = 0;
	std::time_t end = 0;
	// end of the reward period (= end when the event has none)
	std::time_t rewardUntil = 0;

	[[nodiscard]] bool valid() const {
		return end > 0;
	}
};

struct EventStatus {
	std::string id;
	std::string name;
	bool enabled = true;
	bool hidden = false;
	bool active = false;
	bool forced = false; // started by a GM override
	bool stopped = false; // stopped by a GM override
	// The event's window: the current one, else the last one while its reward period runs,
	// else the next one.
	EventWindow window;
	EventWindow last;
	EventWindow current;
	EventWindow next;
};

struct EventOverride {
	std::time_t start = 0;
	std::time_t end = 0;
	bool stop = false;
};

enum class EventOverrideResult : uint8_t {
	Ok,
	Unknown,
	Disabled,
};

class EventsScheduler {
public:
	EventsScheduler() = default;

	// Singleton - ensures we don't accidentally copy it.
	EventsScheduler(const EventsScheduler &) = delete;
	EventsScheduler &operator=(const EventsScheduler &) = delete;

	static EventsScheduler &getInstance() {
		return inject<EventsScheduler>();
	}

	bool loadScheduleEventFromJson();

	// Event schedule
	uint16_t getExpSchedule() const {
		return expSchedule;
	}
	void setExpSchedule(uint16_t exprate) {
		expSchedule = (expSchedule * exprate) / 100;
	}

	uint32_t getLootSchedule() const {
		return lootSchedule;
	}
	void setLootSchedule(uint32_t lootrate) {
		lootSchedule = (lootSchedule * lootrate) / 100;
	}

	uint32_t getBossLootSchedule() const {
		return bossLootSchedule;
	}
	void setBossLootSchedule(uint32_t bosslootrate) {
		bossLootSchedule = (bossLootSchedule * bosslootrate) / 100;
	}

	uint32_t getSpawnMonsterSchedule() const {
		return spawnMonsterSchedule;
	}
	void setSpawnMonsterSchedule(uint32_t spawnrate) {
		spawnMonsterSchedule = (spawnMonsterSchedule * spawnrate) / 100;
	}
	// Absolute (not multiplicative) - Lua's EventsScheduler.setSpawnMonsterSchedule sets the whole value
	// (at script load, before the map's spawns read it). Re-applying it never compounds.
	void setSpawnMonsterScheduleAbsolute(uint32_t spawnrate) {
		spawnMonsterSchedule = spawnrate;
	}

	uint16_t getSkillSchedule() const {
		return skillSchedule;
	}
	void setSkillSchedule(uint16_t skillrate) {
		skillSchedule = (skillSchedule * skillrate) / 100;
	}

	void reset();

	// Names of the running events, without the hidden ones.
	[[nodiscard]] std::vector<std::string> getActiveEvents() const;

	// Every event (by id), at `at` (0 = now). Overrides count only for `at` = now.
	[[nodiscard]] std::vector<std::string> getEventIds() const;
	[[nodiscard]] std::optional<EventStatus> getEvent(const std::string &idOrName, std::time_t at = 0) const;
	[[nodiscard]] bool isActive(const std::string &idOrName, std::time_t at = 0) const;

	// GM overrides, kept in KV until they expire. Rates follow at once (recomputeRates).
	EventOverrideResult forceStart(const std::string &idOrName, std::time_t seconds);
	EventOverrideResult forceStop(const std::string &idOrName);
	EventOverrideResult clearOverride(const std::string &idOrName);

	// Resets and re-applies the rates of every active event. The spawn rate is left as it is:
	// spawns read it when they load, so a change applies at the next restart.
	void recomputeRates();

	// data/XML/events_calendar.xml: every window of this year and the next one resolved to dates,
	// read by the login web service for the client's Event Schedule.
	bool writeCalendar() const;

private:
	// Event schedule
	uint16_t expSchedule = 100;
	uint32_t lootSchedule = 100;
	uint32_t bossLootSchedule = 100;
	uint16_t skillSchedule = 100;
	uint32_t spawnMonsterSchedule = 100;

	std::vector<ScheduledEvent> events;
	std::map<std::string, EventOverride, std::less<>> overrides;

	[[nodiscard]] std::vector<const ScheduledEvent*> entriesOf(const std::string &idOrName) const;
	[[nodiscard]] EventStatus resolve(const std::vector<const ScheduledEvent*> &entries, std::time_t at, bool withOverrides) const;
	[[nodiscard]] bool isEntryActive(const ScheduledEvent &entry, std::time_t now) const;
	bool parseRule(ScheduledEvent &event, const std::string &startDate, const std::string &endDate, const std::string &day, const std::string &weekday, const std::string &week, const std::string &days, const std::string &months, const std::string &startHour, const std::string &endHour, const std::string &hour) const;
	void applyRates(std::time_t now, bool includeSpawn);
	void applyDailyRewardRate(std::time_t now) const;
	void loadOverrides();
	void saveOverride(const std::string &id) const;

	static std::string join(const std::vector<std::string> &vec, const std::string &delim);
};

constexpr auto g_eventsScheduler = EventsScheduler::getInstance;
