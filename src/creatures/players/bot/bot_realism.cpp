/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019-2024 OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

// #102 realism (batch 7): two of the epic's slices that are about what a watching player sees.
//
//  * Bed sleep (#27). A house visitor may end its visit in bed, the way a player logs out: the stock
//    BedItem::sleep moves the body onto the bed and marks the sleeper (its bot branch skips the
//    client logout a bot cannot do), and the engine then takes the body off the map by hibernating
//    it. The bed shows the bot as its sleeper for botBedSleepMinSec..MaxSec; the bot is frozen
//    (no virtual sim, no proximity wake) and then wakes ON the bed through the stock wakeUp, which
//    also applies the sleep regeneration.
//
//  * Disguised rescues (#104). A rescue teleport (teleport home, to a patrol start, party catch-up)
//    is the most visible thing a bot does that a player cannot. rescueTeleport() is the single gate
//    the rescue sites go through: unwatched, it is the old instant teleport; watched at the far end
//    only, the bot lands off-screen near the destination instead; watched where it stands, the bot
//    walks out of view first (or waits for the watcher to leave) and only then jumps. Past
//    botRescueMaxDeferSec it jumps anyway, dressed with the teleport effect of a scroll.
//    The hibernated (virtual) twin needs nothing: a virtual rescue is a position assignment that by
//    definition nobody can see.

#include "creatures/players/bot/bot_engine_impl.hpp"

#include "items/bed.hpp"
#include "map/house/house.hpp"

// ============================================================================
// #27 bed sleep
// ============================================================================

