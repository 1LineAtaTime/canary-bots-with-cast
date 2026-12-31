// ============================================================================
// bot_pvptest.cpp — test drivers for the Expert PvP rules, on pinned bots only.
//
//   /cavebot pvpmatrix <A>;<T>;<L>     every hand x secure x target case, against the manual
//   /cavebot "<bot>" pvphand <dove|white|yellow|red> [secure|open]
//   /cavebot "<bot>" pvpskull <none|white|red|black>
//   /cavebot "<bot>" pvpstep <n|e|s|w> one step through Game::internalMoveCreature (contact rules)
//   /cavebot "<bot>" pvpvigilante <player>    engage a skulled player as the 5% vigilante roll would
//   /cavebot "<bot>" pvpclear          drop its marks, skull, situations and pz lock, back to dove
//   /cavebot "<bot>" pvpfrags [reset]  how many unjustified kills it has, and the weight of the last
//   /cavebot "<bot>" pvpwar            reload its guild-war list from the database
//   /cavebot pvpclear <Harness char>   the same for a test character with a real client
//   /cavebot "<bot>" pvpparty <player> joins the player's party (a pinned bot declines every normal invite)
//   /cavebot pvpmark <A>;<B>           as if A had attacked B: attack mark and pz lock, no damage, no skull
//   /cavebot fleetest <A>;<B>          B flees from A, who gets the pz lock as if they had just attacked
//   /cavebot pvparena <x,y,z>;<n>      n open 15x11 areas (no protection zone, nobody there), 40+ tiles apart
//   /cavebot "<bot>" pvpstate          hand, secure, skull, pz lock, target
//
// `pvphand` holds only while the bot's AI is paused (`aipause on`): a running bot picks its own hand.
// The matrix sets marks and skulls directly and restores them; no damage is done. The expected answers
// come from the manual (3.5.2, 3.5.3) and the official data, not from the code under test.
// Journal: [PVPMATRIX] fail ... per wrong case, one [PVPMATRIX] done line.
// ============================================================================

#include "bot_engine_impl.hpp"

#include "creatures/players/grouping/party.hpp"

namespace {
	struct PvpTestCase {
		const char* name;
		Skulls_t skull; // the target's skull
		bool hitMe; // the target attacked the attacker
		bool hitAlly; // the target attacked the attacker's party member
		bool allyHitBack; // ... who then hit back
		bool allyStarted; // the ally attacked the target first
		bool party; // the target is the party member itself
	};

	constexpr PvpTestCase PVP_TEST_CASES[] = {
		{ "neutral", SKULL_NONE, false, false, false, false, false },
		{ "white", SKULL_WHITE, false, false, false, false, false },
		{ "red", SKULL_RED, false, false, false, false, false },
		{ "black", SKULL_BLACK, false, false, false, false, false },
		{ "aggressor", SKULL_NONE, true, false, false, false, false },
		{ "aggressor_white", SKULL_WHITE, true, false, false, false, false },
		{ "aggressor_red", SKULL_RED, true, false, false, false, false },
		{ "aggressor_black", SKULL_BLACK, true, false, false, false, false },
		{ "ally_aggressor", SKULL_NONE, false, true, false, false, false },
		{ "ally_aggressor_white", SKULL_WHITE, false, true, false, false, false },
		{ "ally_aggressor_red", SKULL_RED, false, true, false, false, false },
		{ "ally_hit_back", SKULL_WHITE, false, true, true, false, false },
		{ "ally_started", SKULL_NONE, false, true, false, true, false },
		{ "party_member", SKULL_NONE, false, false, false, false, true },
		{ "party_member_white", SKULL_WHITE, false, false, false, false, true },
	};

	constexpr std::pair<const char*, PvpMode_t> PVP_TEST_HANDS[] = {
		{ "dove", PVP_MODE_DOVE }, { "white", PVP_MODE_WHITE_HAND }, { "yellow", PVP_MODE_YELLOW_HAND }, { "red", PVP_MODE_RED_FIST }
	};
}

