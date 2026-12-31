/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019-2024 OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

// #67 Nightmare Isles: hunts whose only way in is a Mini World Change portal.
// Not an event strategy. The isles are an ordinary hunt; The server's
// data-global/scripts/world_changes/nightmare_isles.lua loads one of three portal overlays at every boot (a
// random pick, upstream's way). Hunt scripts 2070 / 2182 / 2183 walk from
// Darashia / Ankrahmun to one portal each and step on it; the core's MoveEvent does the rest.
//
// This TU only READS the core's state:
//   - which gate tile carries the portal item (its unique id 64001-64003), every 10 s;
//   - nothing else: the telemetry's `kv=` / `active=` follow the portal scan (there is no calendar record).
// A hunt whose travel_to stands on a gate tile is offered only while that gate's portal is on the map
// (`seasonHuntClosed`, every live / virtual / party pick: `why` reason `season_closed`). The kernel half
// (portal table, verdicts) is botevent::nightmare in bot_eventcore.hpp, unit-tested.
//
// Town: out on a portal hunt (walk out, patrol, walk home) the bot keeps the hunt's town. The isle reaches
// no town on foot, so pickBotTown read it as Roshamuul (nearest temple) and the depot / shop / walk-home
// code keyed off the wrong town: `[MWC_HUNT] town keep` once per bot and hunt, `townKeep=` in the 60 s line.
//
// Telemetry: `[MWC_HUNT] nightmare world` on every change, `[MWC_HUNT] enter|exit ... via=portal|bridge`
// per landing row (a `bridge` = the engine's TELEPORT row had to move the bot: the portal step failed;
// acceptance 0), and the 60 s `[MWC_HUNT] 60s` line. `/cavebot seasonhunt` prints the same.

#include "creatures/players/bot/bot_engine_impl.hpp"

namespace {
	namespace nm = botevent::nightmare;

	struct SeasonHuntState {
		int64_t nextScanMs = 0;
		int64_t nextLogMs = 0;
		int32_t open = -1;          // portal on the map now, -1 none
		int32_t loggedOpen = -2;    // last logged world state (-2 = never)
		bool kvFound = false, kvActive = false;
		bool loggedKv = false, loggedKvFound = false;
		// script id -> portal index (hunts through a portal only); keyed to the loaded script list
		std::unordered_map<uint32_t, int32_t> portalOf;
		const void* indexedData = nullptr;
		size_t indexedSize = static_cast<size_t>(-1);
		// counters: 60 s window and since boot
		struct Counters {
			uint64_t closedRejects = 0, openPasses = 0;
			uint64_t enterPortal = 0, enterBridge = 0, exitPortal = 0, exitBridge = 0;
			uint64_t townKeep = 0; // bots that kept the hunt's town where the isle reads as another (once per hunt)
		} win, total;
		// guid -> (script id, huntStartTime) whose town keep was logged
		std::unordered_map<uint32_t, std::pair<uint32_t, int64_t>> townKeepLogged;
	};
	SeasonHuntState s_sh;

	inline botevent::Pt toPt(const Position &p) {
		return { p.x, p.y, p.z };
	}

	// Which gate tile carries the portal: an item with the gate's unique id on it. -1 = no portal today.
	int32_t scanNightmarePortal() {
		for (int32_t i = 0; i < 3; ++i) {
			const auto &g = nm::PORTALS[i].gate;
			const auto tile = g_game().map.getTile(Position(static_cast<uint16_t>(g.x), static_cast<uint16_t>(g.y), static_cast<uint8_t>(g.z)));
			if (!tile) {
				continue;
			}
			if (const auto* items = tile->getItemList()) {
				for (const auto &it : *items) {
					if (it && nm::portalOfUid(it->getAttribute<uint16_t>(ItemAttribute_t::UNIQUEID)) == i) {
						return i;
					}
				}
			}
		}
		return -1;
	}

	const char* portalName(int32_t i) {
		return i >= 0 && i < 3 ? nm::PORTALS[i].name : "none";
	}
} // namespace

