/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "game/scheduling/event_rules.hpp"

#include <gtest/gtest.h>

using namespace event_rules;

namespace {
	constexpr int serverSave = 10 * 3600;

	std::string local(std::time_t at) {
		const auto tm = toLocal(at);
		return fmt::format("{:04}-{:02}-{:02} {:02}:{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
	}

	std::string window(const Window &w) {
		return w.valid() ? local(w.start) + " -> " + local(w.end) : std::string("-");
	}

	Rule yearly(int startMonth, int startDay, int endMonth, int endDay) {
		Rule rule;
		rule.kind = Kind::Yearly;
		rule.startMonth = startMonth;
		rule.startDay = startDay;
		rule.endMonth = endMonth;
		rule.endDay = endDay;
		rule.startSecond = serverSave;
		rule.endSecond = serverSave;
		return rule;
	}

	Rule monthly(int day, int days, const char* months = "") {
		Rule rule;
		rule.kind = Kind::Monthly;
		rule.day = day;
		rule.days = days;
		rule.months = parseMonths(months).value_or(0);
		rule.startSecond = serverSave;
		rule.endSecond = serverSave;
		return rule;
	}

	Rule weekdayRule(int weekday, int week, int days, const char* months) {
		Rule rule;
		rule.kind = Kind::Weekday;
		rule.weekday = weekday;
		rule.week = week;
		rule.days = days;
		rule.months = parseMonths(months).value_or(0);
		rule.startSecond = serverSave;
		rule.endSecond = serverSave;
		return rule;
	}

	std::time_t at(int year, int month, int day, int hour, int minute = 0) {
		return makeLocal(year, month, day, hour * 3600 + minute * 60);
	}
}

TEST(EventRulesTest, ParseDateReadsDatesWithAndWithoutAYear) {
	const auto dated = parseDate("01/08/2025");
	EXPECT_TRUE(dated.has_value() && dated->month == 1 && dated->day == 8 && dated->year == 2025);
	const auto yearlyDate = parseDate("12/12");
	EXPECT_TRUE(yearlyDate.has_value() && yearlyDate->month == 12 && yearlyDate->day == 12 && yearlyDate->year == 0);
	EXPECT_FALSE(parseDate("13/01").has_value());
	EXPECT_FALSE(parseDate("12").has_value());
}

TEST(EventRulesTest, ParseHourReadsHHMMAndHHMMSS) {
	EXPECT_EQ(36000, parseHour("10:00").value_or(-1));
	EXPECT_EQ(86399, parseHour("23:59:59").value_or(-1));
	EXPECT_FALSE(parseHour("24:00").has_value());
	EXPECT_FALSE(parseHour("10").has_value());
}

TEST(EventRulesTest, ParseMonthsReadsListsAndRanges) {
	EXPECT_EQ(0x0FFF, parseMonths("").value_or(0));
	EXPECT_EQ((1 << 2) | (1 << 9), parseMonths("3,10").value_or(0));
	EXPECT_EQ(0x0FFF & ~((1 << 2) | (1 << 8) | (1 << 9)), parseMonths("1,2,4-8,11,12").value_or(0));
	EXPECT_FALSE(parseMonths("0").has_value());
	EXPECT_FALSE(parseMonths("8-4").has_value());
}

TEST(EventRulesTest, ParseWeekdayReadsNames) {
	EXPECT_EQ(5, parseWeekday("friday").value_or(-1));
	EXPECT_EQ(0, parseWeekday("Sun").value_or(-1));
	EXPECT_FALSE(parseWeekday("xyz").has_value());
}

TEST(EventRulesTest, ADatedWindowKeepsItsOwnHours) {
	Rule rule;
	rule.kind = Kind::Dated;
	rule.startYear = 2025;
	rule.startMonth = 1;
	rule.startDay = 8;
	rule.endYear = 2025;
	rule.endMonth = 1;
	rule.endDay = 15;
	rule.endSecond = 86399;
	const auto resolved = resolve(rule, at(2025, 1, 15, 23));
	EXPECT_EQ("2025-01-08 00:00 -> 2025-01-15 23:59", window(resolved.current));
	EXPECT_FALSE(resolve(rule, at(2025, 1, 16, 0, 1)).current.valid());
}

TEST(EventRulesTest, AYearlyWindowEndsInTheNextYearWhenItsEndIsBeforeItsStart) {
	const auto christmas = yearly(12, 12, 1, 1);
	const auto during = resolve(christmas, at(2026, 12, 20, 12));
	EXPECT_EQ("2026-12-12 10:00 -> 2027-01-01 10:00", window(during.current));
	EXPECT_EQ("2025-12-12 10:00 -> 2026-01-01 10:00", window(during.last));
	EXPECT_EQ("2027-12-12 10:00 -> 2028-01-01 10:00", window(during.next));

	EXPECT_EQ("2026-12-12 10:00 -> 2027-01-01 10:00", window(resolve(christmas, at(2027, 1, 1, 9, 59)).current));
	const auto after = resolve(christmas, at(2027, 1, 1, 10, 1));
	EXPECT_FALSE(after.current.valid());
	EXPECT_EQ("2026-12-12 10:00 -> 2027-01-01 10:00", window(after.last));
	EXPECT_EQ("2027-12-12 10:00 -> 2028-01-01 10:00", window(after.next));
}

TEST(EventRulesTest, AYearlyWindowStartsAtServerSaveNotAtMidnight) {
	const auto valentine = yearly(2, 14, 2, 15);
	EXPECT_FALSE(resolve(valentine, at(2027, 2, 14, 9)).current.valid());
	EXPECT_TRUE(resolve(valentine, at(2027, 2, 14, 11)).current.valid());
	EXPECT_TRUE(resolve(valentine, at(2027, 2, 15, 9)).current.valid());
	EXPECT_FALSE(resolve(valentine, at(2027, 2, 15, 11)).current.valid());
}

TEST(EventRulesTest, AMonthlyWindowSkipsTheMonthsItIsNotListedIn) {
	const auto lastCreep = monthly(20, 5, "1,2,4-8,11,12");
	const auto march = resolve(lastCreep, at(2026, 3, 21, 12));
	EXPECT_FALSE(march.current.valid());
	EXPECT_EQ("2026-02-20 10:00 -> 2026-02-25 10:00", window(march.last));
	EXPECT_EQ("2026-04-20 10:00 -> 2026-04-25 10:00", window(march.next));
	const auto october = resolve(lastCreep, at(2026, 10, 1, 12));
	EXPECT_EQ("2026-08-20 10:00 -> 2026-08-25 10:00", window(october.last));
	EXPECT_EQ("2026-11-20 10:00 -> 2026-11-25 10:00", window(october.next));
}

TEST(EventRulesTest, AMonthlyWindowOnADayAMonthDoesNotHaveIsSkipped) {
	const auto lastDay = monthly(31, 1);
	const auto april = resolve(lastDay, at(2026, 4, 15, 12));
	EXPECT_EQ("2026-03-31 10:00 -> 2026-04-01 10:00", window(april.last));
	EXPECT_EQ("2026-05-31 10:00 -> 2026-06-01 10:00", window(april.next));
}

TEST(EventRulesTest, AMonthlyWindowCrossesIntoTheNextMonth) {
	const auto fullMoon = monthly(30, 3);
	EXPECT_EQ("2026-01-30 10:00 -> 2026-02-02 10:00", window(resolve(fullMoon, at(2026, 2, 1, 12)).current));
}

TEST(EventRulesTest, The29thOfFebruaryExistsOnlyInLeapYears) {
	const auto leapDay = monthly(29, 1, "2");
	const auto resolved = resolve(leapDay, at(2027, 6, 1, 12));
	EXPECT_FALSE(resolved.last.valid());
	EXPECT_EQ("2028-02-29 10:00 -> 2028-03-01 10:00", window(resolved.next));
}

TEST(EventRulesTest, TheNThWeekdayOfAMonth) {
	// 2nd Friday of March and October, for 7 days
	const auto festival = weekdayRule(5, 2, 7, "3,10");
	EXPECT_EQ("2026-03-13 10:00 -> 2026-03-20 10:00", window(resolve(festival, at(2026, 3, 14, 12)).current));
	const auto summer = resolve(festival, at(2026, 6, 1, 12));
	EXPECT_EQ("2026-03-13 10:00 -> 2026-03-20 10:00", window(summer.last));
	EXPECT_EQ("2026-10-09 10:00 -> 2026-10-16 10:00", window(summer.next));
	// a 5th Friday most months do not have
	const auto fifth = weekdayRule(5, 5, 1, "");
	for (const auto &w : occurrences(fifth, 2026, 2026)) {
		EXPECT_TRUE(toLocal(w.start).tm_wday == 5 && toLocal(w.start).tm_mday > 28);
	}
}

TEST(EventRulesTest, DaysAreAddedOnTheCalendarKeepingTheTimeOfDay) {
	// a week across the March and October DST changes of most zones keeps 10:00
	EXPECT_EQ("2026-04-01 10:00", local(addDays(at(2026, 3, 25, 10), 7)));
	EXPECT_EQ("2026-10-29 10:00", local(addDays(at(2026, 10, 22, 10), 7)));
	EXPECT_EQ("2027-01-02 10:00", local(addDays(at(2026, 12, 30, 10), 3)));
}
