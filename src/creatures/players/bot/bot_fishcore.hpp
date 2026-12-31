#pragma once

// The search for the nearest tile to fish from. No game headers: shared by the engine and the unit tests.
//
// The search walks outwards in square rings around a point and asks at every walkable tile: is there clear water in
// casting range that can be seen from here? Each tile's casting box holds 165 tiles, so reading the map for every
// box read the same tiles up to 165 times: with no water near, one search read up to 277,000 tiles (tens of
// milliseconds, and up to five searches for one decision). ClearWaterMap reads the area once.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace botfish {
	struct Cell {
		int32_t x = 0;
		int32_t y = 0;

		bool operator==(const Cell&) const = default;
	};

	// The clear water within `halfWidth` x `halfHeight` tiles of a centre. Outside that area there is none.
	class ClearWaterMap {
	public:
		template <typename IsClearWater>
		ClearWaterMap(Cell centre, int32_t halfWidth, int32_t halfHeight, IsClearWater&& isClearWater) :
			left_(centre.x - halfWidth), top_(centre.y - halfHeight), width_(2 * halfWidth + 1), height_(2 * halfHeight + 1),
			sums_(static_cast<size_t>(width_ + 1) * static_cast<size_t>(height_ + 1), 0) {
			for (int32_t row = 0; row < height_; ++row) {
				for (int32_t col = 0; col < width_; ++col) {
					const int32_t water = isClearWater(left_ + col, top_ + row) ? 1 : 0;
					sum(col + 1, row + 1) = water + sum(col, row + 1) + sum(col + 1, row) - sum(col, row);
				}
			}
		}

		bool empty() const {
			return sums_.back() == 0;
		}

		bool isWater(int32_t x, int32_t y) const {
			return countInBox({ x, y }, 0, 0) != 0;
		}

		// Clear water tiles at most `rangeX` / `rangeY` away from `tile`.
		int32_t countInBox(Cell tile, int32_t rangeX, int32_t rangeY) const {
			const int32_t fromCol = std::clamp(tile.x - rangeX - left_, 0, width_);
			const int32_t toCol = std::clamp(tile.x + rangeX + 1 - left_, 0, width_);
			const int32_t fromRow = std::clamp(tile.y - rangeY - top_, 0, height_);
			const int32_t toRow = std::clamp(tile.y + rangeY + 1 - top_, 0, height_);
			return sum(toCol, toRow) - sum(fromCol, toRow) - sum(toCol, fromRow) + sum(fromCol, fromRow);
		}

	private:
		int32_t& sum(int32_t col, int32_t row) {
			return sums_[static_cast<size_t>(row) * static_cast<size_t>(width_ + 1) + static_cast<size_t>(col)];
		}
		int32_t sum(int32_t col, int32_t row) const {
			return sums_[static_cast<size_t>(row) * static_cast<size_t>(width_ + 1) + static_cast<size_t>(col)];
		}

		int32_t left_;
		int32_t top_;
		int32_t width_;
		int32_t height_;
		std::vector<int32_t> sums_; // summed-area table: how much clear water lies left of and above each corner
	};

	struct Range {
		int32_t x;
		int32_t y;
	};

	// The nearest walkable tile that sees clear water, and all the water it sees (row by row). `sightBudget` is the
	// number of sight checks left, the only part that is not a plain map read; at 0 the search gives up.
	template <typename IsWalkable, typename IsSightClear>
	bool findNearestStand(Cell from, int32_t maxRadius, Range cast, const ClearWaterMap& water, IsWalkable&& isWalkable,
	                      IsSightClear&& isSightClear, int32_t& sightBudget, Cell& stand, std::vector<Cell>& castable) {
		castable.clear();
		if (water.empty()) {
			return false;
		}

		std::vector<Cell> ring;
		for (int32_t r = 0; r <= maxRadius; ++r) {
			if (water.countInBox(from, r + cast.x, r + cast.y) == 0) {
				continue; // nothing in range of any tile of this ring
			}

			ring.clear();
			for (int32_t dx = -r; dx <= r; ++dx) {
				for (int32_t dy = -r; dy <= r; ++dy) {
					if (std::max(std::abs(dx), std::abs(dy)) == r && isWalkable(from.x + dx, from.y + dy)) {
						ring.push_back({ from.x + dx, from.y + dy });
					}
				}
			}
			// All tiles of a ring are equally far in steps; the straight ones come before the corners.
			std::sort(ring.begin(), ring.end(), [&from](const Cell& a, const Cell& b) {
				return std::abs(a.x - from.x) + std::abs(a.y - from.y) < std::abs(b.x - from.x) + std::abs(b.y - from.y);
			});

			for (const Cell& candidate : ring) {
				if (water.countInBox(candidate, cast.x, cast.y) == 0) {
					continue;
				}
				for (int32_t dy = -cast.y; dy <= cast.y && sightBudget > 0; ++dy) {
					for (int32_t dx = -cast.x; dx <= cast.x && sightBudget > 0; ++dx) {
						const Cell target { candidate.x + dx, candidate.y + dy };
						if (!water.isWater(target.x, target.y)) {
							continue;
						}
						--sightBudget;
						if (isSightClear(candidate, target)) {
							castable.push_back(target);
						}
					}
				}
				if (!castable.empty()) {
					stand = candidate;
					return true;
				}
				if (sightBudget <= 0) {
					return false;
				}
			}
		}
		return false;
	}
}