bool BotEngine::startBedSleep(BotState& bot, const Position& bedPos, uint32_t houseId, const char* why) {
	auto player = bot.getPlayer();
	auto fail = [&](const char* reason) {
		botlog::debug("[BED_SLEEP] fail bot='{}' house={} bed=({},{},{}) reason={} why={}",
			bot.name, houseId, bedPos.x, bedPos.y, bedPos.z, reason, why);
		return false;
	};
	if (!player || player->isRemoved() || bot.hibernated) return fail("no_body");
	// A cast-watched bot lies down too, like a streamer logging out in bed: hibernateBot lets
	// path `bed` through its viewer guard and ends the cast when the body leaves (viewers watch the
	// walk and the lie-down first). Party members follow their leader.
	if (bot.partyHuntId > 0 || bot.attackerId != 0 || dyingBots_.count(bot.guid) > 0) return fail("busy");
	// What hibernateBot would refuse for path `bed` later (the bot would lie there awake).
	if (const char* held = bedLogoutHeldBy(bot)) return fail(held);
	if (bedSleepers_.count(bot.guid) > 0) return fail("already_sleeping");
	const auto& tile = g_game().map.getTile(bedPos);
	const auto bed = tile ? tile->getBedItem() : nullptr;
	if (!bed) return fail("no_bed");
	{
		const char* gateWhy = nullptr;
		if (!botBedLogoutGate(bedPos, houseId, static_cast<int32_t>(player->getSex()), player->isPremium(), &gateWhy)) {
			return fail(gateWhy);
		}
	}
	// The stock gate a player passes through on use: premium, a house bed, the pillow half of a
	// complete bed, and free (or ours to reclaim).
	if (!bed->canUse(player)) return fail("cannot_use");
	if (bed->getSleeper() != 0) return fail("occupied");

	if (!player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	if (!bed->sleep(player)) return fail("sleep_refused");

	const int64_t now = OTSYS_TIME();
	const int32_t secs = uniform_random(livenessCfg_.bedSleepMinSec,
		std::max(livenessCfg_.bedSleepMinSec, livenessCfg_.bedSleepMaxSec));
	bedSleepers_[bot.guid] = BedSleep { bedPos, houseId, now, now + secs * 1000LL, 0 };
	bot.hasWalkTarget = false;
	bot.pendingNavDest.clear();
	bot.currentPOI = nullptr;
	endHouseVisit(bot.guid, "bed_sleep");
	const bool seen = wouldBeSeenByAnchor(bedPos, 0);
	botlog::debug("[BED_SLEEP] start bot='{}' house={} bed=({},{},{}) sleepSec={} why={} seen={} viewers={}",
		bot.name, houseId, bedPos.x, bedPos.y, bedPos.z, secs, why, seen ? 1 : 0, player->getRealCastViewerCount());
	if (const auto bl = bedLogouts_.find(bot.guid); bl != bedLogouts_.end()) {
		botlog::debug("[BOT_POP] bed-walk arrived bot='{}' guid={} house={} bed={},{},{} walkS={} seen={}", bot.name, bot.guid,
			houseId, bedPos.x, bedPos.y, bedPos.z, (now - bl->second.sinceMs) / 1000, seen ? 1 : 0);
	}
	return true;
}

bool BotEngine::bedSleepRefusesWake(const BotState& bot) const {
	if (bedWakeForce_) return false;
	const auto it = bedSleepers_.find(bot.guid);
	return it != bedSleepers_.end() && OTSYS_TIME() < it->second.untilMs;
}

bool BotEngine::bedWakePlacement(const BotState& bot, Position& placeAt) const {
	const auto it = bedSleepers_.find(bot.guid);
	if (it == bedSleepers_.end()) return false;
	placeAt = it->second.bedPos;  // a player who slept in a bed logs back in on it
	return true;
}

// Called by wakeBot (every path converges there) and by activation: the bot is in the world again,
// so if a bed still names it as the sleeper, wake it up through the stock path -- regeneration for
// the time slept, sleeper cleared, both bed halves back to the empty sprite.
void BotEngine::finishBedWake(BotState& bot, const std::shared_ptr<Player>& player, const char* path) {
	if (!player) return;
	const auto it = bedSleepers_.find(bot.guid);
	const bool tracked = it != bedSleepers_.end();
	const auto bed = g_game().getBedBySleeper(bot.guid);
	if (!tracked && !bed) return;
	int64_t sleptSec = 0;
	int64_t plannedSec = 0;
	if (tracked) {
		sleptSec = (OTSYS_TIME() - it->second.sinceMs) / 1000;
		plannedSec = (it->second.untilMs - it->second.sinceMs) / 1000;
		const Position bedPos = it->second.bedPos;
		bedSleepers_.erase(it);
		if (player->getPosition() != bedPos && !player->isRemoved()) {
			botEngineTeleport("finishBedWake", player, bedPos, false); // #391: counts + drops the walk
			bot.currentPos = bedPos;
			bot.lastPos = bedPos;
		}
	}
	const Position bedAt = bed ? bed->getPosition() : Position();
	if (bed) {
		bed->wakeUp(player);
	}
	// A player who logs in shows the login effect; a woken sleeper is exactly that.
	const bool wakeSeen = !player->isRemoved() && wouldBeSeenByAnchor(player->getPosition(), 0);
	if (wakeSeen) {
		g_game().addMagicEffect(player->getPosition(), CONST_ME_TELEPORT);
	}
	// A login from a bed the bot logged out in (bed logout, or a nap cut short by a logout).
	if (bed && std::strcmp(path, "activate") == 0) {
		bedLogoutStats_.bedWakes++;
		const auto& t = g_game().map.getTile(bedAt);
		const auto after = t ? t->getBedItem() : nullptr;
		botlog::debug("[BOT_POP] bed-wake bot='{}' guid={} bed={},{},{} seen={} sleeperNow={} at=({},{},{})", bot.name, bot.guid,
			bedAt.x, bedAt.y, bedAt.z, wakeSeen ? 1 : 0, after ? after->getSleeper() : 0, player->getPosition().x,
			player->getPosition().y, player->getPosition().z);
	}
	// #480: planned/lateS -- a timed wake should land within one 5 s retry of the roll (lateS <= 5).
	botlog::debug("[BED_SLEEP] wake bot='{}' path={} slept={}s planned={}s lateS={} bedCleared={} at=({},{},{})",
		bot.name, path, sleptSec, plannedSec, tracked ? std::max<int64_t>(0, sleptSec - plannedSec) : 0, bed ? 1 : 0,
		player->getPosition().x, player->getPosition().y, player->getPosition().z);
}

std::string BotEngine::bedSleepStatus(const BotState& bot) const {
	const auto it = bedSleepers_.find(bot.guid);
	if (it == bedSleepers_.end()) {
		const auto bed = g_game().getBedBySleeper(bot.guid);
		return bed ? fmt::format("not tracked, but a bed at ({},{},{}) names this bot (stale)",
			bed->getPosition().x, bed->getPosition().y, bed->getPosition().z)
		           : "not sleeping";
	}
	const auto& s = it->second;
	const int64_t now = OTSYS_TIME();
	// bedItem = the sprite every client on screen draws (the stock transformToOnUse "sleeper" id
	// while occupied); bedSleeper = the guid the bed itself records.
	const auto& tile = g_game().map.getTile(s.bedPos);
	const auto bed = tile ? tile->getBedItem() : nullptr;
	return fmt::format("sleeping in house {} bed=({},{},{}) for {}s, wakes in {}s, hibernated={} bedItem={} bedSleeper={}",
		s.houseId, s.bedPos.x, s.bedPos.y, s.bedPos.z, (now - s.sinceMs) / 1000,
		std::max<int64_t>(0, (s.untilMs - now) / 1000), bot.hibernated ? 1 : 0,
		bed ? bed->getID() : 0, bed ? bed->getSleeper() : 0);
}

// Ends a sleep now (admin `bed wake`, or `bed wake` in a test): wakes a hibernated sleeper.
std::string BotEngine::forceBedWake(BotState& bot) {
	auto it = bedSleepers_.find(bot.guid);
	if (it == bedSleepers_.end()) return "not sleeping";
	it->second.untilMs = OTSYS_TIME();
	if (!bot.hibernated) {
		finishBedWake(bot, bot.getPlayer(), "forced_awake");
		return "woke (was still lying down)";
	}
	bedWakeForce_ = true;
	s_forceWakeGuid = bot.guid;
	s_proximityWake = false;
	const bool ok = wakeBot(bot.guid);
	bedWakeForce_ = false;
	return ok ? "woke on the bed" : "wake refused (see journal); retried by the sleep timer";
}

// ============================================================================
// #391 the engine teleport of a bot
// ============================================================================

void BotEngine::botDropWalkForTeleport(const std::shared_ptr<Player>& player) {
	const uint32_t guid = player->getGUID();
	const size_t queued = player->listWalkDir.size();
	if (queued > 0) {
		player->listWalkDir.clear();
		tpWalk5m_.dropped++;
		tpWalk5m_.steps += static_cast<uint32_t>(queued);
	}
	player->stopEventWalk();
	s_staleWalkStart.erase(guid);
	s_walkObsPending.erase(guid);
	clearWalkDesync(guid);
	if (BotState* b = getBotState(guid); b && b->pendingWalkPauseEventId != 0) {
		g_dispatcher().stopEvent(b->pendingWalkPauseEventId);
		b->pendingWalkPauseEventId = 0;
		walkPauseInfo_.erase(guid);
		tpWalk5m_.pauses++;
	}
}

// Every engine jump of a bot comes through here (BOT_TELEPORT, rescueTeleport's direct and deferred
// jumps, the bed wake). The walk is dropped BEFORE the jump, as #211 did for the operator `teleport`:
// the caller then writes bot.currentPos, so processBot never sees the jump and never clears the queue.
// A failed jump (rate guard, same tile) drops it too: every caller acts as if the bot had landed.
ReturnValue BotEngine::botEngineTeleport(const char* site, const std::shared_ptr<Thing>& thing, const Position& dest,
	bool push, uint32_t flags) {
	botCountTeleport(site);
	std::shared_ptr<Player> player;
	if (thing) {
		if (const auto creature = thing->getCreature()) {
			player = creature->getPlayer();
		}
	}
	if (!player || !player->isBotPlayer()) {
		return g_game().internalTeleport(thing, dest, push, flags);
	}
	tpWalk5m_.teleports++;
	botDropWalkForTeleport(player);
	// A landing tile with room for one (a temple's arrival tile, the floor in front of a locker) that
	// is taken: land beside it, as the server does with a player who logs in there. internalTeleport stacks.
	Position to = dest;
	if (isTakenSingleTile(dest, player)) {
		const auto it = guidToIndex_.find(player->getGUID());
		for (int32_t r = 1; it != guidToIndex_.end() && r <= 3 && to == dest; r++) {
			for (int32_t i = 0; i < (2 * r + 1) * (2 * r + 1) && to == dest; i++) {
				const int32_t dx = i % (2 * r + 1) - r;
				const int32_t dy = i / (2 * r + 1) - r;
				if (std::max(std::abs(dx), std::abs(dy)) != r) {
					continue;
				}
				const Position p(static_cast<uint16_t>(dest.x + dx), static_cast<uint16_t>(dest.y + dy), dest.z);
				const auto tile = g_game().map.getTile(p);
				if (tile && tile->getCreatureCount() == 0 && !isUnsafeWakeTile(bots_[it->second], p) && g_game().isSightClear(dest, p, true)) {
					to = p;
				}
			}
		}
	}
	const ReturnValue ret = g_game().internalTeleport(thing, to, push, flags);
	if (!player->listWalkDir.empty()) {
		tpWalk5m_.residual++; // a MoveEvent of the landing tile queued a walk: worth a look, not dropped
	}
	lastEngineTp_[player->getGUID()] = { OTSYS_TIME(), player->getPosition(), site };
	return ret;
}

// ============================================================================
// #104 disguised rescues
// ============================================================================

namespace {
	int64_t s_lastRescueLogMs = 0;
	// A cast-watched bot carries its own camera: walking away or waiting cannot hide anything from
	// that viewer. It gets the #104 "teleport scroll" look instead -- a short pause, the teleport
	// effect where it stood and where it lands.
	constexpr int64_t RESCUE_CAMERA_DELAY_MS = 2500;
	// #251: staging-search backoff while the landing stays watched: 1 s, 2 s, 4 s, 8 s, then every
	// 15 s. ~8 searches in the first minute, 4 a minute after that, instead of 10 a second.
	constexpr int64_t RESCUE_STAGE_RETRY_BASE_MS = 1000;
	constexpr int64_t RESCUE_STAGE_RETRY_MAX_MS = 15000;
}

// Is `p` on the screen of any watcher OTHER than the bot's own camera? currentAnchorPts_ holds every
// real player and every cast-watched bot; a cast-watched bot is its own anchor and must not count,
// or it could never be "unwatched" anywhere.
bool BotEngine::rescueWatched(const Position& p, const Position& self, bool selfIsCamera) const {
	for (const auto& a : currentAnchorPts_) {
		if (selfIsCamera && a == self) continue;
		if (botVisibleFrom(a, p, 1)) return true;
	}
	return false;
}

ReturnValue BotEngine::rescueTeleport(BotState& bot, const std::shared_ptr<Player>& player, const Position& dest,
	bool push, const char* site) {
	if (!player) return RETURNVALUE_NOTPOSSIBLE;
	auto jump = [&](const Position& to) {
		return botEngineTeleport(site, player, to, push); // #391: counts + drops the walk
	};
	if (!livenessCfg_.rescueDisguise || bot.hibernated || player->isRemoved()) return jump(dest);
	refreshAnchorsIfStale(100);
	if (currentAnchorPts_.empty()) {
		rescueStats_.direct++;
		return jump(dest);
	}
	const Position from = player->getPosition();
	const bool selfCam = player->getCastViewerCount() > 0;
	const bool fromSeen = rescueWatched(from, from, selfCam);
	const bool destSeen = rescueWatched(dest, from, selfCam);
	if (!selfCam && !fromSeen && !destSeen) {
		rescueStats_.direct++;
		return jump(dest);
	}
	if (!selfCam && !fromSeen) {
		// Only the far end is watched: arrive off-screen near it and let the AI walk the rest, the
		// same staged walk-in a party recruit uses.
		const Position alt = chooseAssemblyStagingPos(bot, dest);
		if (alt.x != 0) {
			rescueStats_.offscreen++;
			botlog::debug("[RESCUE_TP] offscreen bot='{}' site={} dest=({},{},{}) landing=({},{},{})",
				bot.name, site, dest.x, dest.y, dest.z, alt.x, alt.y, alt.z);
			return jump(alt);
		}
	}
	// Watched where it stands (or nowhere unwatched to land): defer. The tick loop owns the bot
	// until the jump happens (tickPendingRescue), so the caller's state -- which assumes the bot
	// is already at `dest` -- is never acted on from the wrong place.
	const int64_t now = OTSYS_TIME();
	auto& pr = pendingRescues_[bot.guid];
	const bool fresh = pr.startMs == 0;
	pr.dest = dest;
	pr.push = push;
	pr.site = site;
	if (fresh) {
		pr.startMs = now;
		pr.deadlineMs = now + (selfCam ? RESCUE_CAMERA_DELAY_MS : livenessCfg_.rescueMaxDeferSec * 1000LL);
		pr.nextWalkMs = now;
		pr.walks = 0;
		rescueStats_.deferred++;
	}
	if (!player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	player->setFollowCreature(nullptr);
	botlog::debug("[RESCUE_TP] deferred bot='{}' site={} from=({},{},{}) dest=({},{},{}) fromSeen={} destSeen={} cast={}",
		bot.name, site, from.x, from.y, from.z, dest.x, dest.y, dest.z, fromSeen ? 1 : 0, destSeen ? 1 : 0,
		player->getCastViewerCount());
	return RETURNVALUE_NOERROR;
}

// `landing` is taken BY VALUE: two callers pass pendingRescues_[guid].dest, which the erase below
// frees -- the teleport then read a dangling reference (#217: the camera fallback logged
// landing=(51216,40192,227) and only landed right while the freed node was still intact).
void BotEngine::executePendingRescue(BotState& bot, const std::shared_ptr<Player>& player, Position landing,
	const char* how) {
	auto it = pendingRescues_.find(bot.guid);
	if (it == pendingRescues_.end()) return;
	const PendingRescue pr = it->second;
	pendingRescues_.erase(it);
	if (!player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	const Position from = player->getPosition();
	const bool fallback = std::string_view(how) == "fallback";
	if (fallback) {
		g_game().addMagicEffect(from, CONST_ME_TELEPORT);
	}
	botEngineTeleport(pr.site, player, landing, pr.push); // #391: counts + drops the walk
	if (fallback) {
		g_game().addMagicEffect(landing, CONST_ME_TELEPORT);
	}
	bot.currentPos = player->getPosition();
	bot.lastPos = bot.currentPos;
	if (fallback) rescueStats_.fallback++; else rescueStats_.hidden++;
	botlog::debug("[RESCUE_TP] done bot='{}' site={} how={} waitedMs={} walks={} stageTries={} from=({},{},{}) "
		"landing=({},{},{}) seenNow={}",
		bot.name, pr.site, how, OTSYS_TIME() - pr.startMs, pr.walks, pr.stageTries, from.x, from.y, from.z,
		landing.x, landing.y, landing.z, wouldBeSeenByAnchor(from, 0) ? 1 : 0);
}

// One tick of a deferred rescue. Returns true while it owns the bot's tick (its AI is skipped).
bool BotEngine::tickPendingRescue(BotState& bot) {
	auto it = pendingRescues_.find(bot.guid);
	if (it == pendingRescues_.end()) return false;
	auto player = bot.getPlayer();
	if (!player || player->isRemoved() || dyingBots_.count(bot.guid) > 0) {
		dropPendingRescue(bot.guid, "no_body");
		return false;
	}
	// Attacked while waiting: fighting back matters more than the rescue; the AI re-rescues later
	// if it is still stuck.
	if (bot.attackerId != 0) {
		dropPendingRescue(bot.guid, "attacked");
		return false;
	}
	auto& pr = it->second;
	const int64_t now = OTSYS_TIME();
	bot.currentPos = player->getPosition();
	refreshAnchorsIfStale(250);
	const bool selfCam = player->getCastViewerCount() > 0;

	if (!selfCam && !rescueWatched(bot.currentPos, bot.currentPos, false)) {
		Position landing = pr.dest;
		if (rescueWatched(landing, bot.currentPos, false)) {
			// #251: the staging search is the expensive part (24 A* checks) and the noisy one; back
			// it off. The landing test above stays per-tick, so an unwatched landing still jumps at
			// once. The deadline always gets one last search before the plain jump.
			const bool pastDeadline = now >= pr.deadlineMs;
			if (!pastDeadline && now < pr.nextStageTryMs) {
				return true;  // backing off: keep waiting
			}
			const Position alt = chooseAssemblyStagingPos(bot, pr.dest);
			pr.stageTries++;
			if (alt.x != 0) {
				landing = alt;
			} else if (!pastDeadline) {
				const int32_t shift = std::min(pr.stageTries - 1, 4);
				pr.nextStageTryMs = now + std::min(RESCUE_STAGE_RETRY_BASE_MS << shift, RESCUE_STAGE_RETRY_MAX_MS);
				return true;  // nowhere unwatched to land yet: keep waiting
			}
		}
		executePendingRescue(bot, player, landing, pr.walks > 0 ? "walked" : "waited");
		return true;
	}
	if (now >= pr.deadlineMs) {
		executePendingRescue(bot, player, pr.dest, "fallback");
		return true;
	}

	// Walk out of view, away from the nearest watcher. A cast-watched bot carries its camera with it,
	// so walking cannot help: it just waits for the deadline.
	if (!selfCam && player->listWalkDir.empty() && now >= pr.nextWalkMs) {
		pr.nextWalkMs = now + 1500;
		const Position& me = bot.currentPos;
		const Position* nearest = nullptr;
		int32_t best = INT32_MAX;
		for (const auto& a : currentAnchorPts_) {
			const int32_t d = std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(me.x)),
				std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(me.y)));
			if (d < best) { best = d; nearest = &a; }
		}
		int32_t sx = 0, sy = 0;
		if (nearest) {
			sx = (me.x > nearest->x) ? 1 : (me.x < nearest->x ? -1 : 0);
			sy = (me.y > nearest->y) ? 1 : (me.y < nearest->y ? -1 : 0);
		}
		if (sx == 0 && sy == 0) { sx = uniform_random(0, 1) ? 1 : -1; }
		// Straight away first, then the two 45-degree turns, then the two sideways ones.
		const int32_t cand[5][2] = { { sx, sy }, { sx + sy, sy - sx }, { sx - sy, sy + sx }, { sy, -sx }, { -sy, sx } };
		constexpr int32_t kAwayTiles = 11;
		for (const auto& c : cand) {
			const int32_t dx = std::clamp(c[0], -1, 1), dy = std::clamp(c[1], -1, 1);
			if (dx == 0 && dy == 0) continue;
			Position target = me;
			target.x = static_cast<uint16_t>(std::clamp<int32_t>(me.x + dx * kAwayTiles, 1, 65000));
			target.y = static_cast<uint16_t>(std::clamp<int32_t>(me.y + dy * kAwayTiles, 1, 65000));
			std::vector<Direction> dirs;
			if (player->getPathTo(target, dirs, 0, 3, true, true, 14) && !dirs.empty()) {
				botcompat::startAutoWalkImmediate(player, dirs);
				pr.walks++;
				break;
			}
		}
	}
	if (now - s_lastRescueLogMs >= 5000) {
		s_lastRescueLogMs = now;
		botlog::debug("[RESCUE_TP] waiting bot='{}' site={} waitedMs={} walks={} stageTries={} at=({},{},{})",
			bot.name, pr.site, now - pr.startMs, pr.walks, pr.stageTries, bot.currentPos.x, bot.currentPos.y,
			bot.currentPos.z);
	}
	return true;
}

