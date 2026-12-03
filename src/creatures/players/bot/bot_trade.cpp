/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_trade.cpp — #68 slice 1 (#69 + #70): a real player trades with a bot through the stock
// trade window, at a per-bot price with a per-player credit.
//
// The stock handlers own every item move. A bot uses exactly the calls a client would cause:
//   player right-clicks Trade with a bot   -> Game::playerRequestTrade (player side, stock)
//                                              bot.tradeState = TRADE_ACKNOWLEDGE
//   bot counter-offers                     -> Game::playerRequestTrade(bot, <item position>)
//   player presses Accept                  -> Game::playerAcceptTrade (player side, stock)
//   bot accepts LAST, after a re-verify    -> Game::playerAcceptTrade(bot) -> the stock transfer
//   anything else                          -> Game::internalCloseTrade(bot)
// Nothing here moves an item outside those calls except (a) minting the bot's payment coins from
// its own bank balance before it offers them and (b) putting coins back into the bank: a coin
// stack is created only after the same value left the bank, and removed only before the same
// value goes back in. No other item is created or destroyed.
//
// Client-less side: Player::sendTradeItemRequest / sendTradeClose / sendTextMessage are all
// `if (client)` guarded, so the stock flow runs unchanged on a bot. The bot has no "trade
// request" packet to react to; the engine polls its own tradeState (200 ms heal slot, every
// awake bot, aiPaused included). To name an item in its own backpack it "opens" the item's
// parent container at cid 15 (Player::addContainer, what a client's use would do), builds the
// position with Game::internalGetPosition and closes it again after the request.
//
// Why the bot always accepts LAST: the stock transfer runs inside the second playerAcceptTrade.
// The bot never holds a standing accept, so the re-verify and the transfer happen in the same
// dispatcher call with nothing in between -- no window for a swapped offer. A change to an
// offered item (or anything inside an offered container) is closed by stock
// Player::checkTradeState anyway; the per-tick signature check is the engine's own backstop and
// answers "You changed the offer. Declined!".
//
// Did it work? Judged by OUTCOME (round-10 fix): stock internalMoveItem moves a whole stackable by
// cloning it and removing the original, so the offered coin/rune/potion objects are "removed" even
// on success. snapTransfer/judgeTransfer compare coin value and per-id counts of each side's own
// offer before and after playerAcceptTrade; gold budgets and counters are charged by the coins that
// moved; arrived coin objects are banked (depositNewCoins). Before countering and before accepting
// the bot asks the stock dry run (internalAddItem test) whether each side can take the other's offer.
//
// Pricing (#70): ref = bot_market_item_prices (market_max -> npc_sell -> npc_buy, the order
// BotMarket._loadRefPrices uses), else ItemType buy/sell price. Each bot has a fixed personality
// (guid hash): buys at 50-120 % and sells at 80-250 % of ref. A repeat customer earns credit
// (2 %/completed trade + 1 %/100k traded, max 10 %, 7-day idle expiry, in memory): the bot sells
// cheaper and buys dearer. Every quote is then clamped to a no-arbitrage band shared by ALL bots
// (buy <= min(90, botMarketBuyFloorPct-5) % of ref, sell >= max(115, botMarketSellCeilingPct+5) %
// of ref, buy <= 90 % of the NPC shop price, sell >= 110 % of the NPC buy-back price), so no
// bot -> bot, bot -> NPC, NPC -> bot or trade -> bot-market-accept loop makes a profit.
//
// Telemetry (always on; trades are rare): one line per session end
//   [BOT_TRADE] bot='<b>' player='<p>' mode=<sell|buy|-> gave='<bot item>' got='<player item>'
//               value=<gp> price_pct=<pct of ref> credit=<pct> -> done|cancel why=<reason>
//               [coins_in=<gp> coins_out=<gp> banked=<gp> bank=<gp> [check='<failed condition>']]
// Admin: `/cavebot trade [status|on|off|table <id,id,...> [bots]]`.
//
// Hibernated bots cannot trade: they are not in the world, so the stock request already answers
// "Sorry, not possible." A bot in a trade refuses ambient hibernation; an explicit one (admin,
// bed, hibernateall) closes the trade first and returns minted coins to the bank.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

namespace {

	// ---- personality / credit / band ----
	constexpr int32_t kBuyPctMin = 50;
	constexpr int32_t kBuyPctMax = 120;
	constexpr int32_t kSellPctMin = 80;
	constexpr int32_t kSellPctMax = 250;
	constexpr int32_t kCreditMaxPct = 10;
	constexpr int32_t kCreditPctPerTrade = 2;
	constexpr int64_t kCreditGpPerPct = 100000;
	constexpr int64_t kCreditTtlMs = 7LL * 24 * 3600 * 1000;
	constexpr size_t kCreditCap = 50000;
	constexpr int32_t kBandBuyCeilMaxPct = 90;
	constexpr int32_t kBandSellFloorMinPct = 115;
	constexpr int32_t kNpcShopCeilPct = 90;  // bot never pays more than this % of what an NPC charges
	constexpr int32_t kNpcBuyBackFloorPct = 110;  // bot never sells below this % of what an NPC pays

	// ---- session ----
	constexpr int64_t kMaxTradeGp = 1000000;  // 100 crystal coins: one coin stack, one window
	constexpr int32_t kReactMinMs = 800;
	constexpr int32_t kReactMaxMs = 2000;
	constexpr int32_t kAcceptMinMs = 400;
	constexpr int32_t kAcceptMaxMs = 1200;
	constexpr int64_t kSessionTimeoutMs = 90000;
	constexpr uint8_t kTradeCid = 0x0F;

	// ---- rate limits / budgets ----
	constexpr int64_t kPlayerMinGapMs = 5000;  // between two trade requests by one player (any bot)
	constexpr int32_t kPlayerStartsPerHour = 40;
	constexpr int64_t kPairCooldownMs = 15000;  // same bot + player after a cancel
	constexpr int64_t kDayMs = 24LL * 3600 * 1000;
	constexpr int64_t kPlayerSellBudgetGpDay = 5000000;  // gold one player can take from bots by selling, per 24 h
	constexpr int64_t kBotBuyBudgetGpDay = 2000000;  // gold one bot pays out for goods, per 24 h

	struct TradeRef {
		int64_t ref = 0;
		int64_t npcCharge = 0;  // what an NPC shop charges a player (0 = no shop)
		int64_t npcPays = 0;  // what an NPC pays a player (0 = nobody buys it)
	};
	std::unordered_map<uint16_t, TradeRef> s_tradeRef;

	enum class TradeMode : uint8_t { NONE,
		                             SELL,
		                             BUY };  // SELL: bot sells, player pays coins. BUY: bot buys, pays coins.
	enum class TradePhase : uint8_t { PENDING,
		                              OFFERED };

