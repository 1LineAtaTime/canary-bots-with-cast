#pragma once

// When a bot stops running away. No game headers: shared by the engine and the unit tests.
//
// A flee used to end only when the attacker lost their protection-zone lock. An attacker who went on fighting
// somebody else kept that lock for hours, and the bot stood in a protection zone "fleeing" all that time.
//
// All times are milliseconds on one clock (the engine uses OTSYS_TIME).

#include <cstdint>

namespace botflee {
	inline constexpr int64_t OUT_OF_VIEW_MS = 20 * 1000; // the attacker is this long out of view: over
	inline constexpr int64_t HARD_CAP_MS = 5 * 60 * 1000; // no flee is longer, whatever the attacker does
	inline constexpr int64_t WALK_RETRY_MS = 1500; // after a walk that found no path
	inline constexpr int64_t NEW_FLEE_GAP_MS = 10 * 1000; // not ticked for this long: the next tick starts a new flee
	inline constexpr int32_t VIEW_RANGE = 10; // tiles, same floor

	enum class End : uint8_t {
		None,
		OutOfView,
		HardCap,
	};

	class Watch {
	public:
		// Once per flee tick, also while the bot is already safe in a protection zone.
		End tick(int64_t now, bool attackerInView) {
			if (startedAt_ == 0 || now - lastTick_ > NEW_FLEE_GAP_MS) {
				*this = {};
				startedAt_ = now;
			}
			lastTick_ = now;

			if (attackerInView) {
				awaySince_ = 0;
			} else if (awaySince_ == 0) {
				awaySince_ = now;
			} else if (now - awaySince_ >= OUT_OF_VIEW_MS) {
				return End::OutOfView;
			}
			return now - startedAt_ >= HARD_CAP_MS ? End::HardCap : End::None;
		}

		bool mayWalk(int64_t now) const {
			return now >= nextWalkAt_;
		}

		void walkFailed(int64_t now) {
			nextWalkAt_ = now + WALK_RETRY_MS;
		}

		int64_t elapsed(int64_t now) const {
			return startedAt_ == 0 ? 0 : now - startedAt_;
		}

	private:
		int64_t startedAt_ = 0; // unlike BotState::combatStartTime never moved while the flee lasts
		int64_t lastTick_ = 0;
		int64_t awaySince_ = 0;
		int64_t nextWalkAt_ = 0;
	};
}