std::string BotEngine::pvpMatrixCommand(const std::string& args) {
	std::vector<std::shared_ptr<Player>> cast;
	for (const auto& name : explodeString(args, ";")) {
		const auto player = g_game().getPlayerByName(name);
		if (!player || !player->isBotPlayer() || !s_debugPinned.count(player->getGUID())) {
			return fmt::format("pvpmatrix: '{}' is not an awake, pinned bot", name);
		}
		cast.push_back(player);
	}
	if (cast.size() != 3) return "usage: pvpmatrix <attacker>;<target>;<ally> (three pinned bots, outside a protection zone)";
	if (!botcompat::expertPvpOn() || g_game().getWorldType() != WORLD_TYPE_PVP) return "pvpmatrix: needs Expert PvP on an open PvP world";
	const auto &me = cast[0], &target = cast[1], &ally = cast[2];
	for (const auto& p : cast) {
		if (p->getParty()) return fmt::format("pvpmatrix: '{}' is in a party", p->getName());
		if (p->getZoneType() != ZONE_NORMAL) return fmt::format("pvpmatrix: '{}' stands in a special zone", p->getName());
		if (p->isPzLocked()) return fmt::format("pvpmatrix: '{}' is still in a fight", p->getName());
	}
	if (Combat::isProtected(me, target) || me->isGuildMate(target) || ally->isGuildMate(target)) {
		return "pvpmatrix: protected level or same guild, pick other bots";
	}

	const auto clear = [&] {
		for (const auto& p : cast) {
			clearPvpMarks(p);
		}
	};

	uint32_t run = 0, failed = 0;
	const auto check = [&](const std::string& what, bool ok) {
		run++;
		if (!ok) {
			failed++;
			botlog::warn("[PVPMATRIX] fail {}", what);
		}
	};

	for (const auto& c : PVP_TEST_CASES) {
		clear();
		const auto party = Party::create(me);
		const auto& mate = c.party ? target : ally;
		if (!party || !party->invitePlayer(mate) || !party->joinParty(mate)) {
			clear();
			return "pvpmatrix: could not form the test party";
		}
		for (const auto& [handName, hand] : PVP_TEST_HANDS) {
			for (const bool secure : { true, false }) {
				for (const bool aimed : { true, false }) { // the chosen target, or someone an area spell reaches
					clear();
					if (c.allyStarted) ally->addAttacked(target);
					if (c.hitAlly) target->addAttacked(ally);
					if (c.allyHitBack) ally->addAttacked(target);
					if (c.hitMe) target->addAttacked(me);
					target->setSkull(c.skull);
					me->setPvpMode(hand);
					me->setSecureMode(secure);

					const bool allyHelp = c.hitAlly && !c.allyStarted;
					const bool skulled = c.skull != SKULL_NONE;
					const bool marked = skulled || c.hitMe; // marked as this player sees him
					bool expected = false;
					if (!c.party) {
						const bool byHand = hand == PVP_MODE_RED_FIST || c.hitMe
							|| (hand >= PVP_MODE_WHITE_HAND && allyHelp)
							|| (hand == PVP_MODE_YELLOW_HAND && marked);
						const bool secureStops = secure && !marked && hand != PVP_MODE_RED_FIST;
						const bool closedFist = !secure && aimed;
						expected = (byHand && !secureStops) || closedFist;
					}
					const bool got = aimed ? Combat::canTargetCreature(me, target) == RETURNVALUE_NOERROR
						: Combat::checkExpertPvpMode(me, target) == RETURNVALUE_NOERROR;
					const auto label = fmt::format("case={} hand={} secure={} aimed={}", c.name, handName, secure ? 1 : 0, aimed ? 1 : 0);
					check(fmt::format("{} allowed={} expected={}", label, got ? 1 : 0, expected ? 1 : 0), got == expected);
					if (!aimed || !expected || !got) continue;

					// What the attack costs: a white skull and a protection-zone lock, or not.
					me->onAttackedCreature(target);
					const bool defensiveHand = hand == PVP_MODE_DOVE || hand == PVP_MODE_WHITE_HAND;
					const bool helpHand = hand == PVP_MODE_WHITE_HAND || hand == PVP_MODE_YELLOW_HAND;
					const bool justified = marked || (helpHand && allyHelp);
					const bool gotSkull = me->getSkull() == SKULL_WHITE;
					check(fmt::format("{} skull={} expected={}", label, gotSkull ? 1 : 0, justified ? 0 : 1), gotSkull != justified);
					const bool expectLock = !(c.hitMe && (defensiveHand || !skulled));
					check(fmt::format("{} pzlock={} expected={}", label, me->isPzLocked() ? 1 : 0, expectLock ? 1 : 0), me->isPzLocked() == expectLock);
					if (c.hitMe && defensiveHand) {
						// hitting back leaves no mark, so killing the defender stays unjustified
						check(fmt::format("{} defender_marked={}", label, me->hasAttacked(target) ? 1 : 0), !me->hasAttacked(target));
					}
				}
			}
		}
		clear();
		if (const auto formed = me->getParty()) formed->disband();
	}

	// A black skull may not choose red fist.
	me->setSkull(SKULL_BLACK);
	check("black_skull may choose red fist", me->getAllowedPvpMode(PVP_MODE_RED_FIST) != PVP_MODE_RED_FIST);
	clear();
	for (const auto& p : cast) {
		p->clearAttacked();
		botcompat::resetHand(p);
	}
	botlog::debug("[PVPMATRIX] done checks={} failed={} attacker='{}' target='{}' ally='{}'", run, failed, me->getName(), target->getName(), ally->getName());
	return fmt::format("pvpmatrix {}: {} checks, {} failed", failed ? "FAIL" : "PASS", run, failed);
}