	// One open trade per bot. #71 (chat negotiation) plugs in here: a parsed "2 great health potion"
	// sets wantItemId/wantCount on the partner's session and re-runs the offer step (the bot can only
	// change its offer by closing and re-requesting, so that is a re-offer, still re-verified). #72
	// (wts/wtb router) only needs the stock scan + quotes below (tradeStockFor / unit quotes).
	struct TradeSession {
		uint32_t partnerId = 0;
		uint32_t partnerGuid = 0;
		std::string partnerName;
		TradeMode mode = TradeMode::NONE;
		TradePhase phase = TradePhase::PENDING;
		std::shared_ptr<Item> partnerItem;
		uint64_t partnerSig = 0;
		int64_t partnerValue = 0;  // SELL: coins offered; BUY: goods value at the bot's buy quote
		std::shared_ptr<Item> botItem;
		uint64_t botSig = 0;
		bool botItemMinted = false;  // payment coins minted from the bank (refund on cancel)
		int64_t priceGp = 0;  // SELL: the bot's ask; BUY: the coins the bot pays
		int32_t pricePct = 0;
		int32_t creditPct = 0;
		int64_t startedMs = 0;
		int64_t actAtMs = 0;
		int64_t acceptAtMs = 0;
		int32_t lastHealth = 0;
		uint16_t wantItemId = 0;  // #71 hook: the item the player asked for in chat (0 = bot picks)
		uint16_t wantCount = 0;
		// Filled just before the transfer: a moved stackable is a CLONE (stock internalMoveItem), so
		// the offered objects cannot describe themselves afterwards.
		std::string gaveDesc;
		std::string gotDesc;
		std::string logTail;  // appended to the [BOT_TRADE] line (coins moved, bank deposit, deltas)
	};
	std::unordered_map<uint32_t, TradeSession> s_tradeSessions;  // bot guid -> session

	struct CreditEntry {
		uint32_t trades = 0;
		int64_t volumeGp = 0;
		int64_t lastMs = 0;
	};
	std::unordered_map<uint64_t, CreditEntry> s_tradeCredit;  // (bot guid << 32 | player guid)

	struct PlayerRate {
		int64_t lastStartMs = 0;
		int64_t hourStartMs = 0;
		int32_t starts = 0;
		int64_t dayStartMs = 0;
		int64_t soldGp = 0;
	};
	std::unordered_map<uint32_t, PlayerRate> s_tradeRate;  // player guid

	struct BotBudget {
		int64_t dayStartMs = 0;
		int64_t spentGp = 0;
	};
	std::unordered_map<uint32_t, BotBudget> s_botBuyBudget;  // bot guid
	std::unordered_map<uint64_t, int64_t> s_pairCooldownUntil;

	bool s_tradeOn = true;
	int64_t s_tradeNextSweepMs = 0;
	struct TradeCounters {
		uint64_t requests = 0;
		uint64_t done = 0;
		uint64_t cancelled = 0;
		uint64_t refused = 0;
		int64_t goldIn = 0;  // coins players paid bots (deposited)
		int64_t goldOut = 0;  // coins bots paid players
	} s_tradeCnt;

	uint64_t mix64(uint64_t x) {
		x += 0x9E3779B97F4A7C15ULL;
		x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
		x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
		return x ^ (x >> 31);
	}

	uint64_t pairKey(uint32_t botGuid, uint32_t playerGuid) {
		return (static_cast<uint64_t>(botGuid) << 32) | playerGuid;
	}

	// Deterministic per bot: the same bot quotes the same personality across restarts and reloads.
	int32_t botBuyPct(uint32_t guid) {
		return kBuyPctMin + static_cast<int32_t>(mix64(guid ^ 0x7A11BE5ULL) % (kBuyPctMax - kBuyPctMin + 1));
	}
	int32_t botSellPct(uint32_t guid) {
		return kSellPctMin + static_cast<int32_t>(mix64(guid ^ 0x5E11A5ULL) % (kSellPctMax - kSellPctMin + 1));
	}

	int32_t bandBuyCeilPct() {
		const auto cfg = static_cast<int32_t>(g_configManager().getNumber(BOT_MARKET_BUY_FLOOR_PCT));
		return std::max<int32_t>(1, std::min<int32_t>(kBandBuyCeilMaxPct, cfg - 5));
	}
	int32_t bandSellFloorPct() {
		const auto cfg = static_cast<int32_t>(g_configManager().getNumber(BOT_MARKET_SELL_CEILING_PCT));
		return std::max<int32_t>(kBandSellFloorMinPct, cfg + 5);
	}

	std::optional<TradeRef> tradeRefFor(uint16_t itemId) {
		if (auto it = s_tradeRef.find(itemId); it != s_tradeRef.end()) {
			return it->second;
		}
		// Not in bot_market_item_prices: the item's own NPC prices (ItemType::buyPrice is what a
		// shop charges, sellPrice what an NPC pays). Currency-blind (see bot_data.cpp), which is
		// why the table wins whenever it has the item.
		const ItemType &it = Item::items[itemId];
		if (it.id == 0) {
			return std::nullopt;
		}
		TradeRef r;
		r.npcCharge = it.buyPrice;
		r.npcPays = it.sellPrice;
		r.ref = r.npcCharge > 0 ? r.npcCharge : r.npcPays;
		if (r.ref <= 0) {
			return std::nullopt;
		}
		return r;
	}

	int32_t creditPctFor(uint32_t botGuid, uint32_t playerGuid, int64_t nowMs) {
		auto it = s_tradeCredit.find(pairKey(botGuid, playerGuid));
		if (it == s_tradeCredit.end()) {
			return 0;
		}
		if (nowMs - it->second.lastMs > kCreditTtlMs) {
			s_tradeCredit.erase(it);
			return 0;
		}
		const int64_t pct = static_cast<int64_t>(it->second.trades) * kCreditPctPerTrade + it->second.volumeGp / kCreditGpPerPct;
		return static_cast<int32_t>(std::min<int64_t>(kCreditMaxPct, pct));
	}

	// Unit price the bot ASKS for one item (it sells). 0 = not for sale (no reference value).
	int64_t unitSellQuote(uint32_t botGuid, uint16_t itemId, int32_t creditPct) {
		const auto r = tradeRefFor(itemId);
		if (!r) {
			return 0;
		}
		int64_t q = r->ref * botSellPct(botGuid) * (100 - creditPct) / 10000;
		q = std::max<int64_t>(q, (r->ref * bandSellFloorPct() + 99) / 100);
		if (r->npcPays > 0) {
			q = std::max<int64_t>(q, (r->npcPays * kNpcBuyBackFloorPct + 99) / 100);
		}
		return std::max<int64_t>(1, q);
	}

	// Unit price the bot PAYS for one item (it buys). 0 = it does not buy this.
	int64_t unitBuyQuote(uint32_t botGuid, uint16_t itemId, int32_t creditPct) {
		const auto r = tradeRefFor(itemId);
		if (!r) {
			return 0;
		}
		int64_t q = r->ref * botBuyPct(botGuid) * (100 + creditPct) / 10000;
		q = std::min<int64_t>(q, r->ref * bandBuyCeilPct() / 100);
		if (r->npcCharge > 0) {
			q = std::min<int64_t>(q, r->npcCharge * kNpcShopCeilPct / 100);
		}
		// Whatever the NPC anchors did, a buy quote stays strictly below every bot's sell quote.
		const int64_t minSell = std::max<int64_t>(1, (r->ref * bandSellFloorPct() + 99) / 100);
		q = std::min<int64_t>(q, minSell - 1);
		return std::max<int64_t>(0, q);
	}