// Hibernation is the moment nobody is looking: finish a pending rescue with the plain jump, so the
// body that goes into the pool is where the caller meant it to be.
void BotEngine::flushPendingRescue(BotState& bot, const char* why) {
	auto it = pendingRescues_.find(bot.guid);
	if (it == pendingRescues_.end()) return;
	auto player = bot.getPlayer();
	if (!player || player->isRemoved()) {
		dropPendingRescue(bot.guid, why);
		return;
	}
	executePendingRescue(bot, player, it->second.dest, why);
}

void BotEngine::applyPendingRescueOffWorld(BotState& bot, const char* why) {
	auto it = pendingRescues_.find(bot.guid);
	if (it == pendingRescues_.end()) return;
	const PendingRescue pr = it->second;
	pendingRescues_.erase(it);
	// No teleport: the body leaves the world from where it stands (hibernateBot), and the wake places it
	// from bot.currentPos through chooseWakePosition and the in-view guard like any other virtual tile.
	const auto player = bot.getPlayer();
	const Position from = player ? player->getPosition() : bot.currentPos;
	botCountTeleport(pr.site);
	bot.currentPos = pr.dest;
	bot.lastPos = pr.dest;
	rescueStats_.hidden++;
	s_inView60s.rescueOffWorld++;
	botlog::debug("[RESCUE_TP] done bot='{}' site={} how=offworld({}) waitedMs={} walks={} stageTries={} from=({},{},{}) "
		"landing=({},{},{}) seenNow={}",
		bot.name, pr.site, why, OTSYS_TIME() - pr.startMs, pr.walks, pr.stageTries, from.x, from.y, from.z,
		pr.dest.x, pr.dest.y, pr.dest.z, wouldBeSeenByAnchor(pr.dest, 0) ? 1 : 0);
}

