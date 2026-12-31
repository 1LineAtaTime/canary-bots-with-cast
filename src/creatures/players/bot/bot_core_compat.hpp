/**
 * Bot players - core compatibility layer (Canary side).
 *
 * The bot engine TUs are shared with the Crystal tree and must stay byte-close to it. Every API that differs
 * between the two cores is reached through THIS header only, so the engine TUs carry no #ifdef. The Crystal tree
 * ships the same header with Crystal's implementations; this copy maps each name onto Canary.
 *
 * Rules:
 *  - behaviour parity: each helper reproduces what the Crystal call does, never a degraded subset;
 *  - no state here: plain inline forwarding functions and type aliases;
 *  - included once, from bot_engine_impl.hpp, after the core headers.
 *
 * Every engine call site that was rewritten goes through botcompat.
 */
#pragma once

#include "creatures/combat/combat.hpp"
#include "creatures/players/components/pvp/expert_pvp.hpp"
#include "bot_expert_pvp.hpp"
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "creatures/creature.hpp"
#include "creatures/creatures_definitions.hpp"
#include "creatures/players/components/weapon_proficiency.hpp"
#include "creatures/players/components/wheel/player_wheel.hpp"
#include "creatures/players/player.hpp"
#include "creatures/combat/spells.hpp"
#include "creatures/npcs/npc.hpp"
#include "game/game.hpp"
#include "game/scheduling/events_scheduler.hpp"
#include "creatures/players/bot/bot_host.hpp"
#include "items/item.hpp"
#include "items/items_definitions.hpp"
#include "kv/kv.hpp"
#include "map/utils/mapsector.hpp"
#include "map/mapcache.hpp"
#include "utils/tools.hpp"
#include "utils/utils_definitions.hpp"

class Guild;

// Canary does not start the decay of items that come with the map, so a map-placed floor-change item keeps its form.
inline constexpr bool BOT_MAP_ITEMS_DECAY_ON_LOAD = false;

namespace botcompat {

	inline Virtue_t getVirtue(const std::shared_ptr<Player> &player) {
		return player ? player->getVirtue() : Virtue_t::None;
	}

	// ---- 2. Monk serenity ------------------------------------------------------------------------
	inline bool isSerene(const std::shared_ptr<Player> &player) {
		return player && player->hasCondition(CONDITION_SERENE);
	}

	// ---- 3. World type ---------------------------------------------------------------------------
	inline bool worldIsNoPvp() {
		return g_game().getWorldType() == WORLD_TYPE_NO_PVP;
	}

	// ---- 4. World id: one world for each database, there is no `world_id` column, so every filter is empty ----
	inline uint8_t worldId() {
		return 0;
	}
	inline std::string worldFilter(const char* = "") {
		return {};
	}
	inline std::string worldGuidFilter(const char* = "") {
		return {};
	}
	inline std::string worldInsertCol() {
		return {};
	}
	inline std::string worldInsertVal() {
		return {};
	}

	// ---- 5. Expert PvP: Canary has it in its core (worldType "expert-pvp"). The hand is changed as a client does.
	inline bool expertPvpAllows(ExpertPvpActionKind action, const std::shared_ptr<Player> &attacker, const std::shared_ptr<Player> &target) {
		const auto decision = ExpertPvp::evaluateCombatAction(action, ExpertPvp::classifyRelation(attacker, target).facts);
		return !decision.handled || decision.allowed;
	}

	inline bool expertPvpOn() {
		return ExpertPvp::isEnabled();
	}

	inline bool expertPvpBlocksArea(const std::shared_ptr<Player> &self, const std::shared_ptr<Player> &target) {
		return ExpertPvp::isEnabled() && !expertPvpAllows(ExpertPvpActionKind::AreaSpell, self, target);
	}

	// Canary sends each field as the viewer's relation asks when the tile is sent, also after a change of the hand.
	inline void applyHand(const std::shared_ptr<Player> &self, PvpMode_t requested, bool secure) {
		const auto mode = ExpertPvp::normalizeMode(requested).mode;
		if (self->getPvpMode() == mode && self->hasSecureMode() == secure) return;
		self->setPvpMode(mode);
		self->setSecureMode(secure);
	}

	inline void resetHand(const std::shared_ptr<Player> &self) {
		if (self && ExpertPvp::isEnabled()) applyHand(self, PVP_MODE_DOVE, true);
	}