	int32_t pctOfRef(uint16_t itemId, int64_t unit) {
		const auto r = tradeRefFor(itemId);
		return (r && r->ref > 0) ? static_cast<int32_t>(unit * 100 / r->ref) : 0;
	}

	std::string describeItem(const std::shared_ptr<Item> &item) {
		if (!item) {
			return "-";
		}
		if (const auto c = item->getContainer()) {
			return fmt::format("{} ({} items)", item->getName(), c->getItemHoldingCount());
		}
		if (item->getItemCount() > 1) {
			return fmt::format("{}x {}", item->getItemCount(), item->getName());
		}
		return item->getName();
	}

	std::vector<std::shared_ptr<Item>> offerTree(const std::shared_ptr<Item> &item) {
		std::vector<std::shared_ptr<Item>> out;
		if (!item) {
			return out;
		}
		out.push_back(item);
		if (const auto c = item->getContainer()) {
			for (const auto &sub : c->getItems(true)) {
				out.push_back(sub);
			}
		}
		return out;
	}

	// Identity + content of an offer. Any move, split, merge or swap inside it changes the value.
	uint64_t offerSig(const std::shared_ptr<Item> &item) {
		uint64_t h = 0xC0FFEEULL;
		for (const auto &i : offerTree(item)) {
			h = mix64(h ^ reinterpret_cast<uintptr_t>(i.get()));
			h = mix64(h ^ (static_cast<uint64_t>(i->getID()) << 16 | i->getItemCount()));
		}
		return h;
	}

	struct OfferScan {
		int64_t coinGp = 0;
		int64_t goodsGp = 0;  // at the bot's buy quote
		uint32_t goods = 0;
		bool blocked = false;
		std::string unpriced;  // first item the bot will not buy
	};

	OfferScan scanOffer(const std::shared_ptr<Item> &item, uint32_t botGuid, int32_t creditPct) {
		OfferScan s;
		for (const auto &i : offerTree(item)) {
			if (i->isStoreItem() || i->hasOwner()) {
				s.blocked = true;
			}
			if (const uint32_t worth = i->getWorth(); worth > 0) {
				s.coinGp += worth;
				continue;
			}
			if (i->getContainer()) {
				// A wrapper: valued as goods when the bot would buy it, otherwise it rides along free.
				if (const int64_t u = unitBuyQuote(botGuid, i->getID(), creditPct); u > 0) {
					s.goodsGp += u;
				}
				continue;
			}
			++s.goods;
			const int64_t u = unitBuyQuote(botGuid, i->getID(), creditPct);
			if (u <= 0) {
				if (s.unpriced.empty()) {
					s.unpriced = i->getName();
				}
				continue;
			}
			s.goodsGp += u * std::max<int64_t>(1, i->getItemCount());
		}
		return s;
	}

	bool sellableStock(const std::shared_ptr<Item> &i) {
		return i && !i->isRemoved() && !i->getContainer() && i->getWorth() == 0 && i->isPickupable() && i->isMovable()
			&& !i->isStoreItem() && !i->hasOwner() && !i->hasAttribute(ItemAttribute_t::UNIQUEID)
			&& !i->hasAttribute(ItemAttribute_t::ACTIONID);
	}

	// Stock = the real contents of the bot's backpack (worn equipment is never offered). There is no
	// depot / virtual stock: bot adverts are text only (bot_chat.cpp trade_items), so a bot sells
	// only what it physically carries.
	std::vector<std::shared_ptr<Item>> tradeStockFor(const std::shared_ptr<Player> &bp) {
		std::vector<std::shared_ptr<Item>> out;
		const auto bag = bp->getInventoryItem(CONST_SLOT_BACKPACK);
		const auto c = bag ? bag->getContainer() : nullptr;
		if (!c) {
			return out;
		}
		for (const auto &i : c->getItems(true)) {
			if (sellableStock(i)) {
				out.push_back(i);
			}
		}
		return out;
	}

	void botSay(const std::shared_ptr<Player> &bp, const std::string &text) {
		if (bp && !text.empty()) {
			g_game().internalCreatureSay(bp, TALKTYPE_SAY, text, false);
		}
	}

	std::string gpText(int64_t gp) {
		if (gp >= 1000000 && gp % 100000 == 0) {
			return gp % 1000000 == 0 ? fmt::format("{}kk", gp / 1000000) : fmt::format("{}.{}kk", gp / 1000000, (gp % 1000000) / 100000);
		}
		if (gp >= 10000 && gp % 1000 == 0) {
			return fmt::format("{}k", gp / 1000);
		}
		return fmt::format("{}gp", gp);
	}

	// One coin stack worth `gp` rounded DOWN to the finest denomination that fits in 100 coins.
	bool coinStackFor(int64_t gp, uint16_t &coinId, uint16_t &count, int64_t &paid) {
		static constexpr std::array<std::pair<uint16_t, int64_t>, 3> kCoins { { { ITEM_GOLD_COIN, 1 }, { ITEM_PLATINUM_COIN, 100 }, { ITEM_CRYSTAL_COIN, 10000 } } };
		for (const auto &[id, unit] : kCoins) {
			const int64_t n = gp / unit;
			if (n >= 1 && n <= 100) {
				coinId = id;
				count = static_cast<uint16_t>(n);
				paid = n * unit;
				return true;
			}
		}
		return false;
	}

	// Bank -> coins in the bot's backpack. The bank is debited only after the stack is in place.
	const char* mintPayment(const std::shared_ptr<Player> &bp, int64_t gp, std::shared_ptr<Item> &out, int64_t &paid) {
		uint16_t coinId = 0, count = 0;
		if (!coinStackFor(gp, coinId, count, paid)) {
			return "too_small";
		}
		if (static_cast<int64_t>(bp->getBankBalance()) < paid) {
			return "no_funds";
		}
		const auto bag = bp->getInventoryItem(CONST_SLOT_BACKPACK);
		const auto c = bag ? bag->getContainer() : nullptr;
		if (!c) {
			return "no_backpack";
		}
		auto coin = Item::CreateItem(coinId, count);
		if (!coin) {
			return "mint_failed";
		}
		// The bank is debited by what ACTUALLY arrived in the inventory (coin worth after - before),
		// so a merge into an existing stack or a partial add can never leave unbacked gold behind.
		const uint64_t before = bp->getMoney();
		const ReturnValue ret = g_game().internalAddItem(c, coin, INDEX_WHEREEVER, FLAG_IGNOREAUTOSTACK);
		const uint64_t after = bp->getMoney();
		if (after > before) {
			bp->setBankBalance(bp->getBankBalance() - std::min<uint64_t>(bp->getBankBalance(), after - before));
		}
		if (ret != RETURNVALUE_NOERROR) {
			return "no_room";
		}
		if (coin->isRemoved() || coin->getHoldingPlayer() != bp || static_cast<int64_t>(coin->getWorth()) != paid) {
			return "merged";  // the gold is in the bag and the bank paid for it; just not offerable
		}
		out = coin;
		return nullptr;
	}

	// ---- transfer verification by OUTCOME (round-10 fix) ----
	// Stock Game::internalMoveItem moves a whole stackable (coins, runes, potions) by cloning it and
	// removing the original, so "is the offered object now held by the other side" is false for every
	// stackable even when the trade went through. The transfer is judged instead by what each side
	// holds before and after the stock playerAcceptTrade: coin value (coins never transform) and the
	// per-id counts of each side's own offer (an item that leaves its owner cannot come back in the
	// same call; an equip transform at the DESTINATION only lowers the count further, so the source
	// test stays exact for both stackables and non-stackables).