void BotEngine::dropPendingRescue(uint32_t guid, const char* why) {
	auto it = pendingRescues_.find(guid);
	if (it == pendingRescues_.end()) return;
	botlog::debug("[RESCUE_TP] dropped guid={} site={} reason={} waitedMs={}", guid, it->second.site, why,
		OTSYS_TIME() - it->second.startMs);
	rescueStats_.dropped++;
	pendingRescues_.erase(it);
}

// ============================================================================
// Shared once-a-tick driver (called from tick() before the per-bot loop)
// ============================================================================

void BotEngine::tickRealismTimers() {
	if (bedSleepers_.empty()) return;
	const int64_t now = OTSYS_TIME();
	if (now < nextBedTickMs_) return;
	nextBedTickMs_ = now + 500;

	std::vector<uint32_t> toHibernate, toWake, toDrop;
	for (const auto& [guid, s] : bedSleepers_) {
		auto idx = guidToIndex_.find(guid);
		if (idx == guidToIndex_.end() || !bots_[idx->second].active) { toDrop.push_back(guid); continue; }
		const BotState& bot = bots_[idx->second];
		if (!bot.hibernated) {
			// Lying down: the walk event of BedItem::sleep has put the body on the bed (or is about
			// to). Give it a moment, then take the body off the map like a logout.
			// Seen lying there first: on the bed AND >= 1.5 s since sleep (3 s if the walk event
			// never moved it). Used to be on-the-bed OR 1.5 s, so a watched body could vanish as it landed.
			const auto p = bot.getPlayer();
			if (p && ((p->getPosition() == s.bedPos && now - s.sinceMs >= 1500) || now - s.sinceMs >= 3000)) {
				toHibernate.push_back(guid);
			}
		} else if (now >= s.untilMs && now >= s.retryMs) {
			toWake.push_back(guid);
		}
	}
	for (uint32_t guid : toDrop) {
		bedSleepers_.erase(guid);
	}
	for (uint32_t guid : toHibernate) {
		auto idx = guidToIndex_.find(guid);
		if (idx == guidToIndex_.end()) continue;
		BotState& bot = bots_[idx->second];
		const auto player = bot.getPlayer();
		const Position at = player ? player->getPosition() : Position();
		const uint32_t realViewers = player ? player->getRealCastViewerCount() : 0;
		s_hibernatePath = "bed"; // #275: lying down in a bed is a logout everyone may watch
		if (!hibernateBot(guid)) {
			// Refused (cast viewer joined, party, dying): get up again rather than lie there awake.
			botlog::debug("[BED_SLEEP] abort bot='{}' reason=hibernate_refused", bot.name);
			if (auto bit = bedSleepers_.find(guid); bit != bedSleepers_.end()) bit->second.untilMs = now;
			finishBedWake(bot, player, "hib_refused");
			continue;
		}
		botlog::debug("[BED_SLEEP] asleep bot='{}' at=({},{},{}) onBed={}", bot.name, at.x, at.y, at.z,
			(bedSleepers_.count(guid) && at == bedSleepers_[guid].bedPos) ? 1 : 0);
		if (realViewers > 0) {
			// hibernateBot disconnected them (path `bed` passes its viewer guard): the cast
			// ended when the body left, like a streamer logging out in bed.
			bedLogoutStats_.castSeen++;
			botlog::debug("[BED_SLEEP] cast-ended bot='{}' viewers={}", bot.name, realViewers);
		}
		// A bed logout ends here: the body is off the map on the bed, now log it out.
		if (bedLogouts_.count(guid) > 0) {
			completeLiveBedLogout(bot, "hibernated");
		}
	}
	for (uint32_t guid : toWake) {
		auto sit = bedSleepers_.find(guid);
		if (sit == bedSleepers_.end()) continue;
		sit->second.retryMs = now + 5000;
		bedWakeForce_ = true;
		s_proximityWake = false;  // a timed wake is not a proximity wake: no off-screen relocation
		const bool ok = wakeBot(guid);
		bedWakeForce_ = false;
		if (!ok) {
			botlog::debug("[BED_SLEEP] wake-deferred guid={} (wake refused, retry in 5s)", guid);
		}
	}
}