	inline bool preparePvp(const std::shared_ptr<Player> &self, const std::shared_ptr<Creature> &target,
	                       botpvp::Intent intent) {
		if (!ExpertPvp::isEnabled()) return true;
		const auto other = target ? target->getPlayer() : nullptr;
		if (!other) {
			resetHand(self);
			return true;
		}
		const auto refuse = [&](const char* reason) {
			g_logger().debug("[EXPERT_PVP] bot '{}' does not attack '{}': {}", self->getName(), other->getName(), reason);
			resetHand(self);
			if (const auto current = self->getAttackedCreature(); current && current->getPlayer())
				self->setAttackedCreature(nullptr);
			return false;
		};
		if (other == self || other->isRemoved() || other->getHealth() <= 0 || !other->getTile()
		    || !self->getTile()
		    || other->isInGhostMode() || other->isAccessPlayer() || Combat::isProtected(self, other)
		    || other->hasFlag(PlayerFlags_t::CannotBeAttacked) || self->hasFlag(PlayerFlags_t::CannotAttackPlayer)
		    || other->getZoneType() == ZONE_NOPVP || self->getZoneType() == ZONE_NOPVP) return refuse("unattackable");

		const auto skull = other->getSkull();
		const bool white = skull == SKULL_WHITE;
		const bool unrestricted = Combat::isInPvpZone(self, other)
		    || g_game().getWorldType() == WORLD_TYPE_PVP_ENFORCED;
		const bool friendly = self->isPartner(other) || self->isGuildMate(other);
		if (unrestricted && friendly) return refuse("friendly");
		const auto action = unrestricted ? botpvp::Action::Green : botpvp::decide(
		    intent, friendly, white, other->hasAttacked(self), ExpertPvp::classifyRelation(self, other).facts.protectedAllyAttacker,
		    white || skull == SKULL_RED || skull == SKULL_BLACK, self->getSkull() == SKULL_BLACK, self->isInWar(other));
		switch (action) {
			case botpvp::Action::Green: applyHand(self, PVP_MODE_DOVE, true); break;
			case botpvp::Action::White: applyHand(self, PVP_MODE_WHITE_HAND, true); break;
			case botpvp::Action::Yellow: applyHand(self, PVP_MODE_YELLOW_HAND, true); break;
			case botpvp::Action::Red: applyHand(self, PVP_MODE_RED_FIST, true); break;
			// Canary's Expert PvP does not look at secure mode: only the red fist attacks a player without a mark,
			// and at a war enemy every hand does.
			case botpvp::Action::Fist: applyHand(self, self->isInWar(other) ? PVP_MODE_DOVE : PVP_MODE_RED_FIST, false); break;
			default: return refuse(friendly ? "friendly" : "hold");
		}
		// During pursuit the existing AI waits at a protection zone boundary.
		// The actual selection and each attack still pass through the server.
		if (action != botpvp::Action::Fist && !expertPvpAllows(ExpertPvpActionKind::DirectAttack, self, other))
			return refuse("mode");
		return true;
	}

	// ---- 6. Wheel of Destiny ---------------------------------------------------------------------
	inline PlayerWheel &wheel(const std::shared_ptr<Player> &player) {
		return player->wheel();
	}

	// ---- 7. Weapon proficiency attack-range bonus -----------------------------------------------
	inline int32_t weaponProficiencyAttackRange(const std::shared_ptr<Player> &player) {
		return player ? static_cast<int32_t>(player->weaponProficiency().getStat(WeaponProficiencyBonus_t::ATTACK_RANGE)) : 0;
	}

	// ---- 8. Live NPC list ------------------------------------------------------------------------
	inline std::vector<std::shared_ptr<Npc>> npcList() {
		std::vector<std::shared_ptr<Npc>> out;
		const auto &npcs = g_game().getNpcs();
		out.reserve(npcs.size());
		for (const auto &npc : npcs) {
			out.push_back(npc);
		}
		return out;
	}

	// ---- 9. Floor tile + basic-tile cache --------------------------------------------------------
	using TileAndCache = Floor::TileAndCache;

	inline TileAndCache getTileAndCache(const std::shared_ptr<Floor> &floor, uint16_t x, uint16_t y) {
		return floor ? floor->getTileAndCache(x, y) : TileAndCache {};
	}

	// ---- 10. First free imbuement slot -----------------------------------------------------------
	inline int8_t freeImbuementSlot(const std::shared_ptr<Item> &item) {
		return item ? item->getFreeImbuementSlot() : static_cast<int8_t>(-1);
	}