	using IdCounts = std::map<uint16_t, int64_t>;

	IdCounts offerManifest(const std::shared_ptr<Item> &item) {
		IdCounts m;
		for (const auto &i : offerTree(item)) {
			m[i->getID()] += Item::countByType(i, -1);
		}
		return m;
	}

	// What Player::getItemTypeCount(id) counts (every slot item + everything inside it, store inbox
	// included); that member is private, so the walk is ours.
	int64_t heldCount(const std::shared_ptr<Player> &p, uint16_t itemId) {
		int64_t n = 0;
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
			const auto item = p->getInventoryItem(static_cast<Slots_t>(slot));
			if (!item) {
				continue;
			}
			if (item->getID() == itemId) {
				n += Item::countByType(item, -1);
			}
			if (const auto c = item->getContainer()) {
				for (const auto &sub : c->getItems(true)) {
					if (sub->getID() == itemId) {
						n += Item::countByType(sub, -1);
					}
				}
			}
		}
		return n;
	}

	IdCounts heldCounts(const std::shared_ptr<Player> &p, const IdCounts &a, const IdCounts &b) {
		IdCounts out;
		for (const auto* m : { &a, &b }) {
			for (const auto &[id, n] : *m) {
				if (!out.contains(id)) {
					out[id] = heldCount(p, id);
				}
			}
		}
		return out;
	}

	// Every coin object a player holds (raw pointer -> owning ref + count at snapshot time). The refs
	// keep the objects alive, so a pointer in the map can never be reused by a newly cloned stack.
	using CoinSnap = std::unordered_map<const Item*, std::pair<std::shared_ptr<Item>, uint32_t>>;

	CoinSnap heldCoins(const std::shared_ptr<Player> &p) {
		CoinSnap out;
		auto add = [&out](const std::shared_ptr<Item> &i) {
			if (i && i->getWorth() > 0) {
				out.emplace(i.get(), std::make_pair(i, static_cast<uint32_t>(i->getItemCount())));
			}
		};
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
			const auto item = p->getInventoryItem(static_cast<Slots_t>(slot));
			if (!item) {
				continue;
			}
			add(item);
			if (const auto c = item->getContainer()) {
				for (const auto &sub : c->getItems(true)) {
					add(sub);
				}
			}
		}
		return out;
	}

	struct TransferSnapshot {
		IdCounts botOffer;
		IdCounts partnerOffer;
		IdCounts botHeld;
		IdCounts partnerHeld;
		int64_t botMoney = 0;
		int64_t partnerMoney = 0;
		int64_t botOfferCoins = 0;
		int64_t partnerOfferCoins = 0;
		CoinSnap botCoins;
	};

	TransferSnapshot snapTransfer(const std::shared_ptr<Player> &bp, const std::shared_ptr<Player> &partner, const std::shared_ptr<Item> &botItem, const std::shared_ptr<Item> &partnerItem) {
		TransferSnapshot t;
		t.botOffer = offerManifest(botItem);
		t.partnerOffer = offerManifest(partnerItem);
		t.botHeld = heldCounts(bp, t.botOffer, t.partnerOffer);
		t.partnerHeld = heldCounts(partner, t.botOffer, t.partnerOffer);
		t.botMoney = static_cast<int64_t>(bp->getMoney());
		t.partnerMoney = static_cast<int64_t>(partner->getMoney());
		for (const auto &i : offerTree(botItem)) {
			t.botOfferCoins += i->getWorth();
		}
		for (const auto &i : offerTree(partnerItem)) {
			t.partnerOfferCoins += i->getWorth();
		}
		t.botCoins = heldCoins(bp);
		return t;
	}

	enum class TransferOutcome : uint8_t { DONE,
		                                   NOTHING,
		                                   PARTIAL };

	struct TransferResult {
		TransferOutcome outcome = TransferOutcome::NOTHING;
		int64_t botMoneyDelta = 0;
		int64_t partnerMoneyDelta = 0;
		std::string detail;  // first failed condition, for the log
	};

	// `own` left `holder` when its count of every own id fell by the own amount (net of what the other
	// side's offer brought in of the same id). `moved` = at least one own id fell at all.
	bool ownLeft(const std::shared_ptr<Player> &holder, const IdCounts &before, const IdCounts &own, const IdCounts &other, bool &moved, std::string &detail, const char* side) {
		bool ok = true;
		for (const auto &[id, n] : own) {
			const int64_t was = before.contains(id) ? before.at(id) : 0;
			const int64_t now = heldCount(holder, id);
			const int64_t incoming = other.contains(id) ? other.at(id) : 0;
			if (now < was) {
				moved = true;
			}
			if (now > was - n + incoming) {
				ok = false;
				if (detail.empty()) {
					detail = fmt::format("{}_kept id={} was={} now={} offered={}", side, id, was, now, n);
				}
			}
		}
		return ok;
	}

	TransferResult judgeTransfer(const std::shared_ptr<Player> &bp, const std::shared_ptr<Player> &partner, const TransferSnapshot &t) {
		TransferResult r;
		r.botMoneyDelta = static_cast<int64_t>(bp->getMoney()) - t.botMoney;
		r.partnerMoneyDelta = static_cast<int64_t>(partner->getMoney()) - t.partnerMoney;
		const int64_t wantBot = t.partnerOfferCoins - t.botOfferCoins;
		bool moved = r.botMoneyDelta != 0 || r.partnerMoneyDelta != 0;
		bool ok = bp->getTradeState() == TRADE_NONE && partner->getTradeState() == TRADE_NONE;
		if (!ok) {
			r.detail = "state_open";
		}
		if (r.botMoneyDelta != wantBot || r.partnerMoneyDelta != -wantBot) {
			ok = false;
			if (r.detail.empty()) {
				r.detail = fmt::format("money bot={:+} partner={:+} want={:+}", r.botMoneyDelta, r.partnerMoneyDelta, wantBot);
			}
		}
		ok = ownLeft(bp, t.botHeld, t.botOffer, t.partnerOffer, moved, r.detail, "bot") && ok;
		ok = ownLeft(partner, t.partnerHeld, t.partnerOffer, t.botOffer, moved, r.detail, "partner") && ok;
		r.outcome = ok ? TransferOutcome::DONE : (moved ? TransferOutcome::PARTIAL : TransferOutcome::NOTHING);
		return r;
	}

	// Coins that ARRIVED in the trade -> bank: coin objects the bot did not hold before the transfer
	// (or the growth of a stack it did), never more than `maxGp` (the bot's measured coin gain).
	// Removal first, credit second.
	int64_t depositNewCoins(const std::shared_ptr<Player> &bp, const CoinSnap &before, int64_t maxGp) {
		int64_t total = 0;
		if (maxGp <= 0) {
			return 0;
		}
		const CoinSnap after = heldCoins(bp);
		for (const auto &[raw, entry] : after) {
			if (total >= maxGp) {
				break;
			}
			const auto &[coin, count] = entry;
			int64_t fresh = count;
			if (const auto b = before.find(raw); b != before.end()) {
				fresh = count > b->second.second ? count - b->second.second : 0;
			}
			if (fresh <= 0 || count == 0) {
				continue;
			}
			const int64_t unit = static_cast<int64_t>(coin->getWorth()) / count;
			if (unit <= 0) {
				continue;
			}
			fresh = std::min<int64_t>(fresh, (maxGp - total) / unit);
			if (fresh <= 0) {
				continue;
			}
			if (g_game().internalRemoveItem(coin, static_cast<int32_t>(fresh)) == RETURNVALUE_NOERROR) {
				bp->setBankBalance(bp->getBankBalance() + static_cast<uint64_t>(fresh * unit));
				total += fresh * unit;
			}
		}
		return total;
	}

	// The stock transfer's own pre-check (Game::playerAcceptTrade dry-runs internalAddItem(..., test)
	// with flags 0 on both sides, WITHOUT subtracting what the receiver gives away): asking it first
	// lets the bot refuse in words instead of a failed transfer.
	const char* roomFailure(const std::shared_ptr<Player> &receiver, const std::shared_ptr<Item> &item, bool isBot) {
		if (!receiver || !item) {
			return nullptr;
		}
		const ReturnValue ret = g_game().internalAddItem(receiver, item, INDEX_WHEREEVER, 0, true);
		if (ret == RETURNVALUE_NOERROR) {
			return nullptr;
		}
		if (ret == RETURNVALUE_NOTENOUGHCAPACITY) {
			return isBot ? "bot_no_cap" : "partner_no_cap";
		}
		return isBot ? "bot_no_room" : "partner_no_room";
	}

	// The bot's counter-offer through the stock request (same checks a client request gets).
	bool offerFromBot(const std::shared_ptr<Player> &bp, const std::shared_ptr<Player> &partner, const std::shared_ptr<Item> &item) {
		const auto parent = item->getParent();
		const auto parentContainer = parent ? parent->getContainer() : nullptr;
		bool opened = false;
		if (parentContainer && bp->getContainerID(parentContainer) < 0) {
			bp->addContainer(kTradeCid, parentContainer);
			opened = true;
		}
		Position pos;
		uint8_t stackPos = 0;
		Game::internalGetPosition(item, pos, stackPos);
		g_game().playerRequestTrade(bp->getID(), pos, stackPos, partner->getID(), item->getID());
		if (opened) {
			bp->closeContainer(kTradeCid);
		}
		return bp->getTradeItem() == item && bp->getTradeState() == TRADE_INITIATED;
	}

	bool rateAllows(uint32_t playerGuid, int64_t nowMs) {
		auto &r = s_tradeRate[playerGuid];
		if (r.lastStartMs > 0 && nowMs - r.lastStartMs < kPlayerMinGapMs) {
			return false;
		}
		if (nowMs - r.hourStartMs > 3600 * 1000) {
			r.hourStartMs = nowMs;
			r.starts = 0;
		}
		if (r.starts >= kPlayerStartsPerHour) {
			return false;
		}
		r.lastStartMs = nowMs;
		++r.starts;
		return true;
	}

	int64_t &playerSoldToday(uint32_t playerGuid, int64_t nowMs) {
		auto &r = s_tradeRate[playerGuid];
		if (nowMs - r.dayStartMs > kDayMs) {
			r.dayStartMs = nowMs;
			r.soldGp = 0;
		}
		return r.soldGp;
	}

	int64_t &botSpentToday(uint32_t botGuid, int64_t nowMs) {
		auto &b = s_botBuyBudget[botGuid];
		if (nowMs - b.dayStartMs > kDayMs) {
			b.dayStartMs = nowMs;
			b.spentGp = 0;
		}
		return b.spentGp;
	}

	const char* modeName(TradeMode m) {
		switch (m) {
			case TradeMode::SELL:
				return "sell";
			case TradeMode::BUY:
				return "buy";
			default:
				return "-";
		}
	}

	bool botBusyFighting(const BotState &bot, const std::shared_ptr<Player> &bp) {
		return bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING || bot.state == BotAIState::PK_ATTACK
			|| bot.huntTargetId > 0 || bot.attackerId > 0 || bp->isPzLocked() || bp->getAttackedCreature() != nullptr;
	}

} // namespace