std::string BotEngine::realismStatus() const {
	std::string out = fmt::format("[REALISM] bedSleepers={} rescuePending={} rescue: direct={} offscreen={} deferred={} hidden={} fallback={} dropped={}\n",
		bedSleepers_.size(), pendingRescues_.size(), rescueStats_.direct, rescueStats_.offscreen,
		rescueStats_.deferred, rescueStats_.hidden, rescueStats_.fallback, rescueStats_.dropped);
	const int64_t now = OTSYS_TIME();
	for (const auto& [guid, s] : bedSleepers_) {
		out += fmt::format("  sleeper guid={} house={} bed=({},{},{}) sleptS={} wakeInS={}\n", guid, s.houseId,
			s.bedPos.x, s.bedPos.y, s.bedPos.z, (now - s.sinceMs) / 1000, std::max<int64_t>(0, (s.untilMs - now) / 1000));
	}
	for (const auto& [guid, pr] : pendingRescues_) {
		out += fmt::format("  rescue guid={} site={} dest=({},{},{}) waitedMs={} walks={}\n", guid, pr.site,
			pr.dest.x, pr.dest.y, pr.dest.z, now - pr.startMs, pr.walks);
	}
	return out;
}

// ============================================================================
// Bed logout (the time-of-day curve logs a bot out asleep in a nearby house bed)
// ============================================================================
//
// Selection lives in doTimeOfDayPopulation (bot_engine.cpp); the bed scan, the gate and the walk
// start in bot_house.cpp. What lives here: the two ways a bed logout ends (the live one, completed
// right after tickRealismTimers hibernated the body on its bed, and the virtual twin for a
// hibernated bot), every abort of a live walk (tickBedLogouts), and the status text.