bool BotEngine::seasonHuntClosed(const HuntScript& s) {
	// (Re)index the loaded scripts when the list changed (boot, /cavebot reload, a CSV edit): a hunt goes
	// through a portal when one of its travel_to rows stands on a gate tile.
	if (s_sh.indexedData != static_cast<const void*>(huntScripts_.data()) || s_sh.indexedSize != huntScripts_.size()) {
		s_sh.portalOf.clear();
		std::vector<botevent::Pt> leg;
		uint32_t fcRefreshed = 0;
		for (auto &h : huntScripts_) {
			leg.clear();
			for (const auto &w : h.travelToWaypoints) {
				leg.push_back(toPt(w.pos));
			}
			const int32_t p = nm::portalOfLeg(leg);
			if (p >= 0) {
				s_sh.portalOf[h.id] = p;
				// The ridge ramps by the portals are part of the overlay. Read the walk-on floor change of
				// every row again on the map as it is now: a row whose ramp was not on the map when the CSV
				// was read was followed as a plain stand, so stepping on it left the bot one floor up with
				// no GRACE-FC arrival (WP_OFFFLOOR noplan -> skip; the boot zgraph cache has no overlay).
				for (auto* list : { &h.travelToWaypoints, &h.patrolWaypoints, &h.travelFromWaypoints }) {
					for (auto &w : *list) {
						const bool fc = isWalkOnFcTile(w.pos);
						if (fc != w.isWalkOnFc) {
							w.isWalkOnFc = fc;
							fcRefreshed++;
						}
					}
				}
			}
		}
		s_sh.indexedData = huntScripts_.data();
		s_sh.indexedSize = huntScripts_.size();
		std::string list;
		for (const auto &[id, p] : s_sh.portalOf) {
			list += fmt::format("{}{}:{}", list.empty() ? "" : " ", id, portalName(p));
		}
		botlog::debug("[MWC_HUNT] nightmare index scripts={} [{}] fcRefreshed={}", s_sh.portalOf.size(), list, fcRefreshed);
	}
	const auto it = s_sh.portalOf.find(s.id);
	const int32_t need = it == s_sh.portalOf.end() ? -1 : it->second;
	if (need >= 0 && s_sh.nextScanMs == 0) {
		// A pick before the first engine tick (the boot warm start): read the map now, the tick takes over.
		s_sh.open = scanNightmarePortal();
	}
	switch (nm::pickVerdict(need, s_sh.open)) {
		case nm::Pick::NOT_SEASONAL:
			return false;
		case nm::Pick::OPEN:
			s_sh.win.openPasses++;
			s_sh.total.openPasses++;
			return false;
		case nm::Pick::CLOSED:
		default:
			s_sh.win.closedRejects++;
			s_sh.total.closedRejects++;
			return true;
	}
}

void BotEngine::seasonHuntTick(int64_t nowMs) {
	if (nowMs >= s_sh.nextScanMs) {
		s_sh.nextScanMs = nowMs + 10000;
		s_sh.open = scanNightmarePortal();
		// nightmare_isles.lua loads the day's isle at startup: the isle is "on" when its portal is on the map
		s_sh.kvFound = true;
		s_sh.kvActive = s_sh.open >= 0;
		if (s_sh.open != s_sh.loggedOpen || s_sh.kvActive != s_sh.loggedKv || s_sh.kvFound != s_sh.loggedKvFound) {
			s_sh.loggedOpen = s_sh.open;
			s_sh.loggedKv = s_sh.kvActive;
			s_sh.loggedKvFound = s_sh.kvFound;
			botlog::debug("[MWC_HUNT] nightmare world kv={} active={} portal={} name='{}'{}", s_sh.kvFound ? 1 : 0, s_sh.kvActive ? 1 : 0, s_sh.open,
			                portalName(s_sh.open),
			                // The overlay only loads at boot: a calendar day with no portal is a GM start after the boot.
			                s_sh.kvActive && s_sh.open < 0 ? " (calendar on, no portal this boot)" : "");
		}
	}
	if (s_sh.nextLogMs == 0) {
		s_sh.nextLogMs = nowMs + 60000;
	} else if (nowMs >= s_sh.nextLogMs) {
		s_sh.nextLogMs = nowMs + 60000;
		const auto &w = s_sh.win;
		// Quiet while nothing is gated and nothing happened (an ordinary day with the isles closed logs the rejects).
		if (!s_sh.portalOf.empty() && (w.closedRejects || w.openPasses || w.enterPortal || w.enterBridge || w.exitPortal || w.exitBridge || w.townKeep)) {
			botlog::debug("[MWC_HUNT] 60s nightmare portal={} name='{}' kv={} picks open={} closed={} | enter portal={} bridge={} | exit portal={} bridge={} | townKeep={}",
			                s_sh.open, portalName(s_sh.open), s_sh.kvActive ? 1 : 0, w.openPasses, w.closedRejects, w.enterPortal, w.enterBridge, w.exitPortal,
			                w.exitBridge, w.townKeep);
		}
		s_sh.win = {};
	}
}