// ============================================================================
// Data
// ============================================================================

void BotEngine::loadTradePrices() {
	s_tradeRef.clear();
	auto result = Database::getInstance().storeQuery(
		"SELECT `item_id`, `market_max`, `npc_sell`, `npc_buy` FROM `bot_market_item_prices` "
		"WHERE COALESCE(`market_max`,0) > 0 OR COALESCE(`npc_sell`,0) > 0 OR COALESCE(`npc_buy`,0) > 0"
	);
	if (result) {
		do {
			const auto itemId = result->getNumber<uint16_t>("item_id");
			const auto mm = result->getNumber<int64_t>("market_max");
			const auto ns = result->getNumber<int64_t>("npc_sell");  // the NPC charges
			const auto nb = result->getNumber<int64_t>("npc_buy");  // the NPC pays
			TradeRef r;
			r.npcCharge = std::max<int64_t>(0, ns);
			r.npcPays = std::max<int64_t>(0, nb);
			r.ref = mm > 0 ? mm : (ns > 0 ? ns : nb);
			if (itemId > 0 && r.ref > 0) {
				s_tradeRef[itemId] = r;
			}
		} while (result->next());
	}
	g_logger().info("[BOT_TRADE] prices loaded refs={} (bot_market_item_prices; others fall back to NPC prices) band buy<={}% sell>={}% of ref",
		s_tradeRef.size(), bandBuyCeilPct(), bandSellFloorPct());
}

// ============================================================================
// Session driver
// ============================================================================

bool BotEngine::tradeHoldsBot(uint32_t guid) const {
	return !s_tradeSessions.empty() && s_tradeSessions.contains(guid);
}

void BotEngine::finishTradeSession(BotState &bot, const std::shared_ptr<Player> &bp, bool done, const char* why, const std::string &line) {
	auto it = s_tradeSessions.find(bot.guid);
	if (it == s_tradeSessions.end()) {
		return;
	}
	TradeSession s = std::move(it->second);
	s_tradeSessions.erase(it);

	if (bp) {
		botSay(bp, line);
		if (!done && bp->tradeState != TRADE_NONE && bp->tradeState != TRADE_TRANSFER) {
			g_game().internalCloseTrade(bp);
		}
		// Unused payment coins go back to the bank -- only the exact stack minted for this trade,
		// and only while the bot still holds it.
		if (!done && s.botItemMinted && s.botItem && !s.botItem->isRemoved() && s.botItem->getHoldingPlayer() == bp) {
			const int64_t worth = s.botItem->getWorth();
			if (g_game().internalRemoveItem(s.botItem) == RETURNVALUE_NOERROR) {
				bp->setBankBalance(bp->getBankBalance() + static_cast<uint64_t>(worth));
			}
		}
	}
	if (done) {
		++s_tradeCnt.done;
	} else {
		++s_tradeCnt.cancelled;
		s_pairCooldownUntil[pairKey(bot.guid, s.partnerGuid)] = OTSYS_TIME() + kPairCooldownMs;
	}
	const std::string gave = !s.gaveDesc.empty() ? s.gaveDesc : (s.botItem ? describeItem(s.botItem) : "-");
	const std::string got = !s.gotDesc.empty() ? s.gotDesc : (s.partnerItem ? describeItem(s.partnerItem) : "-");
	g_logger().info("[BOT_TRADE] bot='{}' player='{}' mode={} gave='{}' got='{}' value={} price_pct={} credit={} -> {}{}{}{}{}",
		bot.name, s.partnerName, modeName(s.mode), gave, got, s.priceGp, s.pricePct, s.creditPct,
		done ? "done" : "cancel", done ? "" : " why=", done ? "" : why, s.logTail.empty() ? "" : " ", s.logTail);
}