// deactivateBot's own refusals, without its side effects (assistHoldsBot counts and logs a hold).
bool BotEngine::canDeactivateNow(const BotState& bot) const {
	return bot.active && (bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING)
		&& assistAllies_.find(bot.guid) == assistAllies_.end();
}

// What would make the explicit bed path misbehave: hibernateBot refuses path `bed` for a human-led
// or assembling party member and while keepawake is on, and the trade / assist holds must not be
// bypassed by it. nullptr = nothing holds the bot.
const char* BotEngine::bedLogoutHeldBy(const BotState& bot) const {
	if (dyingBots_.count(bot.guid) > 0) return "dying";
	if (bot.partyHuntId != 0) return "party";
	if (s_rvMember.count(bot.guid) > 0 || (s_partyLeaderId.count(bot.guid) > 0 && s_botToPartyHunt.count(bot.guid) == 0)) {
		return "human_party";
	}
	if (assistAllies_.count(bot.guid) > 0) return "assist";
	if (tradeHoldsBot(bot.guid)) return "trade";
	if (s_keepAwakeUntilMs != 0) return "keepawake";
	if (s_roam.count(bot.guid) > 0) return "roam";
	return nullptr;
}

// Live bed logout, last step: tickRealismTimers has just hibernated the body on its bed (or the
// Lua path did during the hold). The bed keeps the sleeper (deactivateBot does not touch it) and
// the bot logs back in on it, waking through finishBedWake("activate").
void BotEngine::completeLiveBedLogout(BotState& bot, const char* why) {
	const auto it = bedLogouts_.find(bot.guid);
	if (it == bedLogouts_.end()) return;
	const BedLogout e = it->second;
	bedLogouts_.erase(it);
	const auto sit = bedSleepers_.find(bot.guid);
	const Position bedPos = sit != bedSleepers_.end() ? sit->second.bedPos : e.bed;
	const int64_t walkS = (OTSYS_TIME() - e.sinceMs) / 1000;
	if (!bot.hibernated || sit == bedSleepers_.end()) {
		bedLogoutStats_.refused++;
		botlog::debug("[BOT_POP] bed-logout refused bot='{}' guid={} how=live why=not_asleep", bot.name, bot.guid);
		return;
	}
	// hibernateBot does not stamp currentPos; deactivateBot persists it for a hibernated bot.
	bot.currentPos = bedPos;
	bot.lastPos = bedPos;
	const bool seen = wouldBeSeenByAnchor(bedPos, 0);
	if (!canDeactivateNow(bot) || !deactivateBot(bot.guid)) {
		// Stays an ordinary an earlier change napper: its nap timer wakes it on the bed.
		bedLogoutStats_.refused++;
		botlog::debug("[BOT_POP] bed-logout refused bot='{}' guid={} how=live why=deactivate state={} -> napper", bot.name,
			bot.guid, static_cast<int>(bot.state));
		return;
	}
	bedLogoutStats_.live++;
	if (seen) bedLogoutStats_.liveSeen++;
	botlog::debug("[BOT_POP] bed-logout bot='{}' guid={} house={} bed={},{},{} dist={} how=live seen={} walkS={} why={}{}", bot.name,
		bot.guid, e.houseId, bedPos.x, bedPos.y, bedPos.z, e.dist, seen ? 1 : 0, walkS, why, e.forced ? " forced=1" : "");
}