void BotEngine::clearPvpMarks(const std::shared_ptr<Player>& player) {
	player->setAttackedCreature(nullptr);
	player->removeCondition(CONDITION_INFIGHT);
	// a burn or bleed of the last fight would mark its caster again with the next tick
	for (const auto type : { CONDITION_POISON, CONDITION_FIRE, CONDITION_ENERGY, CONDITION_BLEEDING, CONDITION_DROWN, CONDITION_FREEZING, CONDITION_DAZZLED, CONDITION_CURSED }) {
		player->removeCondition(type);
	}
	player->clearAttacked();
	player->pvpSituations.clear();
	player->clearExpertPvpAggressors();
	player->damageMap.clear();
	player->pzLocked = false;
	player->unjustifiedKills.clear();
	player->setSkull(SKULL_NONE);
	player->sendIcons();
}

std::string BotEngine::pvpGlobalCommand(const std::string& command) {
	if (command.rfind("pvpclear ", 0) == 0) {
		const auto player = g_game().getPlayerByName(command.substr(9));
		if (!player || player->getName().rfind("Harness ", 0) != 0) return "pvpclear: only a test character ('Harness ...') that is online";
		clearPvpMarks(player);
		player->changeHealth(player->getMaxHealth());
		return fmt::format("pvpclear '{}' ok", player->getName());
	}
	const auto space = command.find(' ');
	const auto args = explodeString(space == std::string::npos ? "" : command.substr(space + 1), command.find('|') == std::string::npos ? ";" : "|");
	if (command.rfind("pvpmark ", 0) == 0 && args.size() == 2) {
		const auto a = g_game().getPlayerByName(args[0]), b = g_game().getPlayerByName(args[1]);
		if (!a || !b || !a->isBotPlayer() || !s_debugPinned.count(a->getGUID())) return "pvpmark: both must be online, the first a pinned bot";
		a->addAttacked(b);
		a->addInFightTicks(true);
		return fmt::format("pvpmark '{}' attacked '{}'", a->getName(), b->getName());
	}
	if (command.rfind("fleetest ", 0) == 0 && args.size() == 2) {
		const auto a = g_game().getPlayerByName(args[0]), b = g_game().getPlayerByName(args[1]);
		const auto it = b ? guidToIndex_.find(b->getGUID()) : guidToIndex_.end();
		if (!a || it == guidToIndex_.end() || !a->isBotPlayer() || !s_debugPinned.count(a->getGUID()) || !s_debugPinned.count(b->getGUID())) {
			return "fleetest: both must be awake, pinned bots";
		}
		a->addAttacked(b);
		a->addInFightTicks(true);
		BotState& bot = bots_[it->second];
		bot.state = BotAIState::FLEEING;
		bot.combatDecision = "flee";
		bot.combatStartTime = bot.lastCombatProgress = OTSYS_TIME();
		bot.attackerId = a->getID();
		bot.hasFleeTarget = bot.fleeDirectional = false;
		bot.fleeWatch = {};
		return fmt::format("fleetest '{}' flees from '{}'", b->getName(), a->getName());
	}
	int x = 0, y = 0, z = 0;
	if (command.rfind("pvparena ", 0) == 0 && args.size() == 2 && std::sscanf(args[0].c_str(), "%d,%d,%d", &x, &y, &z) == 3) {
		const size_t wanted = std::clamp(std::atoi(args[1].c_str()), 1, 12);
		const auto open = [](int cx, int cy, int cz) {
			for (int dy = -5; dy <= 5; ++dy) {
				for (int dx = -7; dx <= 7; ++dx) {
					const auto tile = g_game().map.getTile(static_cast<uint16_t>(cx + dx), static_cast<uint16_t>(cy + dy), static_cast<uint8_t>(cz));
					if (!tile || !tile->getGround() || tile->getCreatureCount() > 0 || !tile->getGround()->hasWalkStack()
					    || tile->hasFlag(TILESTATE_PROTECTIONZONE | TILESTATE_NOPVPZONE | TILESTATE_PVPZONE | TILESTATE_BLOCKSOLID | TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT)) {
						return false;
					}
				}
			}
			return true;
		};
		std::vector<Position> found;
		for (int r = 0; r <= 400 && found.size() < wanted; r += 4) {
			for (int dy = -r; dy <= r && found.size() < wanted; dy += 4) {
				for (int dx = -r; dx <= r && found.size() < wanted; dx += (std::abs(dy) == r ? 4 : std::max(1, 2 * r))) {
					const Position p(static_cast<uint16_t>(x + dx), static_cast<uint16_t>(y + dy), static_cast<uint8_t>(z));
					const bool apart = std::ranges::all_of(found, [&](const Position& f) {
						return std::max(std::abs(f.x - p.x), std::abs(f.y - p.y)) >= 40;
					});
					if (apart && open(p.x, p.y, p.z)) found.push_back(p);
				}
			}
		}
		std::string out = "pvparena";
		for (const auto& p : found) out += fmt::format(" {},{},{}", p.x, p.y, p.z);
		return out;
	}
	return "usage: pvpmark <A>;<B> | fleetest <A>;<B> | pvparena <x,y,z>;<n>";
}