void BotEngine::endTradeForBot(BotState &bot, const char* why) {
	if (!tradeHoldsBot(bot.guid)) {
		return;
	}
	finishTradeSession(bot, bot.getPlayer(), false, why, std::string());
}

void BotEngine::tickTrade(BotState &bot) {
	const auto bp = bot.getPlayer();
	auto sit = s_tradeSessions.find(bot.guid);
	if (!bp || bp->isRemoved()) {
		if (sit != s_tradeSessions.end()) {
			finishTradeSession(bot, nullptr, false, "bot_gone", std::string());
		}
		return;
	}
	if (sit == s_tradeSessions.end()) {
		if (bp->tradeState == TRADE_NONE) [[likely]] {
			return;
		}
		beginTradeSession(bot, bp);
		return;
	}
	driveTradeSession(bot, bp);
}

void BotEngine::beginTradeSession(BotState &bot, const std::shared_ptr<Player> &bp) {
	const auto partner = bp->tradePartner;
	const int64_t nowMs = OTSYS_TIME();
	auto refuse = [&](const char* why, const std::string &line) {
		++s_tradeCnt.refused;
		botSay(bp, line);
		if (bp->tradeState != TRADE_NONE && bp->tradeState != TRADE_TRANSFER) {
			g_game().internalCloseTrade(bp);
		}
		g_logger().info("[BOT_TRADE] bot='{}' player='{}' mode=- gave='-' got='{}' value=0 price_pct=0 credit=0 -> cancel why={}",
			bot.name, partner ? partner->getName() : std::string("?"), partner && partner->tradeItem ? describeItem(partner->tradeItem) : std::string("-"), why);
	};

	// Only a fresh request is picked up. Anything else is a trade this engine never opened
	// (left over from before a /cavebot reload): close it, the bot never accepts it.
	if (bp->tradeState != TRADE_ACKNOWLEDGE || !partner || partner->isRemoved()) {
		refuse("orphan", std::string());
		return;
	}
	++s_tradeCnt.requests;
	if (!s_tradeOn) {
		refuse("off", "Not trading right now.");
		return;
	}
	if (partner->isBotPlayer()) {
		refuse("bot_partner", std::string());
		return;
	}
	if (dyingBots_.contains(bot.guid) || bp->getHealth() <= 0) {
		refuse("dying", std::string());
		return;
	}
	if (botBusyFighting(bot, bp) || isBotPzLocked(bot)) {
		refuse("combat", "Not now, I'm fighting!");
		return;
	}
	const uint32_t partnerGuid = partner->getGUID();
	if (auto cd = s_pairCooldownUntil.find(pairKey(bot.guid, partnerGuid)); cd != s_pairCooldownUntil.end()) {
		if (nowMs < cd->second) {
			refuse("cooldown", "Give me a moment.");
			return;
		}
		s_pairCooldownUntil.erase(cd);
	}
	if (!rateAllows(partnerGuid, nowMs)) {
		refuse("rate", "Slow down a bit.");
		return;
	}
	// The bot must be able to take the offer at all (capacity + a free slot) before it counters.
	if (const char* why = roomFailure(bp, partner->tradeItem, true)) {
		refuse(why, "I can't carry that.");
		return;
	}

	TradeSession s;
	s.partnerId = partner->getID();
	s.partnerGuid = partnerGuid;
	s.partnerName = partner->getName();
	s.partnerItem = partner->tradeItem;
	s.startedMs = nowMs;
	s.actAtMs = nowMs + uniform_random(kReactMinMs, kReactMaxMs);
	s.lastHealth = bp->getHealth();
	s.creditPct = creditPctFor(bot.guid, partnerGuid, nowMs);
	s_tradeSessions[bot.guid] = std::move(s);

	// Stand still for the trade (range 2 is checked by the stock accept as well).
	bp->listWalkDir.clear();
	bp->stopEventWalk();
	botSay(bp, "One moment please.");
}