// The virtual twin: a hibernated bot lies down without a body, nobody can see the bed. BedItem::sleep
// cannot be used (it walks a body that is not on the map onto the bed), and the stock internals
// (internalSetSleeper, updateAppearance) are private, so the bed is given its sleeper through its own
// public load path -- what a server boot does when it restores a sleeper from tile_store
// (readAttr ATTR_SLEEPERGUID / ATTR_SLEEPSTART) -- and the sleeping sprite through the same
// transformToOnUse[sex] transform updateAppearance makes. The bot is logged out FIRST: nothing is
// written to a bed unless deactivateBot succeeded, so there is nothing to roll back.
bool BotEngine::virtualBedLogout(BotState& bot, const BedLogoutSpot& spot, const char* why) {
	auto refuse = [&](const char* r) {
		bedLogoutStats_.refused++;
		botlog::debug("[BOT_POP] bed-logout refused bot='{}' guid={} how=virtual why={} bed={},{},{} via={}", bot.name, bot.guid, r,
			spot.bed.x, spot.bed.y, spot.bed.z, why);
		return false;
	};
	if (!bot.hibernated) return refuse("awake");
	std::shared_ptr<Player> player;
	if (const auto pit = hibernationPool_.find(bot.guid); pit != hibernationPool_.end()) player = pit->second;
	if (!player) return refuse("no_pooled_player");
	const auto sex = static_cast<int32_t>(player->getSex());
	if (isHouseTileClaimed(spot.bed, bot.guid) || isHouseTileClaimed(spot.stand, bot.guid)) return refuse("claimed");
	const char* gateWhy = nullptr;
	if (!botBedLogoutGate(spot.bed, spot.houseId, sex, player->isPremium(), &gateWhy)) return refuse(gateWhy);
	if (wouldBeSeenByAnchor(spot.bed, WAKE_VISIBLE_MARGIN) || wouldBeSeenByAnchor(spot.stand, WAKE_VISIBLE_MARGIN)) {
		bedLogoutStats_.seenVirtual++;
		return refuse("seen");
	}
	if (!canDeactivateNow(bot)) return refuse("not_eligible");

	const uint32_t guid = bot.guid;
	const std::string name = bot.name;
	const Position oldPos = bot.currentPos, oldLast = bot.lastPos;
	bot.currentPos = spot.bed; // deactivateBot persists currentPos for a hibernated bot
	bot.lastPos = spot.bed;
	if (!deactivateBot(guid)) {
		bot.currentPos = oldPos;
		bot.lastPos = oldLast;
		return refuse("deactivate_refused");
	}

	const auto& tile = g_game().map.getTile(spot.bed);
	const auto bed = tile ? tile->getBedItem() : nullptr;
	const auto next = bed ? bed->getNextBedItem() : nullptr;
	const uint16_t pillowTo = bed ? Item::items[bed->getID()].transformToOnUse[sex] : 0;
	const uint32_t nowSec = static_cast<uint32_t>(time(nullptr));
	auto writeHalf = [&](const std::shared_ptr<BedItem>& half) {
		if (!half) return;
		PropWriteStream wg;
		wg.write<uint32_t>(guid);
		size_t ng = 0;
		const char* bg = wg.getStream(ng);
		PropStream pg;
		pg.init(bg, ng);
		half->readAttr(ATTR_SLEEPERGUID, pg);
		PropWriteStream ws;
		ws.write<uint32_t>(nowSec);
		size_t ns = 0;
		const char* bs = ws.getStream(ns);
		PropStream ps;
		ps.init(bs, ns);
		half->readAttr(ATTR_SLEEPSTART, ps);
		const uint16_t to = Item::items[half->getID()].transformToOnUse[sex];
		if (to != 0 && Item::items[to].type == ITEM_TYPE_BED) {
			g_game().transformItem(half, to);
		}
	};
	// Foot first, so Game's sleeper map ends on the pillow, where stock sleep() leaves it.
	writeHalf(next);
	writeHalf(bed);
	const uint32_t pillowSleeper = bed ? bed->getSleeper() : 0;
	const uint32_t footSleeper = next ? next->getSleeper() : 0;
	const bool spriteOk = bed && pillowTo != 0 && bed->getID() == pillowTo;
	const bool ok = pillowSleeper == guid && footSleeper == guid && spriteOk && g_game().getBedBySleeper(guid) == bed;
	if (ok) {
		botlog::debug("[BOT_POP] bed-state bot='{}' bed={},{},{} pillow={} foot={} sprite=ok", name, spot.bed.x, spot.bed.y,
			spot.bed.z, pillowSleeper, footSleeper);
	} else {
		bedLogoutStats_.stateBad++;
		botlog::debug("[BOT_POP] bed-state bot='{}' bed={},{},{} pillow={} foot={} sprite={} map={} BAD", name, spot.bed.x, spot.bed.y,
			spot.bed.z, pillowSleeper, footSleeper, spriteOk ? "ok" : "BAD", g_game().getBedBySleeper(guid) == bed ? "pillow" : "other");
	}
	bedLogoutStats_.virt++;
	botlog::debug("[BOT_POP] bed-logout bot='{}' guid={} house={} bed={},{},{} dist={} how=virtual seen=0 walkS=0 why={}", name, guid,
		spot.houseId, spot.bed.x, spot.bed.y, spot.bed.z, spot.dist, why);
	return true;
}

// Ends a live walk that will not reach its bed. Fallback = the plain logout the bot would have had
// (only if the curve still needs one, the bot is between tasks and nobody sees it).
void BotEngine::abortBedLogout(uint32_t guid, const char* reason, bool fallback) {
	const auto it = bedLogouts_.find(guid);
	if (it == bedLogouts_.end()) return;
	const BedLogout e = it->second;
	bedLogouts_.erase(it);
	bedLogoutStats_.walkAborts++;
	const auto idx = guidToIndex_.find(guid);
	if (idx == guidToIndex_.end()) {
		botlog::debug("[BOT_POP] bed-walk abort guid={} reason={} fallback=none", guid, reason);
		return;
	}
	BotState& bot = bots_[idx->second];
	if (isHouseVisiting(guid)) endHouseVisit(guid, "bed_logout_abort");
	if (!bot.hibernated) {
		bot.hasWalkTarget = false;
		bot.pendingNavDest.clear();
		bot.currentPOI = nullptr;
		clearPlannerWalk(guid);
	}
	bedDecision_[guid] = BedDecision { BedDecisionKind::ABORT, popCurHour_, OTSYS_TIME() + BED_DECISION_TTL_MS };
	const char* fb = "none";
	if (fallback && !e.forced && bot.active && g_configManager().getBoolean(BOT_POPULATION_TIME_OF_DAY) && schedulerEnabled_
	    && popCurTarget_ >= 0 && s_debugPinned.count(guid) == 0 && canDeactivateNow(bot)) {
		const int32_t need = static_cast<int32_t>(countActiveBots()) - popCurTarget_ - static_cast<int32_t>(bedLogouts_.size());
		const bool seen = !bot.hibernated && s_inViewGuardOn && !currentAnchorPts_.empty()
			&& wouldBeSeenByAnchor(bot.currentPos, WAKE_VISIBLE_MARGIN);
		if (need > 0 && !seen && deactivateBot(guid)) fb = "logout";
	}
	botlog::debug("[BOT_POP] bed-walk abort bot='{}' guid={} reason={} walkS={} fallback={}", bot.name, guid, reason,
		(OTSYS_TIME() - e.sinceMs) / 1000, fb);
}

