#include "pch.hpp"

#include <gtest/gtest.h>

#include "creatures/players/bot/bot_expert_pvp.hpp"

namespace {
	using botpvp::Action;
	using botpvp::Intent;
	using botpvp::decide;
	static_assert(decide(Intent::Defence, false, false, false, false, false, false) == Action::Hold);
	static_assert(decide(Intent::Defence, false, true, true, true, true, false) == Action::Green);
	static_assert(decide(Intent::Defence, false, true, false, true, true, false) == Action::White);
	static_assert(decide(Intent::Defence, false, true, false, false, true, false) == Action::Hold);
	static_assert(decide(Intent::Vigilante, false, true, false, false, true, false) == Action::Yellow);
	static_assert(decide(Intent::Vigilante, false, false, false, false, false, false) == Action::Hold);
	static_assert(decide(Intent::Focus, false, false, false, false, false, false) == Action::Fist);
	static_assert(decide(Intent::Raid, false, false, false, false, false, false) == Action::Red);
	static_assert(decide(Intent::Raid, false, false, false, false, false, true) == Action::Hold);
	static_assert(decide(Intent::Raid, true, true, true, true, true, false) == Action::Hold);

	// Our additions: any aggressor may be hit back, assist, guild war.
	static_assert(decide(Intent::Defence, false, false, true, false, false, false) == Action::Green);
	static_assert(decide(Intent::Defence, false, false, false, true, true, false) == Action::White);
	static_assert(decide(Intent::Raid, false, false, true, false, false, false) == Action::Red);
	static_assert(decide(Intent::Focus, false, false, true, false, false, false) == Action::Fist);
	static_assert(decide(Intent::Defence, false, false, false, false, false, false, true) == Action::Fist);
	static_assert(decide(Intent::Defence, true, false, false, false, false, false, true) == Action::Hold);

	// Every assist case: a guild ally never opens a fight with an unmarked player, and never refuses a marked one.
	constexpr bool assistIsSound() {
		for (int bits = 0; bits < 64; ++bits) {
			const bool white = bits & 1, self = bits & 2, ally = bits & 4, otherMark = bits & 8, black = bits & 16, war = bits & 32;
			const bool marked = white || otherMark;
			const auto action = decide(Intent::Assist, false, white, self, ally, marked, black, war);
			const auto expected = war ? Action::Fist : self ? Action::Green : ally ? Action::White : marked ? Action::Yellow : Action::Hold;
			if (action != expected || decide(Intent::Assist, true, white, self, ally, marked, black, war) != Action::Hold) {
				return false;
			}
		}
		return true;
	}
	static_assert(assistIsSound());

	// Defence and vigilante never use the offensive red fist; a black skull never starts a fight.
	constexpr bool neverRedOutsideRaids() {
		constexpr Intent intents[] = { Intent::Defence, Intent::Vigilante, Intent::Focus, Intent::Assist };
		for (int bits = 0; bits < 64; ++bits) {
			for (const Intent intent : intents) {
				if (decide(intent, false, bits & 1, bits & 2, bits & 4, (bits & 1) || (bits & 8), bits & 16, bits & 32) == Action::Red) {
					return false;
				}
			}
		}
		return decide(Intent::Focus, false, false, false, false, false, true) == Action::Hold;
	}
	static_assert(neverRedOutsideRaids());
}

// Every case above is checked while compiling; this one makes the file show up in the results.
TEST(BotExpertPvpTest, TheHandRulesHold) {
	EXPECT_TRUE(assistIsSound());
	EXPECT_TRUE(neverRedOutsideRaids());
}