void BotEngine::driveTradeSession(BotState &bot, const std::shared_ptr<Player> &bp) {
	auto &s = s_tradeSessions[bot.guid];
	const int64_t nowMs = OTSYS_TIME();

	if (bp->tradeState == TRADE_NONE) {
		finishTradeSession(bot, bp, false, s.phase == TradePhase::OFFERED ? "closed" : "closed_early", std::string());
		return;
	}
	const auto partner = g_game().getPlayerByID(s.partnerId);
	if (!partner || partner->isRemoved() || bp->tradePartner != partner) {
		finishTradeSession(bot, bp, false, "partner_gone", std::string());
		return;
	}
	if (nowMs - s.startedMs > kSessionTimeoutMs) {
		finishTradeSession(bot, bp, false, "timeout", "I don't have all day.");
		return;
	}
	const int32_t hp = bp->getHealth();
	if (botBusyFighting(bot, bp) || isBotPzLocked(bot) || hp < s.lastHealth) {
		finishTradeSession(bot, bp, false, "combat", "Not now!");
		return;
	}
	s.lastHealth = hp;
	if (!Position::areInRange<2, 2, 0>(bp->getPosition(), partner->getPosition())) {
		finishTradeSession(bot, bp, false, "moved_away", std::string());
		return;
	}
	const auto partnerItem = partner->tradeItem;
	if (!partnerItem || partnerItem != s.partnerItem) {
		finishTradeSession(bot, bp, false, "offer_changed", "You changed the offer. Declined!");
		return;
	}

	if (s.phase == TradePhase::PENDING) {
		if (nowMs < s.actAtMs) {
			return;
		}
		makeTradeOffer(bot, bp, partner);
		return;
	}

	// ---- OFFERED: re-verify on every tick ----
	if (offerSig(partnerItem) != s.partnerSig) {
		finishTradeSession(bot, bp, false, "offer_changed", "You changed the offer. Declined!");
		return;
	}
	if (bp->tradeItem != s.botItem || !s.botItem || s.botItem->isRemoved() || s.botItem->getHoldingPlayer() != bp
	    || offerSig(s.botItem) != s.botSig) {
		finishTradeSession(bot, bp, false, "bot_item_changed", std::string());
		return;
	}
	if (partner->tradeState != TRADE_ACCEPT) {
		s.acceptAtMs = 0;
		return;
	}
	if (s.acceptAtMs == 0) {
		s.acceptAtMs = nowMs + uniform_random(kAcceptMinMs, kAcceptMaxMs);
		return;
	}
	if (nowMs < s.acceptAtMs) {
		return;
	}

	// ---- final re-verify, in the same dispatcher call as the transfer ----
	const OfferScan scan = scanOffer(partnerItem, bot.guid, s.creditPct);
	if (scan.blocked) {
		finishTradeSession(bot, bp, false, "untradeable", "I can't take that.");
		return;
	}
	if (s.mode == TradeMode::SELL) {
		if (scan.goods > 0 || scan.coinGp < s.priceGp) {
			finishTradeSession(bot, bp, false, "mismatch", fmt::format("Needed {}, you offered {}. Declined!", gpText(s.priceGp), gpText(scan.coinGp)));
			return;
		}
	} else {
		if (scan.coinGp > 0 || !scan.unpriced.empty() || scan.goodsGp < s.priceGp) {
			finishTradeSession(bot, bp, false, "mismatch", "That's not what we agreed. Declined!");
			return;
		}
	}

	// Room on both sides, asked the way the stock transfer will ask it (round-10: a low-cap bot
	// countered, then the stock transfer failed).
	if (const char* why = roomFailure(bp, partnerItem, true)) {
		finishTradeSession(bot, bp, false, why, "I can't carry that.");
		return;
	}
	if (const char* why = roomFailure(partner, s.botItem, false)) {
		finishTradeSession(bot, bp, false, why, "You can't carry that.");
		return;
	}

	s.gaveDesc = describeItem(s.botItem);
	s.gotDesc = describeItem(partnerItem);
	const TransferSnapshot snap = snapTransfer(bp, partner, s.botItem, partnerItem);
	g_game().playerAcceptTrade(bp->getID());
	const TransferResult tr = judgeTransfer(bp, partner, snap);

	// Gold is charged by what MOVED, whatever the verdict: a partial transfer that paid the player
	// still counts against the faucet budgets.
	const int64_t coinsOut = std::max<int64_t>(0, -tr.botMoneyDelta);
	const int64_t coinsIn = std::max<int64_t>(0, tr.botMoneyDelta);
	int64_t deposited = 0;
	if (coinsOut > 0) {
		s_tradeCnt.goldOut += coinsOut;
		playerSoldToday(s.partnerGuid, nowMs) += coinsOut;
		botSpentToday(bot.guid, nowMs) += coinsOut;
	}
	if (coinsIn > 0) {
		deposited = depositNewCoins(bp, snap.botCoins, coinsIn);
		s_tradeCnt.goldIn += coinsIn;
	}
	s.logTail = fmt::format("coins_in={} coins_out={} banked={} bank={}", coinsIn, coinsOut, deposited, bp->getBankBalance());

	if (tr.outcome != TransferOutcome::DONE) {
		s.logTail += fmt::format(" check='{}'", tr.detail);
		if (tr.outcome == TransferOutcome::PARTIAL) {
			g_logger().error("[BOT_TRADE] partial transfer bot='{}' player='{}': {}", bot.name, s.partnerName, tr.detail);
		}
		finishTradeSession(bot, bp, false, tr.outcome == TransferOutcome::PARTIAL ? "transfer_partial" : "transfer_failed", "Hm, that didn't work.");
		return;
	}

	// ---- completed ----
	auto &cr = s_tradeCredit[pairKey(bot.guid, s.partnerGuid)];
	++cr.trades;
	cr.volumeGp += s.priceGp;
	cr.lastMs = nowMs;
	static constexpr std::array<const char*, 4> kThanks { "A pleasure doing business.", "Fair trade.", "Thanks!", "ty, come again" };
	finishTradeSession(bot, bp, true, "", kThanks[uniform_random(0, static_cast<int32_t>(kThanks.size()) - 1)]);
}

void BotEngine::makeTradeOffer(BotState &bot, const std::shared_ptr<Player> &bp, const std::shared_ptr<Player> &partner) {
	auto &s = s_tradeSessions[bot.guid];
	const int64_t nowMs = OTSYS_TIME();
	const OfferScan scan = scanOffer(s.partnerItem, bot.guid, s.creditPct);
	if (scan.blocked) {
		finishTradeSession(bot, bp, false, "untradeable", "I can't take that.");
		return;
	}

	if (scan.coinGp > 0 && scan.goods == 0) {
		// ---- the player pays: the bot sells the dearest stack the coins cover ----
		s.mode = TradeMode::SELL;
		std::shared_ptr<Item> best, cheapest;
		int64_t bestQuote = 0, cheapestQuote = 0;
		for (const auto &i : tradeStockFor(bp)) {
			if (s.wantItemId != 0 && i->getID() != s.wantItemId) {
				continue;
			}
			const int64_t unit = unitSellQuote(bot.guid, i->getID(), s.creditPct);
			if (unit <= 0) {
				continue;
			}
			const int64_t quote = unit * std::max<int64_t>(1, i->getItemCount());
			if (quote > kMaxTradeGp) {
				continue;
			}
			if (!cheapest || quote < cheapestQuote) {
				cheapest = i;
				cheapestQuote = quote;
			}
			if (quote <= scan.coinGp && quote > bestQuote) {
				best = i;
				bestQuote = quote;
			}
		}
		if (!best) {
			if (cheapest) {
				finishTradeSession(bot, bp, false, "underpaid", fmt::format("Not enough. {} is {}.", describeItem(cheapest), gpText(cheapestQuote)));
			} else {
				finishTradeSession(bot, bp, false, "no_stock", "I have nothing to sell right now.");
			}
			return;
		}
		s.botItem = best;
		s.priceGp = bestQuote;
		s.pricePct = pctOfRef(best->getID(), unitSellQuote(bot.guid, best->getID(), s.creditPct));
		s.partnerValue = scan.coinGp;
	} else if (scan.goods > 0 && scan.coinGp == 0) {
		// ---- the player sells: the bot pays coins minted from its bank ----
		s.mode = TradeMode::BUY;
		if (!scan.unpriced.empty()) {
			finishTradeSession(bot, bp, false, "unpriced", fmt::format("I don't need {}.", scan.unpriced));
			return;
		}
		if (scan.goodsGp <= 0) {
			finishTradeSession(bot, bp, false, "worthless", "That's worth nothing to me.");
			return;
		}
		if (scan.goodsGp > kMaxTradeGp) {
			finishTradeSession(bot, bp, false, "too_expensive", "Too rich for me.");
			return;
		}
		if (playerSoldToday(s.partnerGuid, nowMs) + scan.goodsGp > kPlayerSellBudgetGpDay) {
			finishTradeSession(bot, bp, false, "player_budget", "I'm not buying more from you today.");
			return;
		}
		if (botSpentToday(bot.guid, nowMs) + scan.goodsGp > kBotBuyBudgetGpDay) {
			finishTradeSession(bot, bp, false, "bot_budget", "I'm out of cash for today.");
			return;
		}
		if (const char* why = roomFailure(bp, s.partnerItem, true)) {
			finishTradeSession(bot, bp, false, why, "I can't carry that.");
			return;
		}
		std::shared_ptr<Item> coins;
		int64_t paid = 0;
		if (const char* err = mintPayment(bp, scan.goodsGp, coins, paid)) {
			finishTradeSession(bot, bp, false, err, "Can't pay for that right now.");
			return;
		}
		s.botItem = coins;
		s.botItemMinted = true;
		s.priceGp = paid;
		s.pricePct = 0;
		// price_pct for a buy: what the bot pays against the offer's reference value.
		int64_t refTotal = 0;
		for (const auto &i : offerTree(s.partnerItem)) {
			if (!i->getContainer() && i->getWorth() == 0) {
				if (const auto r = tradeRefFor(i->getID())) {
					refTotal += r->ref * std::max<int64_t>(1, i->getItemCount());
				}
			}
		}
		s.pricePct = refTotal > 0 ? static_cast<int32_t>(paid * 100 / refTotal) : 0;
		s.partnerValue = scan.goodsGp;
	} else {
		finishTradeSession(bot, bp, false, "mixed", "Coins to buy or items to sell, not both.");
		return;
	}

	// Re-asked after minting (the payment stack weighs and takes a slot) and for a sale (the bot's
	// state moved on during the 0.8-2 s reaction). A minted stack is refunded by the finish.
	if (const char* why = roomFailure(bp, s.partnerItem, true)) {
		finishTradeSession(bot, bp, false, why, "I can't carry that.");
		return;
	}
	if (!offerFromBot(bp, partner, s.botItem)) {
		finishTradeSession(bot, bp, false, "offer_failed", std::string());
		return;
	}
	s.partnerSig = offerSig(s.partnerItem);
	s.botSig = offerSig(s.botItem);
	s.phase = TradePhase::OFFERED;
	if (s.mode == TradeMode::SELL) {
		botSay(bp, scan.coinGp > s.priceGp
			? fmt::format("{} for {}, you offered {}. Accept when ready.", describeItem(s.botItem), gpText(s.priceGp), gpText(scan.coinGp))
			: fmt::format("{} for {}. Accept when ready.", describeItem(s.botItem), gpText(s.priceGp)));
	} else {
		botSay(bp, fmt::format("I'll give you {} for that. Accept when ready.", gpText(s.priceGp)));
	}
}