// Every pending live bed logout, once a second, from tick() -- independent of the population pass
// (which returns early when the scheduler is off or the target is met) and of the curve switch.
void BotEngine::tickBedLogouts(int64_t now) {
	if (bedLogouts_.empty() || now < nextBedLogoutTickMs_) return;
	nextBedLogoutTickMs_ = now + 1000;
	const bool curveOn = g_configManager().getBoolean(BOT_POPULATION_TIME_OF_DAY) && schedulerEnabled_
		&& g_configManager().getNumber(BOT_POPULATION_BED_LOGOUT_PCT) > 0;

	// Surplus (the target rose): cancel only what is no longer needed, newest walkers first.
	if (curveOn && popCurTarget_ >= 0) {
		const int32_t need = std::max(0, static_cast<int32_t>(countActiveBots()) - popCurTarget_);
		int32_t pendingAll = 0;
		std::vector<std::pair<int64_t, uint32_t>> walkers;
		for (const auto& [g, e] : bedLogouts_) {
			if (e.forced) continue;
			pendingAll++;
			if (bedSleepers_.count(g) == 0) walkers.emplace_back(e.sinceMs, g);
		}
		int32_t surplus = pendingAll - need;
		if (surplus > 0) {
			std::sort(walkers.begin(), walkers.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
			for (size_t i = 0; i < walkers.size() && surplus > 0; ++i, --surplus) {
				abortBedLogout(walkers[i].second, "surplus", false);
			}
		}
	}

	std::vector<uint32_t> guids;
	guids.reserve(bedLogouts_.size());
	for (const auto& [g, e] : bedLogouts_) guids.push_back(g);
	for (const uint32_t g : guids) {
		const auto it = bedLogouts_.find(g);
		if (it == bedLogouts_.end()) continue;
		const BedLogout e = it->second;
		const auto idx = guidToIndex_.find(g);
		if (idx == guidToIndex_.end() || !bots_[idx->second].active) {
			bedLogouts_.erase(it);
			botlog::debug("[BOT_POP] bed-walk abort guid={} reason=gone fallback=none", g);
			continue;
		}
		BotState& bot = bots_[idx->second];
		const bool lying = bedSleepers_.count(g) > 0;
		// Hibernated first: a bot hibernated mid-walk also looks like run_idle (hibernateHouseVisit
		// turned the approach into a virtual arrival, BED kept as intent).
		if (bot.hibernated) {
			if (lying) {
				completeLiveBedLogout(bot, "late"); // hibernated during the hold by another path
				continue;
			}
			if (isHouseVisiting(g)) endHouseVisit(g, "bed_logout_virtual"); // deactivateBot keeps runs
			if (!curveOn && !e.forced) {
				abortBedLogout(g, "curve_off", false);
				continue;
			}
			if (!virtualBedLogout(bot, BedLogoutSpot { e.stand, e.bed, e.houseId, e.dist }, "midwalk")) {
				abortBedLogout(g, "virtual_refused", true);
			}
			continue;
		}
		if (lying) {
			// Lying down; tickRealismTimers takes the body off and completes. Curve off: it stays a nap.
			if (!curveOn && !e.forced) {
				bedLogouts_.erase(it);
				botlog::debug("[BOT_POP] bed-walk abort bot='{}' guid={} reason=curve_off fallback=nap", bot.name, g);
			}
			continue;
		}
		if (!curveOn && !e.forced) {
			abortBedLogout(g, "curve_off", false);
			continue;
		}
		if (!e.forced && s_debugPinned.count(g) > 0) {
			abortBedLogout(g, "pinned", false);
			continue;
		}
		if (const char* held = bedLogoutHeldBy(bot)) {
			const std::string r = fmt::format("held:{}", held);
			abortBedLogout(g, r.c_str(), false);
			continue;
		}
		if (bot.state != BotAIState::IDLE && bot.state != BotAIState::DWELLING) {
			abortBedLogout(g, "busy", false);
			continue;
		}
		const auto run = s_houseRuns.find(g);
		if (run == s_houseRuns.end()) {
			abortBedLogout(g, "run_ended", true);
			continue;
		}
		if (run->second.phase == HousePhase::IDLE) {
			// Arrived but not lying: the settle deadline or a failed startBedSleep downgraded the run.
			const std::string r = fmt::format("run_idle:{}", houseModeName(run->second.mode));
			abortBedLogout(g, r.c_str(), true);
			continue;
		}
		const auto p = bot.getPlayer();
		if (!p || isHouseTileClaimed(e.bed, g)
		    || !botBedLogoutGate(e.bed, e.houseId, static_cast<int32_t>(p->getSex()), p->isPremium(), nullptr)) {
			abortBedLogout(g, "bed_taken", true);
			continue;
		}
		if (now - e.sinceMs > BED_LOGOUT_WALK_MS) {
			abortBedLogout(g, "timeout", true);
			continue;
		}
	}
}

std::string BotEngine::bedLogoutCounters() const {
	const auto& s = bedLogoutStats_;
	return fmt::format("bedLogouts={} live={} virtual={} napping={} rolledHit={} rolledMiss={} noBed={} seenVirtual={} refused={} "
		"walkStarts={} walkAborts={} liveSeen={} castSeen={} bedWakes={} stateBad={} deferred={} pending={} scans={} scanUsMax={} "
		"scanUsMean={}",
		s.live + s.virt + s.napping, s.live, s.virt, s.napping, s.rolledHit, s.rolledMiss, s.noBed, s.seenVirtual, s.refused,
		s.walkStarts, s.walkAborts, s.liveSeen, s.castSeen, s.bedWakes, s.stateBad, s.deferred, bedLogouts_.size(), s.scans,
		s.scanUsMax, s.scans ? s.scanUsSum / s.scans : 0);
}

// `/cavebot schedule beds`: the counters, the pending walks and every offline bot a bed names.
std::string BotEngine::bedLogoutStatus() const {
	const int32_t pct = static_cast<int32_t>(g_configManager().getNumber(BOT_POPULATION_BED_LOGOUT_PCT));
	const char* off = bedLogoutDisabledWhy();
	std::string out = fmt::format("[BOT_POP] beds pct={} {} {}\n", pct, off ? fmt::format("disabled({})", off) : std::string("enabled"),
		bedLogoutCounters());
	const int64_t now = OTSYS_TIME();
	for (const auto& [g, e] : bedLogouts_) {
		out += fmt::format("  walking guid={} house={} bed=({},{},{}) dist={} sinceS={} lying={} forced={}\n", g, e.houseId, e.bed.x,
			e.bed.y, e.bed.z, e.dist, (now - e.sinceMs) / 1000, bedSleepers_.count(g) ? 1 : 0, e.forced ? 1 : 0);
	}
	uint32_t asleep = 0;
	std::string list;
	for (const auto& b : bots_) {
		if (b.active || b.guid == 0) continue;
		const auto bed = g_game().getBedBySleeper(b.guid);
		if (!bed) continue;
		asleep++;
		if (asleep <= 40) {
			const auto next = bed->getNextBedItem();
			list += fmt::format("  asleep '{}' guid={} bed=({},{},{}) id={} sleeper={} partnerSleeper={}\n", b.name, b.guid,
				bed->getPosition().x, bed->getPosition().y, bed->getPosition().z, bed->getID(), bed->getSleeper(),
				next ? next->getSleeper() : 0);
		}
	}
	out += fmt::format("  offline bots asleep in a bed: {}\n", asleep);
	return out + list;
}