void BotEngine::seasonHuntNoteTeleportRow(const BotState& bot, const Position& before, const Position& row) {
	const auto it = s_sh.portalOf.find(bot.huntScriptId);
	if (it == s_sh.portalOf.end()) {
		return;
	}
	const int32_t p = it->second;
	const botevent::Pt r = toPt(row);
	const bool enter = r.x == nm::LANDING.x && r.y == nm::LANDING.y && r.z == nm::LANDING.z;
	const auto &ex = nm::PORTALS[p].exit;
	const bool exit = r.x == ex.x && r.y == ex.y && r.z == ex.z;
	if (!enter && !exit) {
		return;
	}
	const bool portal = nm::viaPortal(toPt(before), r);
	auto &w = s_sh.win;
	auto &t = s_sh.total;
	if (enter) {
		(portal ? w.enterPortal : w.enterBridge)++;
		(portal ? t.enterPortal : t.enterBridge)++;
	} else {
		(portal ? w.exitPortal : w.exitBridge)++;
		(portal ? t.exitPortal : t.exitBridge)++;
	}
	botlog::debug("[MWC_HUNT] {} bot='{}' hunt={} portal='{}' via={} from=({},{},{}) row=({},{},{}) open={}", enter ? "enter" : "exit", bot.name,
	                bot.huntScriptId, portalName(p), portal ? "portal" : "bridge", before.x, before.y, before.z, row.x, row.y, row.z, s_sh.open);
}

bool BotEngine::seasonHuntKeepsTown(const BotState& bot, uint32_t straight) {
	const auto it = s_sh.portalOf.find(bot.huntScriptId);
	if (it == s_sh.portalOf.end()) {
		return false;
	}
	if (straight != 0 && straight != bot.huntTownId) {
		auto &logged = s_sh.townKeepLogged[bot.guid];
		const std::pair<uint32_t, int64_t> key { bot.huntScriptId, bot.huntStartTime };
		if (logged != key) {
			logged = key;
			s_sh.win.townKeep++;
			s_sh.total.townKeep++;
			const auto nameOf = [](uint32_t id) -> std::string {
				const auto t = g_game().map.towns.getTown(id);
				return t ? t->getName() : "?";
			};
			botlog::debug("[MWC_HUNT] town keep bot='{}' hunt={} portal='{}' town={}:{} straight={}:{} phase={} at=({},{},{}){}", bot.name,
			                bot.huntScriptId, portalName(it->second), bot.huntTownId, nameOf(bot.huntTownId), straight, nameOf(straight),
			                static_cast<int>(bot.huntPhase), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, bot.hibernated ? " virtual=1" : "");
		}
	}
	return true;
}

std::string BotEngine::seasonHuntCommand(const std::string& arg) {
	(void)arg;
	std::string scripts;
	for (const auto &[id, p] : s_sh.portalOf) {
		std::string holder;
		if (const auto a = activeHunts_.find(id); a != activeHunts_.end()) {
			const auto bot = guidToIndex_.find(a->second);
			holder = " held by " + (bot != guidToIndex_.end() ? bots_[bot->second].name : std::to_string(a->second));
		}
		scripts += fmt::format(" {}:{}{}{}", id, portalName(p), p == s_sh.open ? "(open)" : "(closed)", holder);
	}
	const auto &t = s_sh.total;
	return fmt::format("seasonhunt nightmare: kv={} active={} portal={} name='{}' | scripts:{} | since boot: picks open={} closed={}, enter portal={} bridge={}, "
	                   "exit portal={} bridge={}, townKeep={}",
	                   s_sh.kvFound ? 1 : 0, s_sh.kvActive ? 1 : 0, s_sh.open, portalName(s_sh.open), scripts.empty() ? " (not indexed yet)" : scripts, t.openPasses,
	                   t.closedRejects, t.enterPortal, t.enterBridge, t.exitPortal, t.exitBridge, t.townKeep);
}