// Engine-wide housekeeping, once a second: sessions whose bot left the awake set (deactivated,
// hibernated by a path that skipped endTradeForBot, reloaded) and the credit / rate maps.
void BotEngine::tickTradeSweep(int64_t nowMs) {
	if (nowMs < s_tradeNextSweepMs) {
		return;
	}
	s_tradeNextSweepMs = nowMs + 1000;
	if (!s_tradeSessions.empty()) {
		std::vector<uint32_t> stale;
		for (const auto &[guid, s] : s_tradeSessions) {
			auto idx = guidToIndex_.find(guid);
			if (idx == guidToIndex_.end()) {
				stale.push_back(guid);
				continue;
			}
			const auto &b = bots_[idx->second];
			if (!b.active || b.hibernated || !b.getPlayer()) {
				stale.push_back(guid);
			}
		}
		for (uint32_t guid : stale) {
			auto idx = guidToIndex_.find(guid);
			if (idx != guidToIndex_.end()) {
				auto &b = bots_[idx->second];
				finishTradeSession(b, b.getPlayer(), false, "bot_inactive", std::string());
			} else {
				s_tradeSessions.erase(guid);
			}
		}
	}
	// Memory caps (once a minute is plenty).
	if ((nowMs / 1000) % 60 == 0) {
		std::erase_if(s_tradeCredit, [nowMs](const auto &kv) { return nowMs - kv.second.lastMs > kCreditTtlMs; });
		if (s_tradeCredit.size() > kCreditCap) {
			// Drop the oldest half: credit is a courtesy, not a balance anyone paid for.
			std::vector<int64_t> ages;
			ages.reserve(s_tradeCredit.size());
			for (const auto &[k, v] : s_tradeCredit) {
				ages.push_back(v.lastMs);
			}
			std::nth_element(ages.begin(), ages.begin() + ages.size() / 2, ages.end());
			const int64_t cut = ages[ages.size() / 2];
			std::erase_if(s_tradeCredit, [cut](const auto &kv) { return kv.second.lastMs < cut; });
		}
		std::erase_if(s_pairCooldownUntil, [nowMs](const auto &kv) { return kv.second < nowMs; });
		std::erase_if(s_tradeRate, [nowMs](const auto &kv) { return nowMs - kv.second.lastStartMs > kDayMs && nowMs - kv.second.dayStartMs > kDayMs; });
		std::erase_if(s_botBuyBudget, [nowMs](const auto &kv) { return nowMs - kv.second.dayStartMs > kDayMs; });
	}
}

// ============================================================================
// /cavebot trade [status|on|off|table <id,id,...> [bots]]
// ============================================================================

std::string BotEngine::tradeCommand(const std::string &argsIn) {
	std::string args = argsIn;
	while (!args.empty() && args.front() == ' ') {
		args.erase(args.begin());
	}
	if (args == "on" || args == "off") {
		s_tradeOn = args == "on";
		g_logger().info("[BOT_TRADE] switch {}", args);
		return fmt::format("[BOT_TRADE] trading {}", args);
	}
	if (args.rfind("table", 0) == 0) {
		// #70 verification: per-bot unit quotes (credit 0) for a list of items.
		std::istringstream is(args.substr(5));
		std::string idList;
		int32_t nBots = 20;
		is >> idList;
		if (int32_t n = 0; is >> n) {
			nBots = std::clamp<int32_t>(n, 1, 100);
		}
		std::vector<uint16_t> ids;
		for (std::size_t p = 0; p < idList.size();) {
			const std::size_t q = idList.find(',', p);
			const std::string tok = idList.substr(p, q == std::string::npos ? std::string::npos : q - p);
			if (const int32_t v = std::atoi(tok.c_str()); v > 0 && v < 65536) {
				ids.push_back(static_cast<uint16_t>(v));
			}
			if (q == std::string::npos) {
				break;
			}
			p = q + 1;
		}
		if (ids.empty()) {
			return "usage: trade table <itemId,itemId,...> [bots=20]";
		}
		std::string out = "[BOT_TRADE] table (unit buy/sell gp, credit 0)\n";
		out += "item";
		for (uint16_t id : ids) {
			const auto r = tradeRefFor(id);
			out += fmt::format(" | {} ref={}", Item::items[id].name, r ? r->ref : 0);
		}
		out += '\n';
		int32_t shown = 0;
		for (const auto &b : bots_) {
			if (shown >= nBots) {
				break;
			}
			++shown;
			std::string line = fmt::format("{} b{}%/s{}%", b.name, botBuyPct(b.guid), botSellPct(b.guid));
			for (uint16_t id : ids) {
				line += fmt::format(" | {}/{}", unitBuyQuote(b.guid, id, 0), unitSellQuote(b.guid, id, 0));
			}
			out += line + '\n';
		}
		return out;
	}
	if (!args.empty() && args != "status") {
		return "usage: trade [status|on|off|table <itemId,itemId,...> [bots]]";
	}
	return fmt::format("[BOT_TRADE] on={} sessions={} requests={} done={} cancelled={} refused={} gold_in={} gold_out={} "
	                   "refs={} credit_pairs={} band buy<={}% sell>={}%",
		s_tradeOn ? 1 : 0, s_tradeSessions.size(), s_tradeCnt.requests, s_tradeCnt.done, s_tradeCnt.cancelled, s_tradeCnt.refused,
		s_tradeCnt.goldIn, s_tradeCnt.goldOut, s_tradeRef.size(), s_tradeCredit.size(), bandBuyCeilPct(), bandSellFloorPct());
}