	// ---- 11. Spell cast through the spell registry ------------------------------------------------
	inline TalkActionResult_t saySpell(const std::shared_ptr<Player> &player, std::string &words) {
		return g_spells().playerSaySpell(player, words, nullptr);
	}

	// ---- 12. Guild MOTD: Canary keeps it in memory, the engine takes it from the database, so both agree ----
	inline void setGuildMotd(const std::shared_ptr<Guild> &guild, const std::string &motd) {
		if (guild) {
			guild->setMotd(motd);
		}
	}

	// ---- 13. Auto-walk with the first step taken as soon as the walk delay allows ----------------
	inline void startAutoWalkImmediate(const std::shared_ptr<Creature> &creature, const std::vector<Direction> &dirs) {
		if (creature) {
			creature->startAutoWalk(dirs, false, Creature::WalkStartPolicy::ImmediateWhenReady);
		}
	}

	// ---- 14. Random owned mount, 0 when the player owns none ---------------------------------------
	inline uint16_t randomMountId(const std::shared_ptr<Player> &player) {
		return player ? player->getRandomMountId() : 0;
	}

	// ---- seasonal events: read the core's own event state ---------------------------------------
	// Lua quest scripts keep world-quest state in KV (`kv:scoped("a_piece_of_cake"):set(...)`). The
	// engine reads it, never writes it. A missing key costs KVStore a DB load on every get, so the
	// caller rate-limits reads of keys that may not exist yet (bot_event.cpp). `found` tells a
	// missing key from a stored 0/false.
	inline double kvNumber(const std::string &scope, const std::string &key, double def, bool* found = nullptr) {
		const auto v = g_kv().scoped(scope)->get(key);
		if (found) {
			*found = v.has_value();
		}
		return v ? v->getNumber() : def;
	}
	inline bool kvBool(const std::string &scope, const std::string &key, bool def) {
		const auto v = g_kv().scoped(scope)->get(key);
		if (!v) {
			return def;
		}
		if (std::holds_alternative<BooleanType>(v->getVariant())) {
			return v->get<BooleanType>();
		}
		return v->getNumber() != 0.0;
	}
	// One field of a KV value stored as a Lua table (a map), e.g. an event's world record
	// `kv.scoped("lightbearer"):set("world", { occ = ..., result = ... })`. `found` tells
	// a present key from a missing one (the field itself may still be absent: then `def`).
	inline std::shared_ptr<ValueWrapper> kvMapField(const std::string &scope, const std::string &key, const std::string &field, bool* found = nullptr) {
		const auto v = g_kv().scoped(scope)->get(key);
		if (found) {
			*found = v.has_value();
		}
		if (!v || !std::holds_alternative<MapType>(v->getVariant())) {
			return nullptr;
		}
		const auto &m = std::get<MapType>(v->getVariant());
		const auto it = m.find(field);
		return it != m.end() ? it->second : nullptr;
	}
	inline double kvMapNumber(const std::string &scope, const std::string &key, const std::string &field, double def, bool* found = nullptr) {
		const auto f = kvMapField(scope, key, field, found);
		return f ? f->getNumber() : def;
	}
	inline bool kvMapBool(const std::string &scope, const std::string &key, const std::string &field, bool def, bool* found = nullptr) {
		const auto f = kvMapField(scope, key, field, found);
		if (!f) {
			return def;
		}
		if (std::holds_alternative<BooleanType>(f->getVariant())) {
			return f->get<BooleanType>();
		}
		return f->getNumber() != 0.0;
	}

	// An event as the core's scheduler resolves it now (data/XML/events.xml plus GM overrides).
	// `found` = the schedule has the id; start/end/rewardUntil = its current window, else the last
	// one while its reward days run, else the next one. `active` = in a window now (or forced by a GM);
	// the event's world content (NPCs, maps) is set up at boot and stays until the next restart.
	struct EventView {
		bool found = false;
		bool active = false;
		int64_t start = 0;
		int64_t end = 0;
		int64_t rewardUntil = 0;
	};
	inline EventView eventView(const std::string &id) {
		EventView v;
		// through the executable: see botHostEventsScheduler (bot_host.hpp)
		if (const auto st = botHostEventsScheduler().getEvent(id)) {
			v.found = true;
			v.active = st->active;
			v.start = static_cast<int64_t>(st->window.start);
			v.end = static_cast<int64_t>(st->window.end);
			v.rewardUntil = static_cast<int64_t>(st->window.rewardUntil);
		}
		return v;
	}

} // namespace botcompat
