////////////////////////////////////////////////////////////////////////
// Crystal Server - an opensource roleplaying game
////////////////////////////////////////////////////////////////////////
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
////////////////////////////////////////////////////////////////////////
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <vector>

// FORK(bot): how late the server answers a real player's own steps ([STEP_LAT], see dispatcher.cpp).
//
// A step is due when its packet arrived, or when the character may move again if that is later. Its latency is the
// time from there until the move is written to the player's connection. Steps of one long walk (a click on the map)
// are due one after the other. Dispatcher thread only.
class StepLatency {
public:
	struct Summary {
		size_t steps = 0;
		double p50Ms = 0;
		double p95Ms = 0;
		double maxMs = 0;
	};

	static int64_t nowUs() {
		return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	static void add(int64_t us) {
		auto &all = samples();
		if (all.size() < MAX_SAMPLES) {
			all.push_back(std::max<int64_t>(us, 0));
		}
	}

	// The steps since the last call.
	static Summary take() {
		auto &all = samples();
		Summary summary;
		summary.steps = all.size();
		if (!all.empty()) {
			std::ranges::sort(all);
			const auto at = [&all](double share) {
				return static_cast<double>(all[static_cast<size_t>(share * static_cast<double>(all.size() - 1) + 0.5)]) / 1000.0;
			};
			summary.p50Ms = at(0.50);
			summary.p95Ms = at(0.95);
			summary.maxMs = at(1.0);
			all.clear();
		}
		return summary;
	}

private:
	static constexpr size_t MAX_SAMPLES = 20000;

	static std::vector<int64_t> &samples() {
		static std::vector<int64_t> all;
		return all;
	}
};

// One connection's step that is still to come.
class PendingStep {
public:
	// The player asked for a step. `packetUs`: when the packet arrived; `delayMs`: until the character may move again,
	// negative when it could already move that long ago.
	void requested(int64_t packetUs, int64_t delayMs) {
		m_dueUs = std::max(packetUs, StepLatency::nowUs() + delayMs * 1000);
	}

	// The move was written. `nextMs`: until the next step of the same walk, 0 when this was the last one.
	void sent(int64_t nextMs) {
		if (m_dueUs == 0) {
			return; // pushed, or the first step came before the request was noted
		}
		const int64_t now = StepLatency::nowUs();
		const int64_t late = now - m_dueUs;
		if (late < STALE_US) {
			StepLatency::add(late);
		}
		m_dueUs = nextMs > 0 ? now + nextMs * 1000 : 0;
	}

	void cancelled() {
		m_dueUs = 0;
	}

private:
	static constexpr int64_t STALE_US = 5000000;

	int64_t m_dueUs = 0;
};