std::string BotEngine::pvpTestCommand(BotState& bot, const std::shared_ptr<Player>& player, const std::string& command) {
	if (!player || player->isRemoved()) return fmt::format("Bot '{}' is not awake.", bot.name);
	if (dyingBots_.contains(bot.guid)) return fmt::format("Bot '{}' is respawning.", bot.name);
	const auto args = explodeString(command, " ");
	const auto state = [&] {
		const auto target = player->getAttackedCreature();
		return fmt::format("pvpstate bot='{}' hand={} secure={} skull={} pzlock={} hp={}/{} target='{}' pos=({},{},{})", bot.name,
			expertpvp::modeName(player->getEffectivePvpMode()), player->hasSecureMode() ? 1 : 0, static_cast<int>(player->getSkull()),
			player->isPzLocked() ? 1 : 0, player->getHealth(), player->getMaxHealth(), target ? target->getName() : "",
			player->getPosition().x, player->getPosition().y, player->getPosition().z);
	};
	if (args[0] == "pvpstate") return state();
	if (!s_debugPinned.count(bot.guid)) return fmt::format("Bot '{}' is not pinned (test drivers act on pinned bots only).", bot.name);
	if (args[0] == "pvpwar") {
		player->reloadGuildWarList();
		return fmt::format("pvpwar bot='{}' wars={}", bot.name, player->guildWarVector.size());
	}
	if (args[0] == "pvpfrags") {
		if (args.size() > 1 && args[1] == "reset") player->unjustifiedKills.clear();
		const auto& kills = player->unjustifiedKills;
		return kills.empty() ? "pvpfrags n=0" : fmt::format("pvpfrags n={} last={:.4f}", kills.size(), kills.back().weight);
	}
	if (args[0] == "pvpclear") {
		if (s_gangByGuid.count(bot.guid)) leaveGang(bot.guid);
		assistAllies_.erase(bot.guid);
		if (bot.state == BotAIState::PK_ATTACK) exitPK(bot);
		if (bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING) exitCombat(bot);
		bot.state = BotAIState::IDLE;
		bot.deathPauseUntil = 0; // no rest at the temple after a death
		bot.seenPKers.clear();
		bot.ignoredAttackerId = 0;
		s_reengageTarget.erase(bot.guid);
		s_returnPos.erase(bot.guid);
		clearPvpMarks(player);
		botcompat::resetHand(player);
		return state();
	}
	if (args.size() < 2) return fmt::format("usage: {} <value>", args[0]);
	if (args[0] == "pvpvigilante") {
		const auto target = g_game().getPlayerByName(command.substr(args[0].size() + 1));
		if (!target) return "pvpvigilante: target not online";
		return fmt::format("pvpvigilante {} {}", startVigilante(bot, player, target) ? "engaged" : "refused", state());
	}
	if (args[0] == "pvpparty") {
		const auto leader = g_game().getPlayerByName(command.substr(args[0].size() + 1));
		if (!leader || leader == player) return "pvpparty: player not online";
		auto party = leader->getParty();
		if (!party) party = Party::create(leader);
		if (!activateBotForParty(bot.guid, leader->getID(), player->getPosition())) return "pvpparty: refused";
		party->invitePlayer(player);
		return fmt::format("pvpparty {}", party->joinParty(player) ? "joined" : "refused");
	}
	if (args[0] == "pvphand") {
		for (const auto& [name, mode] : PVP_TEST_HANDS) {
			if (args[1] == name) {
				botcompat::applyHand(player, mode, args.size() < 3 || args[2] != "open");
				return state();
			}
		}
	} else if (args[0] == "pvpskull") {
		constexpr std::pair<const char*, Skulls_t> skulls[] = { { "none", SKULL_NONE }, { "white", SKULL_WHITE }, { "red", SKULL_RED }, { "black", SKULL_BLACK } };
		for (const auto& [name, skull] : skulls) {
			if (args[1] == name) {
				player->setSkull(skull);
				return state();
			}
		}
	} else if (args[0] == "pvpstep") {
		constexpr std::pair<const char*, Direction> steps[] = { { "n", DIRECTION_NORTH }, { "e", DIRECTION_EAST }, { "s", DIRECTION_SOUTH }, { "w", DIRECTION_WEST } };
		for (const auto& [name, direction] : steps) {
			if (args[1] == name) {
				const auto result = g_game().internalMoveCreature(player, direction);
				bot.currentPos = player->getPosition();
				return fmt::format("pvpstep {} result=\"{}\" {}", name, result == RETURNVALUE_NOERROR ? "moved" : getReturnMessage(result), state());
			}
		}
	}
	return "usage: pvphand dove|white|yellow|red [secure|open] | pvpskull none|white|red|black | pvpstep n|e|s|w | pvpvigilante <player> | pvpstate";
}
