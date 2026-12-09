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
//               [change=<gp> to='bank' player_bank=<gp>]  (round 13: an overpaid sale hands the
//               difference back to the player's bank)
// Admin: `/cavebot trade [status|on|off|table <id,id,...> [bots]]`.
//
// Hibernated bots cannot trade: they are not in the world, so the stock request already answers
// "Sorry, not possible." A bot in a trade refuses ambient hibernation; an explicit one (admin,
// bed, hibernateall) closes the trade first and returns minted coins to the bank.
//
// #71 chat negotiation (rule based, words + lines in data/bot_chat/trade_talk.json): the partner's
// local say / PM is parsed for an item (aliases, items.xml names, plurals), a count, "all", price,
// stock, yes/no/cancel. A request changes the deal: stock has no "replace my offer", so the bot
// closes the window and RE-OPENS it as the initiator with exactly that stack (split off a bigger
// one if needed: remove first, add second), then waits for the player's coins (AWAIT_PAY), checks
// them, and only then goes to the slice-1 OFFERED re-verify + accept-last. A wrong payment is a
// strike: the window is closed and re-offered; the third strike calls the player a scammer (out
// loud + the advertising channel). #450: no refusal or ban follows (the owner removed the 24 h
// list). Coins that do not cover anything no longer end the session: the window shuts and the bot
// quotes (TALK phase).
// #72 router, #450 rules: a "wtb X"/"wts X" in the ADVERTISING channel only (no local say, no World
// Chat: World Chat belongs to the LFG feature) for an item of the bots' advertising catalog
// (phrases.json trade_items) is answered by ONE sleeping bot with ONE PM quote. The deal waits
// botTradeRouterHoldSec for the player's "yes" (PM follow-ups: a count, "how much", "nvm").
// #450 "the bot comes to you" (TRADE_DELIVERY): on "yes" the bot wakes on a tile no player can
// see near the buyer (in-view staging, forced past the density cap like any named wake), walks to
// them, MINTS the agreed goods (a wtb) or the agreed coins from its bank (a wts) as one item, or a
// bag / backpack of stacks when it needs more than one slot (temporary, like the seeded rope and
// shovel, #426), opens the trade itself (AWAIT_PAY), checks the player's offer (slice-1/2
// outcome-judged transfer, change for overpayment, budgets), accepts last; thanks and walks off
// every screen, then is put back home and hibernated. A wrong offer is a strike and a re-offer of
// the same bundle; the third calls the scammer in Advertising and the bot leaves. Anything but a
// completed trade destroys the minted goods / returns the minted coins to the bank. Limit: at most
// botTradePairLimit completed trades per (bot, player), in memory.
// Telemetry: [BOT_TRADE] talk/reoffer/payment/scammer lines, [TRADE_ROUTER] per routed line,
// [TRADE_DELIVERY] start/wake/arrive/offer/end/leave/logout/release.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

#include <cmath>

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
	// PENDING   player opened the window (slice 1), the bot is about to counter
	// OFFERED   both offers are up; the bot accepts last after the re-verify (slice 1)
	// TALK      #71: the window is closed (the player's coins did not cover anything) but the
	//           session waits a few seconds for the player to say what they want
	// REOFFER   #71: a chat request changed the deal; the bot closed the window and re-opens it
	//           as the INITIATOR with exactly the agreed stack (stock has no "replace my offer")
	// AWAIT_PAY #71: the bot's agreed stack is up; waiting for the player's coins. A wrong offer is
	//           a strike (window closed, re-offered); the third strike calls the player a scammer
	enum class TradePhase : uint8_t { PENDING,
		                              OFFERED,
		                              TALK,
		                              REOFFER,
		                              AWAIT_PAY };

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
		uint16_t wantItemId = 0;  // #71: the item the player asked for in chat / the router (0 = bot picks)
		uint16_t wantCount = 0;  // #71: exact count asked for (0 = the whole stack the coins cover)
		// ---- #71 negotiation ----
		int64_t firstStartedMs = 0;  // absolute cap across re-offers (kNegotiationCapMs)
		int64_t phaseSinceMs = 0;
		int32_t strikes = 0;  // wrong payments in AWAIT_PAY; kScamStrikes -> scammer
		uint32_t talkLines = 0;  // chat lines the bot acted on
		uint32_t reoffers = 0;
		int64_t lastTalkMs = 0;
		bool viaPm = false;  // the player's last line was a PM: answer by PM
		bool routed = false;  // #72: the session came from a router reservation
		std::string talkWhy;  // TALK phase: the reason logged if the player says nothing
		struct Proposal {
			uint16_t itemId = 0;
			uint16_t count = 0;
			int64_t priceGp = 0;
			int64_t atMs = 0;
		} proposal;  // a quoted deal waiting for "yes"
		// Filled just before the transfer: a moved stackable is a CLONE (stock internalMoveItem), so
		// the offered objects cannot describe themselves afterwards.
		std::string gaveDesc;
		std::string gotDesc;
		std::string logTail;  // appended to the [BOT_TRADE] line (coins moved, bank deposit, deltas)
		// ---- #450 delivery ("the bot comes to you") ----
		bool delivery = false;  // the bot came with a minted bundle and opened the window itself
		bool deliveryCoins = false;  // the bundle is coins from its bank (it buys): refunded, never destroyed
		std::shared_ptr<Item> bundle;  // the minted bundle, re-offered after a wrong payment
	};
	std::unordered_map<uint32_t, TradeSession> s_tradeSessions;  // bot guid -> session
	std::unordered_map<uint64_t, uint32_t> s_pairTrades;  // #450: completed trades per (bot, player), in memory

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
		int64_t changeGp = 0;  // round 13: overpayment handed back to the player's bank
		uint64_t changeTrades = 0;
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

	// Round 13: a stackable that a gold NPC shop sells is a commodity, and nobody pays a player more
	// than the shop does. bot_market_item_prices.market_max is the top of a scraped range and runs
	// wild on cheap stackables (worm 3492: market_max 1600 while every shop sells it for 1gp, so a
	// bot asked 2944gp). The shop price comes from the live NPC Lua (ItemType::buyPrice, the highest
	// any shop charges), not from the table's npc_sell column: tibiawiki filled npc_sell with the
	// NPC buy-back value for creature products (vampire dust 100/100, market 2500+), so that column
	// cannot tell a shop item from loot. Non-stackables keep their market reference (rares such as
	// demon legs have a token NPC value far below the market).
	bool capToShopPrice(uint16_t itemId, TradeRef &r) {
		const ItemType &it = Item::items[itemId];
		if (!it.stackable || it.buyPrice == 0 || r.ref <= static_cast<int64_t>(it.buyPrice)) {
			return false;
		}
		r.ref = it.buyPrice;
		return true;
	}

	std::optional<TradeRef> tradeRefFor(uint16_t itemId) {
		if (auto it = s_tradeRef.find(itemId); it != s_tradeRef.end()) {
			TradeRef r = it->second;
			capToShopPrice(itemId, r);
			return r;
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

	// ========================================================================
	// #71 chat negotiation + #72 wts/wtb router: rule-based talk (no LLM).
	// Words, aliases and reply lines live in data/bot_chat/trade_talk.json (loadTradeTalk).
	// ========================================================================

	constexpr int64_t kTalkGapMs = 700;  // one acted line per session per 0.7 s (typing speed)
	constexpr int64_t kProposalTtlMs = 30000;  // a quote waits this long for "yes"
	constexpr int32_t kReofferMinMs = 700;
	constexpr int32_t kReofferMaxMs = 1400;
	constexpr int32_t kRetryMinMs = 2000;  // re-offer after a wrong payment
	constexpr int32_t kRetryMaxMs = 3500;
	constexpr int32_t kPayReactMinMs = 500;
	constexpr int32_t kPayReactMaxMs = 1200;
	constexpr int64_t kAwaitPayTimeoutMs = 60000;
	constexpr int64_t kTalkPhaseTimeoutMs = 25000;
	constexpr int64_t kReofferStuckMs = 5000;
	constexpr int64_t kNegotiationCapMs = 5LL * 60 * 1000;  // whole negotiated session, all re-offers
	constexpr int32_t kScamStrikes = 3;  // owner (#68): 2 more tries after the first wrong offer
	constexpr uint16_t kAdvertisingChannel = 5;
	// router
	constexpr int64_t kRouterPlayerGapMs = 10000;  // one routed answer per player per 10 s (any item)
	constexpr int32_t kRouterPerHour = 20;
	constexpr int32_t kRouterPmDelayMinMs = 1500;  // "typing"
	constexpr int32_t kRouterPmDelayMaxMs = 4000;
	constexpr int32_t kRouterZPenalty = 64;  // a floor apart counts like 64 tiles
	// #450 delivery
	constexpr int64_t kMaxDeliveryGp = 50000000;  // one delivery: what a player can put up in one window
	constexpr uint16_t kMaxDeliveryStack = 2000;  // 20 stacks of 100 in one backpack
	constexpr uint16_t kMaxDeliveryPieces = 20;  // non-stackables: one backpack
	constexpr int64_t kDeliveryApproachMs = 120000;  // wake -> trade window open
	// #459: trade over -> off every screen. The hard cap: past it the record is released whatever
	// happened (hibernated if the bot is off-screen by then, else handed to the normal AI), so a bot
	// that cannot get out of view never holds the customer (`in_delivery`) or the AI for minutes.
	constexpr int64_t kDeliveryLeaveMs = 60000;
	constexpr int64_t kDeliveryLeaveStuckMs = 4000;  // no step for this long -> another leave tile
	constexpr int64_t kDeliveryLeaveRetryMs = 1000;  // a path to the leave tile failed -> re-pick after this
	// #463: the leave walk is a path this engine plans itself (retrace of the approach, else a BFS over
	// the live walk test), never a goTo target the walker may not reach or may reach across a teleport.
	constexpr size_t kDeliveryTrailMax = 160;  // approach breadcrumbs kept (a longer walk-in: no retrace)
	constexpr size_t kDeliveryLeaveMaxSteps = 60;  // one issued leave walk (the rest is planned on arrival)
	constexpr int64_t kDeliveryRewakeHoldMs = 30000;  // a bot the leave hibernated: no plain proximity wake
	constexpr int64_t kDeliveryReplanMs = 2000;
	constexpr int64_t kDeliveryLogoutRetryMs = 3000;
	constexpr uint32_t kDeliveryCapMargin = 100000;  // 1000.00 oz on top of the bundle: room for the payment
	// #473: the FC machine never runs while a delivery holds the AI, so a floor-change state during the
	// approach is stale (carried over the hibernation) or a hand-off goToWithDoors made: reset it; when it
	// keeps coming back and the bot has not stepped for kDeliveryFcStallMs, the approach gives up early.
	constexpr uint32_t kDeliveryFcResetMax = 3;
	constexpr int64_t kDeliveryFcStallMs = 10000;
	constexpr int32_t kDeliveryTrailBridgeMax = 10;
	// #473: an awake bot that nobody sees is put back to sleep and takes the normal off-screen wake (the
	// landing is a tile flooded out of the player's, so the walk-in is known to work; live test: an awake
	// bot 29 tiles north of the Thais temple walked into the coal-basin dead end and timed out, and the
	// router quotes by virtual position, so it may stand in another town). One on someone's screen walks
	// over only from this near (same floor); farther it is refused.
	constexpr int32_t kDeliveryAwakeWalkMax = 40;  // #473: the longest between-tick move bridged in the trail

	using Phrase = std::vector<std::string>;

	struct TradeTalk {
		bool loaded = false;
		std::vector<Phrase> yes, no, cancel, all, price, stock, where, routerBuy, routerSell;
		// round 13: a bare number is an order only next to a count word ("give me 5", "5 more")
		// or alone ("5"); a line with a chatter phrase ("im level 50", "i have 100 hp") is never
		// an order unless it also has a count word
		std::vector<Phrase> chatter, countWords;
		std::unordered_set<std::string> notCountAfter;  // "level 50", "ml 80": the number is not a count
		std::unordered_set<std::string> stop;
		std::unordered_map<std::string, int32_t> numbers;
		std::unordered_map<std::string, uint16_t> aliases;  // resolved to an item id at load
		std::unordered_map<std::string, std::vector<std::string>> lines;
	};
	TradeTalk s_talk;

	bool s_tradeChatOn = true;
	bool s_routerOn = true;
	bool s_scamCallOn = true;
	int64_t s_routerCooldownMs = 60000;
	int64_t s_routerHoldMs = 180000;

	struct NegotiationCounters {
		uint64_t talk = 0;  // chat lines a trading bot acted on
		uint64_t reoffers = 0;
		uint64_t strikes = 0;
		uint64_t scammers = 0;
		uint64_t routerHeard = 0;  // public lines with a buy/sell keyword
		uint64_t routerPm = 0;
		uint64_t routerLocal = 0;
		uint64_t routerNone = 0;
		uint64_t routerTraded = 0;  // a held bot got its routed customer's trade
		uint64_t pairLimit = 0;  // #450: refused / skipped at botTradePairLimit
	} s_negCnt;

	// #72/#450: a sleeping bot that quoted a wts/wtb by PM keeps the deal (frozen in the virtual sim,
	// refuses ambient hibernation) until the player says "yes" (-> delivery) or untilMs.
	struct RouterHold {
		uint32_t playerGuid = 0;
		uint32_t playerId = 0;
		std::string playerName;
		uint16_t itemId = 0;
		uint16_t count = 0;  // 0 = not named yet: the bot asked "how many?"
		uint8_t mode = 0;  // 1 = player buys (bot sells), 2 = player sells (bot buys)
		int64_t unit = 0;  // quoted unit price (credit included)
		int32_t credit = 0;
		int64_t untilMs = 0;
		bool wakeHeldLogged = false;  // #473: the first refused proximity wake of this hold was logged
	};
	std::unordered_map<uint32_t, RouterHold> s_routerHolds;  // bot guid

	struct RouterPending {
		int64_t fireAtMs = 0;
		uint32_t botGuid = 0;
		uint32_t playerId = 0;
		std::string line;
	};

	// #450 "the bot comes to you": one record per bot from the wake to its logout. While it exists
	// the bot's AI is held (tradeHoldsBot) and tickTrade drives it.
	enum class DeliveryPhase : uint8_t { APPROACH,
		                                 TRADING,
		                                 LEAVING };
	struct Delivery {
		uint32_t playerId = 0;
		uint32_t playerGuid = 0;
		std::string playerName;
		uint8_t mode = 0;  // 1 = player buys (bot SELLs goods), 2 = player sells (bot BUYs, pays coins)
		uint16_t itemId = 0;
		uint16_t count = 0;
		int64_t priceGp = 0;
		int32_t creditPct = 0;
		DeliveryPhase phase = DeliveryPhase::APPROACH;
		int64_t startedMs = 0;
		int64_t phaseSinceMs = 0;
		int64_t nextPlanMs = 0;
		int64_t nextLogoutMs = 0;
		Position home;  // its virtual position before the wake: put back there before it hibernates
		Position homeLast;
		Position walkTo;  // last approach target (the player's tile when planned)
		Position leaveTo;
		std::vector<Position> leaveTried;  // #459: leave tiles given up on (unreachable, reached in view, seen)
		Position leaveLastPos;  // #459: progress check for the walk out
		int64_t leaveLastMoveMs = 0;
		uint32_t leaveRepicks = 0;
		// #463: the approach walk as walked (landing first, one floor, every step adjacent). The landing
		// was off every screen and the walk from it is known to work, so the leave walks it backwards.
		std::vector<Position> trail;
		bool trailBroken = false;  // floor change / gap / too long: no retrace
		bool retraceOff = false;  // a retrace stalled: plain BFS walks from here on
		const char* leaveRoute = "";  // the last plan: retrace | walk | home
		uint32_t capBoost = 0;  // bonus capacity granted for the bundle + payment, taken back at the end
		uint32_t offerTries = 0;
		bool heldLine = false;
		bool arrived = false;  // in range: the arrival pause runs, then the window opens
		bool arrivedLogged = false;
		std::string outcome;  // the session's end reason (done, scammer, declined, ...)
		std::string forced;  // test hook name, "" for a routed deal
		// #473: the walk as it stood at the end of the last tick (snapFrom + the steps still queued), so a
		// move of several tiles between two ticks is bridged along the path the bot was given.
		Position snapFrom;
		std::vector<Direction> snapDirs;
		Position apLastPos;  // #473: approach progress (the fc-stall give-up)
		int64_t apLastMoveMs = 0;
		uint32_t fcResets = 0;
		uint32_t trailBridges = 0;  // multi-tile moves bridged in the trail
		bool awake = false;  // #473: accepted awake (no wake step)
	};
	std::unordered_map<uint32_t, Delivery> s_deliveries;  // bot guid
	// #473 test hook `trade fcstale <bot>;approach;N`: inject fc=VERIFYING on that many approach ticks
	std::unordered_map<uint32_t, uint32_t> s_fcStaleArm;  // bot guid -> ticks left

	// #450: the advertising catalog resolved to item ids (rebuilt on first use after every load)
	std::unordered_map<uint16_t, uint8_t> s_catalog;
	bool s_catalogBuilt = false;
	// #461: catalog name / alias (lower case) -> the catalog's own item id. items.xml gives several ids
	// one name (stealth ring 3049 in the bag, 3086 worn; soft boots 6529/3549), and the generic
	// getItemIdByName returns any of them. Player-typed names are resolved here FIRST.
	std::unordered_map<std::string, uint16_t> s_catalogNames;

	struct DeliveryCounters {
		uint64_t started = 0;
		uint64_t wakeFailed = 0;
		uint64_t arrived = 0;
		uint64_t done = 0;
		uint64_t scammer = 0;
		uint64_t failed = 0;  // ended without a completed trade (any other reason)
		uint64_t loggedOut = 0;
		uint64_t released = 0;  // left awake under the normal AI (combat, leave timeout, seen landing)
		// #463 leave walk: plans by route, walks dropped because a step ahead is a teleport / floor
		// change / step-in MoveEvent cell, and position jumps seen while LEAVING (acceptance: 0)
		uint64_t leaveRetrace = 0;
		uint64_t leaveWalk = 0;
		uint64_t leaveHome = 0;
		uint64_t leaveHazard = 0;
		uint64_t leaveJump = 0;
		// #473
		uint64_t fcReset = 0;  // stale / handed-off floor-change states reset (wake + approach)
		uint64_t fcStuck = 0;  // approaches given up early: fc kept coming back, no step
		uint64_t holdWake = 0;  // proximity wakes refused for a bot holding a router quote
		uint64_t awakeAccept = 0;  // deliveries started from an awake idle bot (no wake step)
		uint64_t trailBridge = 0;  // approach moves of 2+ tiles between ticks bridged in the trail
		uint64_t trailBreak = 0;  // trails given up (floor change, off-path gap, too long)
		uint64_t leaveBridge = 0;  // leave moves of 3+ tiles that were steps of the issued walk (no jump)
	} s_delCnt;

	const char* deliveryPhaseName(DeliveryPhase p) {
		switch (p) {
			case DeliveryPhase::APPROACH:
				return "approach";
			case DeliveryPhase::TRADING:
				return "trading";
			default:
				return "leaving";
		}
	}

	int32_t pairLimit() {
		return static_cast<int32_t>(std::max<int64_t>(0, g_configManager().getNumber(BOT_TRADE_PAIR_LIMIT)));
	}

	bool pairAtLimit(uint32_t botGuid, uint32_t playerGuid) {
		const int32_t lim = pairLimit();
		if (lim <= 0) {
			return false;
		}
		const auto it = s_pairTrades.find(pairKey(botGuid, playerGuid));
		return it != s_pairTrades.end() && static_cast<int32_t>(it->second) >= lim;
	}

	// What a player put up for a wts delivery: the agreed item (any stack layout, containers as
	// wrappers), and anything else that would make it the wrong offer.
	struct GoodsCheck {
		int64_t count = 0;
		int64_t coins = 0;
		uint32_t other = 0;
		bool blocked = false;
		std::string otherName;
	};

	GoodsCheck checkGoods(const std::shared_ptr<Item> &offer, uint16_t itemId) {
		GoodsCheck g;
		for (const auto &i : offerTree(offer)) {
			if (i->isStoreItem() || i->hasOwner()) {
				g.blocked = true;
			}
			if (const uint32_t worth = i->getWorth(); worth > 0) {
				g.coins += worth;
				continue;
			}
			if (i->getID() == itemId) {
				g.count += Item::countByType(i, -1);
				continue;
			}
			if (i->getContainer()) {
				continue;  // a wrapper rides along
			}
			++g.other;
			if (g.otherName.empty()) {
				g.otherName = i->getName();
			}
		}
		return g;
	}

	// The stacks a bundle is made of: goods (stacks of 100, or one piece each) or the exact coin value.
	using StackPlan = std::vector<std::pair<uint16_t, uint16_t>>;

	StackPlan goodsPlan(uint16_t itemId, uint16_t count) {
		StackPlan p;
		if (Item::items[itemId].stackable) {
			for (uint32_t left = count; left > 0;) {
				const auto n = static_cast<uint16_t>(std::min<uint32_t>(100, left));
				p.emplace_back(itemId, n);
				left -= n;
			}
		} else {
			for (uint16_t i = 0; i < count; ++i) {
				p.emplace_back(itemId, 0);  // 0: default charges / subtype
			}
		}
		return p;
	}

	StackPlan coinPlan(int64_t gp) {
		StackPlan p;
		auto push = [&p](uint16_t id, int64_t n) {
			while (n > 0) {
				const auto k = static_cast<uint16_t>(std::min<int64_t>(100, n));
				p.emplace_back(id, k);
				n -= k;
			}
		};
		push(ITEM_CRYSTAL_COIN, gp / 10000);
		push(ITEM_PLATINUM_COIN, (gp % 10000) / 100);
		push(ITEM_GOLD_COIN, gp % 100);
		return p;
	}

	int64_t bundleWorth(const std::shared_ptr<Item> &bundle) {
		int64_t w = 0;
		for (const auto &i : offerTree(bundle)) {
			w += i->getWorth();
		}
		return w;
	}

	int32_t cheb2(const Position &a, const Position &b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)), std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	}

	// #463: one step of a leave walk, from -> to (adjacent, same floor). The server's own walk test for
	// this bot (Map::canWalkTo: walls, immovable blockers such as the Thais temple coal basins, houses
	// it is not invited to, creatures outside a PZ), and never a tile that takes it somewhere else:
	// a floor change or teleport tile, a height step that changes the floor, a step-in MoveEvent cell
	// (scripted teleports carry no TILESTATE_TELEPORT), or a magic field.
	bool leaveStepSafe(const std::shared_ptr<Player> &bp, const Position &from, const Position &to) {
		const auto tile = g_game().map.getTile(to);
		if (!tile || !tile->getGround() || tile->hasFlag(TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT | TILESTATE_MAGICFIELD)) {
			return false;
		}
		if (wouldChangeZ(from, to) || botIsStepTriggerCell(to)) {
			return false;
		}
		return g_game().map.canWalkTo(bp, to) != nullptr;
	}

	// #473: the tiles between `from` and `to` (both exclusive) when `to` lies on the walk `dirs` queued at
	// `from` (Creature::listWalkDir: the next step is at the back). false = `to` is not on that walk.
	bool bridgeAlongWalk(const Position &from, const std::vector<Direction> &dirs, const Position &to, std::vector<Position> &out) {
		out.clear();
		Position p = from;
		for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
			p = botnav::walkStep(*it, p);
			if (p == to) {
				return true;
			}
			if (p.z != from.z) {
				break;
			}
			out.push_back(p);
		}
		out.clear();
		return false;
	}

	// #473: no walk snapshot to replay (it was replaced in between): a straight / diagonal line of safe
	// steps from `from` to `to`, the way a fast bot crosses open ground. false = some step is not safe.
	bool bridgeStraight(const std::shared_ptr<Player> &bp, const Position &from, const Position &to, std::vector<Position> &out) {
		out.clear();
		Position p = from;
		for (int32_t n = 0; n <= kDeliveryTrailBridgeMax; ++n) {
			const int32_t dx = (to.x > p.x) - (to.x < p.x);
			const int32_t dy = (to.y > p.y) - (to.y < p.y);
			const Position np(static_cast<uint16_t>(p.x + dx), static_cast<uint16_t>(p.y + dy), p.z);
			if (np == to) {
				return true;
			}
			if (!leaveStepSafe(bp, p, np)) {
				break;
			}
			out.push_back(np);
			p = np;
		}
		out.clear();
		return false;
	}

	// #463: the approach breadcrumb. Every step adjacent to the one before; a loop is cut back to where
	// it closed. #473: a move of several tiles between two ticks (a fast bot: 9 tiles in 1180 ms) is
	// bridged along the walk the bot was given (the tick's snapshot), else by a straight line of safe
	// steps; a floor change, an off-path gap or too long a walk gives the retrace up (`trail-break`).
	void noteDeliveryTrail(Delivery &d, const std::shared_ptr<Player> &bp, const Position &cur, const std::string &botName) {
		if (d.trailBroken) {
			return;
		}
		if (d.trail.empty()) {
			d.trail.push_back(cur);
			return;
		}
		const Position last = d.trail.back();
		if (last == cur) {
			return;
		}
		const int32_t gap = last.z == cur.z ? cheb2(last, cur) : -1;
		auto broken = [&](const char* why) {
			++s_delCnt.trailBreak;
			g_logger().info("[TRADE_DELIVERY] trail-break bot='{}' player='{}' why={} from=({},{},{}) to=({},{},{}) gap={} kept={} bridges={}", botName,
				d.playerName, why, last.x, last.y, last.z, cur.x, cur.y, cur.z, gap, d.trail.size(), d.trailBridges);
			d.trailBroken = true;
			d.trail.clear();
		};
		if (gap < 0) {
			broken("z");
			return;
		}
		if (const auto loop = std::find(d.trail.begin(), d.trail.end(), cur); loop != d.trail.end()) {
			d.trail.erase(loop + 1, d.trail.end());
			return;
		}
		if (gap >= 2) {
			std::vector<Position> mid;
			bool ok = d.snapFrom == last && bridgeAlongWalk(last, d.snapDirs, cur, mid);
			if (!ok && gap <= kDeliveryTrailBridgeMax) {
				ok = bridgeStraight(bp, last, cur, mid);
			}
			// #463's one-tile gap: any safe common neighbour
			for (int32_t dx = -1; !ok && gap == 2 && dx <= 1; ++dx) {
				for (int32_t dy = -1; !ok && dy <= 1; ++dy) {
					const Position m(static_cast<uint16_t>(last.x + dx), static_cast<uint16_t>(last.y + dy), last.z);
					if (m != last && cheb2(m, cur) == 1 && leaveStepSafe(bp, cur, m) && leaveStepSafe(bp, m, last)) {
						mid.assign(1, m);
						ok = true;
					}
				}
			}
			if (!ok) {
				broken("gap");
				return;
			}
			for (const Position &m : mid) {
				if (const auto loop = std::find(d.trail.begin(), d.trail.end(), m); loop != d.trail.end()) {
					d.trail.erase(loop + 1, d.trail.end());
				} else {
					d.trail.push_back(m);
				}
			}
			++d.trailBridges;
			++s_delCnt.trailBridge;
		}
		if (d.trail.size() >= kDeliveryTrailMax) {
			broken("long");
			return;
		}
		d.trail.push_back(cur);
	}
	std::vector<RouterPending> s_routerPending;
	std::unordered_map<uint64_t, int64_t> s_routerCooldown;  // (player guid, mode, item) -> until

	struct RouterRate {
		int64_t lastMs = 0;
		int64_t hourStartMs = 0;
		int32_t n = 0;
	};
	std::unordered_map<uint32_t, RouterRate> s_routerRate;  // player guid
	int64_t s_routerLastNoneLogMs = 0;

	uint64_t routerKey(uint32_t playerGuid, uint8_t mode, uint16_t itemId) {
		return (static_cast<uint64_t>(playerGuid) << 24) | (static_cast<uint64_t>(mode) << 16) | itemId;
	}

	// lower case, letters/digits only, split on the rest. A contraction stays ONE word: the
	// apostrophe (also ` and the Latin-1 / cp1252 accents a client may send) is dropped, so
	// "I'm" -> "im", "don't" -> "dont", "I'll" -> "ill".
	std::vector<std::string> talkTokens(const std::string &text) {
		std::vector<std::string> out;
		std::string cur;
		for (const char ch : text) {
			const auto c = static_cast<unsigned char>(ch);
			if (c == '\'' || c == '`' || c == 0x92 || c == 0xB4) {
				continue;
			}
			if (std::isalnum(c)) {
				cur += static_cast<char>(std::tolower(c));
			} else if (!cur.empty()) {
				out.push_back(std::move(cur));
				cur.clear();
			}
		}
		if (!cur.empty()) {
			out.push_back(std::move(cur));
		}
		return out;
	}

	// first token index where any phrase matches whole words, or npos
	size_t findPhrase(const std::vector<std::string> &toks, const std::vector<Phrase> &phrases, size_t from = 0, size_t *len = nullptr) {
		size_t best = std::string::npos;
		size_t bestLen = 0;
		for (const auto &p : phrases) {
			if (p.empty() || p.size() > toks.size()) {
				continue;
			}
			for (size_t i = from; i + p.size() <= toks.size(); ++i) {
				if (std::equal(p.begin(), p.end(), toks.begin() + static_cast<std::ptrdiff_t>(i))) {
					if (i < best || (i == best && p.size() > bestLen)) {
						best = i;
						bestLen = p.size();
					}
					break;
				}
			}
		}
		if (len) {
			*len = bestLen;
		}
		return best;
	}

	bool hasPhrase(const std::vector<std::string> &toks, const std::vector<Phrase> &phrases) {
		return findPhrase(toks, phrases) != std::string::npos;
	}

	bool isAllDigits(const std::string &t) {
		return !t.empty() && std::ranges::all_of(t, [](char c) { return c >= '0' && c <= '9'; });
	}

	// A price word right after a number makes it a price, not a count ("5 k", "200 gp each").
	bool isPriceWord(const std::string &t) {
		return t == "k" || t == "kk" || t == "gp" || t == "gold" || t == "cc" || t == "plat" || t == "each" || t == "ea" || t == "gps";
	}

	// Count tokens: "2", "2x", "x2", "two". "5k" / "200gp" / "2 gp" are prices and never counts.
	int32_t tokenCount(const std::vector<std::string> &toks, size_t i) {
		const std::string &t = toks[i];
		const bool nextIsPrice = i + 1 < toks.size() && isPriceWord(toks[i + 1]);
		std::string digits;
		if (isAllDigits(t)) {
			digits = t;
		} else if (t.size() >= 2 && t.back() == 'x' && isAllDigits(t.substr(0, t.size() - 1))) {
			digits = t.substr(0, t.size() - 1);
		} else if (t.size() >= 2 && t.front() == 'x' && isAllDigits(t.substr(1))) {
			digits = t.substr(1);
		} else if (const auto it = s_talk.numbers.find(t); it != s_talk.numbers.end()) {
			return nextIsPrice ? 0 : it->second;
		}
		if (digits.empty() || digits.size() > 5 || nextIsPrice) {
			return 0;
		}
		return std::atoi(digits.c_str());
	}

	// One name form: the advertising catalog's own id first (#461), then the generic items.xml lookup.
	uint16_t itemIdForForm(const std::string &form) {
		if (const auto c = s_catalogNames.find(form); c != s_catalogNames.end()) {
			return c->second;
		}
		return Item::items.getItemIdByName(form);
	}

	uint16_t itemIdForName(const std::string &phrase) {
		if (const auto c = s_catalogNames.find(phrase); c != s_catalogNames.end()) {
			return c->second;
		}
		if (const auto a = s_talk.aliases.find(phrase); a != s_talk.aliases.end()) {
			return a->second;
		}
		if (const uint16_t id = itemIdForForm(phrase); id != 0) {
			return id;
		}
		// de-pluralise the last word: potions -> potion, boxes -> box
		if (phrase.size() > 3 && phrase.back() == 's') {
			if (const uint16_t id = itemIdForForm(phrase.substr(0, phrase.size() - 1)); id != 0) {
				return id;
			}
			if (phrase.size() > 4 && phrase[phrase.size() - 2] == 'e') {
				if (const uint16_t id = itemIdForForm(phrase.substr(0, phrase.size() - 2)); id != 0) {
					return id;
				}
			}
		}
		return 0;
	}

	// #461: the id a catalog name means when items.xml gives that name several ids. Ranked: has a
	// trade reference (bot_market_item_prices / NPC price: an unpriced id can never be routed), not the
	// worn/active form (transformDeEquipTo set: 3086 stealth ring, 3549 soft boots), does not decay on
	// its own, reference closest to the catalog's advertised price band, then the lowest id. 0 = the
	// name is no items.xml name at all (the caller falls back to aliases / plurals).
	uint16_t catalogIdForName(const std::string &lname, int64_t priceMin, int64_t priceMax, size_t &candidates) {
		const auto [b, e] = Item::items.nameToItems.equal_range(lname);
		candidates = 0;
		uint16_t best = 0;
		int32_t bestScore = -1;
		double bestDist = 0;
		const double mid = std::max<double>(1.0, (static_cast<double>(priceMin) + static_cast<double>(std::max(priceMin, priceMax))) / 2.0);
		for (auto it = b; it != e; ++it) {
			const uint16_t id = it->second;
			const ItemType &t = Item::items[id];
			if (t.id != id) {
				continue;
			}
			++candidates;
			const auto ref = tradeRefFor(id);
			const int32_t score = (ref ? 8 : 0) + (t.transformDeEquipTo == 0 ? 4 : 0) + (t.decayTime == 0 ? 2 : 0);
			const double dist = ref && ref->ref > 0 ? std::abs(std::log(static_cast<double>(ref->ref) / mid)) : 1e9;
			if (score > bestScore || (score == bestScore && (dist < bestDist || (dist == bestDist && id < best)))) {
				best = id;
				bestScore = score;
				bestDist = dist;
			}
		}
		return best;
	}

	bool isTalkKeyword(const std::string &t) {
		const std::vector<std::string> one { t };
		for (const auto* set : { &s_talk.yes, &s_talk.no, &s_talk.cancel, &s_talk.all, &s_talk.price, &s_talk.stock, &s_talk.where, &s_talk.routerBuy, &s_talk.routerSell }) {
			for (const auto &p : *set) {
				if (p == one) {
					return true;
				}
			}
		}
		return false;
	}

	// The longest item name in toks[from, to): aliases, items.xml names, simple plurals. A one-word
	// match must not be a stop/keyword (an alias always counts). Returns 0 or the id + its span.
	uint16_t findItem(const std::vector<std::string> &toks, size_t from, size_t to, size_t &at, size_t &len) {
		to = std::min(to, toks.size());
		for (size_t n = std::min<size_t>(5, to > from ? to - from : 0); n >= 1; --n) {
			for (size_t i = from; i + n <= to; ++i) {
				if (s_talk.stop.contains(toks[i]) && !s_talk.aliases.contains(toks[i])) {
					continue;
				}
				if (s_talk.stop.contains(toks[i + n - 1]) && !(n == 1 && s_talk.aliases.contains(toks[i]))) {
					continue;
				}
				std::string phrase = toks[i];
				for (size_t k = 1; k < n; ++k) {
					phrase += ' ';
					phrase += toks[i + k];
				}
				if (n == 1 && !s_talk.aliases.contains(phrase) && (phrase.size() < 3 || isAllDigits(phrase) || isTalkKeyword(phrase) || s_talk.numbers.contains(phrase))) {
					continue;
				}
				if (const uint16_t id = itemIdForName(phrase); id != 0) {
					at = i;
					len = n;
					return id;
				}
			}
		}
		return 0;
	}

	struct TalkIntent {
		bool yes = false;
		bool no = false;
		bool cancel = false;
		bool all = false;
		bool price = false;
		bool stock = false;
		bool where = false;
		uint16_t itemId = 0;
		int32_t count = 0;
		int32_t number = 0;    // #441: the first number in the line, a count or not ("level 50" -> 50, count 0)
		size_t words = 0;
		bool chatter = false;  // "im level 50", "i have 100 hp": talk about the player, not an order
		bool request = false;  // an order: an item, "all", or a count alone / with a count word
	};

	TalkIntent parseTalk(const std::string &text) {
		TalkIntent in;
		const auto toks = talkTokens(text);
		in.words = toks.size();
		if (toks.empty()) {
			return in;
		}
		size_t at = 0, len = 0;
		in.itemId = findItem(toks, 0, toks.size(), at, len);
		for (size_t i = 0; i < toks.size(); ++i) {
			if (in.itemId != 0 && i >= at && i < at + len) {
				continue;
			}
			if (i > 0 && s_talk.notCountAfter.contains(toks[i - 1])) {
				if (in.number == 0) {
					in.number = tokenCount(toks, i);  // #441: still a number (the chatter log names it), never a count
				}
				continue;  // "level 50", "ml 80"
			}
			if (const int32_t c = tokenCount(toks, i); c > 0) {
				in.count = c;
				if (in.number == 0) {
					in.number = c;
				}
				break;
			}
		}
		in.all = hasPhrase(toks, s_talk.all);
		in.price = hasPhrase(toks, s_talk.price);
		// a price question is as explicit as a count word ("how much for 5")
		const bool countWord = in.price || hasPhrase(toks, s_talk.countWords);
		in.chatter = !countWord && hasPhrase(toks, s_talk.chatter);
		in.request = !in.chatter && (in.itemId != 0 || in.all || (in.count > 0 && (toks.size() == 1 || countWord)));
		in.stock = hasPhrase(toks, s_talk.stock);
		in.where = hasPhrase(toks, s_talk.where);
		in.cancel = toks.size() <= 5 && hasPhrase(toks, s_talk.cancel);
		// yes/no only as a short answer ("ok", "yes pls"), never buried in a sentence
		if (toks.size() <= 4) {
			in.yes = hasPhrase(toks, s_talk.yes);
			in.no = hasPhrase(toks, s_talk.no);
			if (in.yes && in.no) {
				in.yes = in.no = false;
			}
		}
		return in;
	}

	struct RouterIntent {
		uint8_t mode = 0;  // 1 = player buys (wtb), 2 = player sells (wts)
		uint16_t itemId = 0;
		int32_t count = 0;
	};

	RouterIntent parseRouter(const std::string &text) {
		RouterIntent r;
		const auto toks = talkTokens(text);
		if (toks.empty()) {
			return r;
		}
		size_t lb = 0, ls = 0;
		const size_t b = findPhrase(toks, s_talk.routerBuy, 0, &lb);
		const size_t s = findPhrase(toks, s_talk.routerSell, 0, &ls);
		if (b == std::string::npos && s == std::string::npos) {
			return r;
		}
		const bool buyFirst = s == std::string::npos || (b != std::string::npos && b < s);
		r.mode = buyFirst ? 1 : 2;
		const size_t from = buyFirst ? b + lb : s + ls;
		// the clause ends at the other keyword ("wts sd wtb gmp")
		size_t to = std::min(toks.size(), from + 8);
		const size_t other = buyFirst ? s : b;
		if (other != std::string::npos && other > from) {
			to = std::min(to, other);
		}
		size_t at = 0, len = 0;
		r.itemId = findItem(toks, from, to, at, len);
		for (size_t i = from; i < to; ++i) {
			if (r.itemId != 0 && i >= at && i < at + len) {
				continue;
			}
			if (const int32_t c = tokenCount(toks, i); c > 0) {
				r.count = c;
				break;
			}
		}
		return r;
	}

	using TalkVars = std::initializer_list<std::pair<std::string_view, std::string>>;

	std::string talkLine(const char* key, TalkVars vars = {}) {
		const auto it = s_talk.lines.find(key);
		if (it == s_talk.lines.end() || it->second.empty()) {
			return {};
		}
		std::string out = it->second[uniform_random(0, static_cast<int32_t>(it->second.size()) - 1)];
		// %them agrees with %count: "Want it?" for 1, "Want them?" for more (round 13)
		std::string them = "them";
		for (const auto &[k, v] : vars) {
			if (k == "%count") {
				them = v == "1" ? "it" : "them";
			}
		}
		for (const auto &[k, v] : vars) {
			for (size_t p = out.find(k); p != std::string::npos; p = out.find(k, p + v.size())) {
				out.replace(p, k.size(), v);
			}
		}
		for (size_t p = out.find("%them"); p != std::string::npos; p = out.find("%them", p + them.size())) {
			out.replace(p, 5, them);
		}
		return out;
	}

	// The item's name for `count` pieces. items.xml rarely carries a plural, and ItemType's own
	// fallback appends an "s" to anything ("brass legss"), so: an explicit plural wins; a name with
	// no article that ends in "s" is already plural ("brass legs", "worn soft boots"); "pair of X"
	// becomes "pairs of X"; else the plain English endings.
	std::string itemLabel(uint16_t itemId, int64_t count) {
		const ItemType &it = Item::items[itemId];
		if (count <= 1 || it.name.empty()) {
			return it.name;
		}
		if (!it.pluralName.empty()) {
			return it.pluralName;
		}
		const std::string &n = it.name;
		if (it.article.empty() && n.back() == 's') {
			return n;  // "brass legs", "worn soft boots": no article and already plural
		}
		if (n.rfind("pair of ", 0) == 0) {
			return "pairs of " + n.substr(8);
		}
		const auto endsWith = [&n](std::string_view e) { return n.size() >= e.size() && n.compare(n.size() - e.size(), e.size(), e) == 0; };
		if (endsWith("s") || endsWith("x") || endsWith("z") || endsWith("ch") || endsWith("sh")) {
			return n + "es";
		}
		if (n.size() >= 2 && n.back() == 'y' && std::string_view("aeiou").find(n[n.size() - 2]) == std::string_view::npos) {
			return n.substr(0, n.size() - 1) + "ies";
		}
		return n + "s";
	}

	std::vector<Phrase> phraseList(const nlohmann::json &arr) {
		std::vector<Phrase> out;
		if (!arr.is_array()) {
			return out;
		}
		for (const auto &p : arr) {
			if (p.is_string()) {
				auto toks = talkTokens(p.get<std::string>());
				if (!toks.empty()) {
					out.push_back(std::move(toks));
				}
			}
		}
		return out;
	}

	void loadTradeTalk() {
		s_talk = TradeTalk {};
		const std::string path = "data/bot_chat/trade_talk.json";
		std::ifstream file(path);
		if (!file.is_open()) {
			g_logger().warn("[BOT_TRADE] {} not found: chat negotiation and the wts/wtb router are off", path);
			return;
		}
		nlohmann::json doc;
		try {
			file >> doc;
		} catch (const nlohmann::json::exception &e) {
			g_logger().error("[BOT_TRADE] {} does not parse ({}): chat negotiation and the router are off", path, e.what());
			return;
		}
		if (doc.contains("words") && doc["words"].is_object()) {
			const auto &w = doc["words"];
			auto list = [&w](const char* k) { return w.contains(k) ? phraseList(w[k]) : std::vector<Phrase> {}; };
			s_talk.yes = list("yes");
			s_talk.no = list("no");
			s_talk.cancel = list("cancel");
			s_talk.all = list("all");
			s_talk.price = list("price");
			s_talk.stock = list("stock");
			s_talk.where = list("where");
			s_talk.routerBuy = list("router_buy");
			s_talk.routerSell = list("router_sell");
			s_talk.chatter = list("chatter");
			s_talk.countWords = list("count_words");
			for (const auto &p : list("not_count_after")) {
				if (p.size() == 1) {
					s_talk.notCountAfter.insert(p.front());
				}
			}
			for (const auto &p : list("stop")) {
				if (p.size() == 1) {
					s_talk.stop.insert(p.front());
				}
			}
		}
		if (doc.contains("numbers") && doc["numbers"].is_object()) {
			for (auto it = doc["numbers"].begin(); it != doc["numbers"].end(); ++it) {
				if (it.value().is_number_integer()) {
					s_talk.numbers[it.key()] = it.value().get<int32_t>();
				}
			}
		}
		size_t badAliases = 0;
		if (doc.contains("aliases") && doc["aliases"].is_object()) {
			// a value is an item name, or an item id (a number) where items.xml gives two ids one
			// name ("pair of soft boots" is 6529 in the bag and 3549 while worn)
			for (auto it = doc["aliases"].begin(); it != doc["aliases"].end(); ++it) {
				uint16_t id = 0;
				std::string target;
				if (it.value().is_number_integer()) {
					const auto raw = it.value().get<int64_t>();
					target = std::to_string(raw);
					if (raw > 0 && raw <= 0xFFFF) {
						const ItemType &t = Item::items[static_cast<uint16_t>(raw)];
						if (t.id == raw && !t.name.empty()) {
							id = t.id;
						}
					}
				} else if (it.value().is_string()) {
					target = asLowerCaseString(it.value().get<std::string>());
					id = Item::items.getItemIdByName(target);
				}
				if (id == 0) {
					++badAliases;
					g_logger().warn("[BOT_TRADE] trade_talk alias '{}' -> '{}': no such item, skipped", it.key(), target);
					continue;
				}
				s_talk.aliases[asLowerCaseString(it.key())] = id;
			}
		}
		if (doc.contains("lines") && doc["lines"].is_object()) {
			for (auto it = doc["lines"].begin(); it != doc["lines"].end(); ++it) {
				if (!it.value().is_array()) {
					continue;
				}
				auto &v = s_talk.lines[it.key()];
				for (const auto &l : it.value()) {
					if (l.is_string() && !l.get<std::string>().empty()) {
						v.push_back(l.get<std::string>());
					}
				}
			}
		}
		// #450: the router listens to the Advertising channel only (hard rule, no list in the file).
		s_talk.loaded = true;
		g_logger().info("[BOT_TRADE] talk loaded lines={} aliases={} (bad {}) router_channel=advertising chat={} router={} scamcall={} router_cooldown={}s hold={}s pair_limit={}",
			s_talk.lines.size(), s_talk.aliases.size(), badAliases, s_tradeChatOn ? "on" : "off",
			s_routerOn ? "on" : "off", s_scamCallOn ? "on" : "off", s_routerCooldownMs / 1000, s_routerHoldMs / 1000, pairLimit());
	}

	// What the bot holds of one item: the stacks of sellable stock (slice-1 rules) in its backpack.
	struct StockInfo {
		int64_t total = 0;
		uint16_t largest = 0;
		bool stackable = false;
		std::shared_ptr<Item> exact;  // a stack of exactly `want`
		std::shared_ptr<Item> best;  // the smallest stack >= want (or the largest when want = 0)
	};

	StockInfo stockOf(const std::shared_ptr<Player> &bp, uint16_t itemId, uint16_t want) {
		StockInfo st;
		const auto bag = bp ? bp->getInventoryItem(CONST_SLOT_BACKPACK) : nullptr;
		const auto c = bag ? bag->getContainer() : nullptr;
		if (!c || itemId == 0) {
			return st;
		}
		for (const auto &i : c->getItems(true)) {
			if (i->getID() != itemId || !sellableStock(i)) {
				continue;
			}
			const auto n = static_cast<uint16_t>(std::max<int32_t>(1, i->getItemCount()));
			st.total += n;
			st.stackable = i->isStackable();
			st.largest = std::max(st.largest, n);
			if (want > 0 && n == want && !st.exact) {
				st.exact = i;
			}
			if (want == 0) {
				if (!st.best || n > st.best->getItemCount()) {
					st.best = i;
				}
			} else if (n >= want && (!st.best || n < st.best->getItemCount())) {
				st.best = i;
			}
		}
		return st;
	}

	// The most of one item the bot can put in ONE window: a single stack (max 100) or one item.
	uint16_t maxPerWindow(const StockInfo &st) {
		return st.stackable ? std::min<uint16_t>(st.largest, 100) : (st.total > 0 ? 1 : 0);
	}

	// A stack of exactly `count` in the backpack: an exact stack, or `count` split off a bigger one.
	// The split removes first and adds second (capacity is freed before it is asked), and on a
	// failed add the same object goes back (merging into the source stack), so it never creates or
	// loses an item. Bot inventories are seeded and temporary (#426), the split stack just stays.
	const char* prepareStack(const std::shared_ptr<Player> &bp, uint16_t itemId, uint16_t count, std::shared_ptr<Item> &out, bool &split) {
		split = false;
		const StockInfo st = stockOf(bp, itemId, std::max<uint16_t>(1, count));
		if (st.exact) {
			out = st.exact;
			return nullptr;
		}
		if (!st.best) {
			return "no_stock";
		}
		if (!st.best->isStackable() || st.best->getItemCount() <= count) {
			out = st.best;
			return nullptr;
		}
		const auto parent = st.best->getParent();
		const auto container = parent ? parent->getContainer() : nullptr;
		if (!container) {
			return "split_failed";
		}
		auto fresh = Item::CreateItem(itemId, count);
		if (!fresh) {
			return "split_failed";
		}
		if (g_game().internalRemoveItem(st.best, count) != RETURNVALUE_NOERROR) {
			return "split_failed";
		}
		if (g_game().internalAddItem(container, fresh, INDEX_WHEREEVER, FLAG_IGNOREAUTOSTACK) != RETURNVALUE_NOERROR) {
			if (g_game().internalAddItem(container, fresh, INDEX_WHEREEVER, 0) != RETURNVALUE_NOERROR) {
				g_logger().error("[BOT_TRADE] split restore failed bot='{}' item={} count={}", bp->getName(), itemId, count);
			}
			return "split_no_room";
		}
		if (fresh->isRemoved() || fresh->getHoldingPlayer() != bp || fresh->getItemCount() != count) {
			return "split_merged";
		}
		out = fresh;
		split = true;
		return nullptr;
	}

	// Unused payment coins back to the bank: only the exact stack minted for this trade, only while
	// the bot still holds it (slice 1; also run before a re-offer replaces a BUY with a SELL).
	void refundMinted(TradeSession &s, const std::shared_ptr<Player> &bp) {
		if (s.botItemMinted && s.botItem && bp && !s.botItem->isRemoved() && s.botItem->getHoldingPlayer() == bp) {
			const int64_t worth = s.botItem->getWorth();
			if (g_game().internalRemoveItem(s.botItem) == RETURNVALUE_NOERROR) {
				bp->setBankBalance(bp->getBankBalance() + static_cast<uint64_t>(worth));
			}
		}
		s.botItemMinted = false;
	}

	// The window closes and the bot re-opens it as the initiator with exactly this deal.
	void beginReoffer(TradeSession &s, const std::shared_ptr<Player> &bp, uint16_t itemId, uint16_t count, int64_t priceGp, int64_t nowMs) {
		if (bp->getTradeState() != TRADE_NONE && bp->getTradeState() != TRADE_TRANSFER) {
			g_game().internalCloseTrade(bp);
		}
		refundMinted(s, bp);
		s.mode = TradeMode::SELL;
		s.wantItemId = itemId;
		s.wantCount = count;
		s.priceGp = priceGp;
		s.pricePct = count > 0 ? pctOfRef(itemId, priceGp / count) : 0;
		s.botItem = nullptr;
		s.partnerItem = nullptr;
		s.partnerSig = 0;
		s.botSig = 0;
		s.partnerValue = 0;
		s.acceptAtMs = 0;
		s.proposal = {};
		s.phase = TradePhase::REOFFER;
		s.phaseSinceMs = nowMs;
		s.startedMs = nowMs;
		s.actAtMs = nowMs + uniform_random(kReofferMinMs, kReofferMaxMs);
		++s.reoffers;
		++s_negCnt.reoffers;
	}

	// Answer in the channel the player used: a PM gets a PM, a local line a local line.
	void tradeSay(const std::shared_ptr<Player> &bp, const std::shared_ptr<Player> &partner, bool viaPm, const std::string &line) {
		if (line.empty() || !bp) {
			return;
		}
		if (viaPm && partner) {
			partner->sendPrivateMessage(bp, TALKTYPE_PRIVATE_FROM, line);
		} else {
			botSay(bp, line);
		}
	}

	// "Line for the log": the player's words, quotes and newlines out, max 60 chars.
	std::string heardForLog(const std::string &text) {
		std::string out;
		for (const char c : text) {
			if (out.size() >= 60) {
				out += "..";
				break;
			}
			out += (c == '\'' || c == '\n' || c == '\r') ? ' ' : c;
		}
		return out;
	}

	// Owner (#68): after three wrong offers the bot calls the player a scammer and warns the
	// advertising channel (where bots already advertise; `/cavebot trade scamcall off` keeps it
	// local). #450: that is all -- no refusal, no ban list.
	//
	// #460: the warning used to go through Chat::talkToChannel, which failed for most bots for two
	// reasons, both in its path: (1) ChatChannel::talk refuses a speaker that is not a channel user,
	// and only the chattiest ~25% of bots join Advertising at registration (bot_engine.cpp,
	// chattyness() >= 12); (2) for those that did, data/chatchannels/scripts/advertising.lua onSpeak
	// refuses a second line within 120 s (CONDITION_CHANNELMUTEDTICKS) -- which a bot that just
	// advertised has -- and lower-level free accounts outright. The warning is not an offer, so it
	// skips the onSpeak gate and posts with ChatChannel::talk directly, joining the channel for that
	// one line when the bot is not a member (and leaving again, so the fan-out cost stays as is).
	void callScammer(const std::shared_ptr<Player> &bp, const std::string &playerName) {
		++s_negCnt.scammers;
		bool posted = false;
		bool joined = false;
		bool muted = false;
		const char* why = "";
		if (!s_scamCallOn) {
			why = "scamcall_off";
		} else if (!bp) {
			why = "no_bot";
		} else {
			const std::string adv = talkLine("scammer_adv", { { "%player", playerName } });
			muted = bp->getCondition(CONDITION_CHANNELMUTEDTICKS, CONDITIONID_DEFAULT, kAdvertisingChannel) != nullptr;
			const auto channel = adv.empty() ? nullptr : g_chat().getChannel(bp, kAdvertisingChannel);
			if (adv.empty()) {
				why = "no_line";
			} else if (!channel) {
				why = "no_channel";  // the channel's canJoin refused the bot (no vocation)
			} else {
				if (!channel->hasUser(bp)) {
					joined = channel->addUser(bp);
				}
				if (!channel->hasUser(bp)) {
					why = "join_failed";
				} else {
					posted = channel->talk(bp, TALKTYPE_CHANNEL_Y, adv);
					if (!posted) {
						why = "talk_failed";
					}
				}
				if (joined) {
					channel->removeUser(bp);
				}
			}
		}
		g_logger().info("[BOT_TRADE] scammer bot='{}' player='{}' strikes={} adv={} via={} muted={}{}{} ban=none", bp ? bp->getName() : std::string("?"),
			playerName, kScamStrikes, posted ? 1 : 0, posted ? (joined ? "joined" : "member") : "-", muted ? 1 : 0, posted ? "" : " why=", why);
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
	size_t shopCapped = 0;
	for (const auto &[id, ref] : s_tradeRef) {
		TradeRef r = ref;
		shopCapped += capToShopPrice(id, r) ? 1 : 0;
	}
	g_logger().info("[BOT_TRADE] prices loaded refs={} shop_capped={} (bot_market_item_prices; others fall back to NPC prices; stackables a shop sells are capped at the shop price) band buy<={}% sell>={}% of ref",
		s_tradeRef.size(), shopCapped, bandBuyCeilPct(), bandSellFloorPct());
	// #71/#72: config.lua defaults (the /cavebot trade switches override them until the next load)
	s_tradeChatOn = g_configManager().getBoolean(BOT_TRADE_CHAT);
	s_routerOn = g_configManager().getBoolean(BOT_TRADE_ROUTER);
	s_scamCallOn = g_configManager().getBoolean(BOT_TRADE_SCAM_CALL);
	s_routerCooldownMs = std::max<int64_t>(5, g_configManager().getNumber(BOT_TRADE_ROUTER_COOLDOWN_SEC)) * 1000;
	s_routerHoldMs = std::clamp<int64_t>(g_configManager().getNumber(BOT_TRADE_ROUTER_HOLD_SEC), 0, 900) * 1000;
	loadTradeTalk();
	s_catalogBuilt = false;  // #450: re-resolved from phrases.json trade_items on first use
}

// ============================================================================
// Session driver
// ============================================================================

bool BotEngine::tradeHoldsBot(uint32_t guid) const {
	if (!s_tradeSessions.empty() && s_tradeSessions.contains(guid)) {
		return true;
	}
	// #450: a delivery owns the bot from the wake to the logout (tickTradeDelivery drives it)
	if (!s_deliveries.empty() && s_deliveries.contains(guid)) {
		return true;
	}
	// #72: a sleeping bot with a quoted deal waits for its customer's "yes"
	if (!s_routerHolds.empty()) {
		if (const auto it = s_routerHolds.find(guid); it != s_routerHolds.end()) {
			return OTSYS_TIME() < it->second.untilMs;
		}
	}
	return false;
}

void BotEngine::finishTradeSession(BotState &bot, const std::shared_ptr<Player> &bp, bool done, const char* why, const std::string &line) {
	auto it = s_tradeSessions.find(bot.guid);
	if (it == s_tradeSessions.end()) {
		return;
	}
	TradeSession s = std::move(it->second);
	s_tradeSessions.erase(it);

	if (bp) {
		tradeSay(bp, s.viaPm ? g_game().getPlayerByID(s.partnerId) : nullptr, s.viaPm, line);
		if (!done && bp->tradeState != TRADE_NONE && bp->tradeState != TRADE_TRANSFER) {
			g_game().internalCloseTrade(bp);
		}
		if (!done) {
			refundMinted(s, bp);
			// #450: the delivery's minted bundle is temporary: goods are destroyed, coins go back
			// to the bank (only while the bot still holds it; a moved bundle is the trade's result).
			if (s.delivery) {
				tradeDropBundle(bp, s.bundle, s.deliveryCoins, why);
			}
		}
	}
	if (done) {
		++s_tradeCnt.done;
		++s_pairTrades[pairKey(bot.guid, s.partnerGuid)];
	} else {
		++s_tradeCnt.cancelled;
		s_pairCooldownUntil[pairKey(bot.guid, s.partnerGuid)] = OTSYS_TIME() + kPairCooldownMs;
	}
	const std::string gave = !s.gaveDesc.empty() ? s.gaveDesc : (s.botItem ? describeItem(s.botItem) : "-");
	const std::string got = !s.gotDesc.empty() ? s.gotDesc : (s.partnerItem ? describeItem(s.partnerItem) : "-");
	// #71/#72: how the deal was reached (only when it was more than a plain slice-1 window)
	std::string neg;
	if (s.talkLines > 0 || s.reoffers > 0 || s.strikes > 0 || s.routed) {
		neg = fmt::format(" talk={} reoffers={} strikes={} routed={}", s.talkLines, s.reoffers, s.strikes, s.routed ? 1 : 0);
	}
	g_logger().info("[BOT_TRADE] bot='{}' player='{}' mode={} gave='{}' got='{}' value={} price_pct={} credit={} -> {}{}{}{}{}{}",
		bot.name, s.partnerName, modeName(s.mode), gave, got, s.priceGp, s.pricePct, s.creditPct,
		done ? "done" : "cancel", done ? "" : " why=", done ? "" : why, s.logTail.empty() ? "" : " ", s.logTail, neg);

	// #450: the delivery's trade is over, whatever the outcome: the bot walks off every screen.
	if (const auto d = s_deliveries.find(bot.guid); d != s_deliveries.end() && d->second.phase != DeliveryPhase::LEAVING) {
		Delivery &del = d->second;
		del.outcome = done ? "done" : why;
		if (done) {
			++s_delCnt.done;
		} else if (std::string_view(why) == "scammer") {
			++s_delCnt.scammer;
		} else {
			++s_delCnt.failed;
		}
		const int64_t nowMs = OTSYS_TIME();
		g_logger().info("[TRADE_DELIVERY] end bot='{}' player='{}' outcome={} strikes={} tradeMs={} totalMs={} -> leaving", bot.name, del.playerName,
			del.outcome, s.strikes, nowMs - del.phaseSinceMs, nowMs - del.startedMs);
		del.phase = DeliveryPhase::LEAVING;
		del.phaseSinceMs = nowMs;
		del.nextPlanMs = 0;
		if (bp) {
			tradeCapRestore(bp, del.capBoost);
		}
		del.capBoost = 0;
	}
}

// #450: a minted bundle that did not move in a completed trade. Coins: removal first, bank second.
void BotEngine::tradeDropBundle(const std::shared_ptr<Player> &bp, const std::shared_ptr<Item> &bundle, bool coins, const char* why) {
	if (!bp || !bundle || bundle->isRemoved() || bundle->getHoldingPlayer() != bp) {
		return;
	}
	const int64_t worth = bundleWorth(bundle);
	const std::string desc = describeItem(bundle);
	if (g_game().internalRemoveItem(bundle) != RETURNVALUE_NOERROR) {
		g_logger().error("[TRADE_DELIVERY] bundle removal failed bot='{}' bundle='{}'", bp->getName(), desc);
		return;
	}
	if (coins && worth > 0) {
		bp->setBankBalance(bp->getBankBalance() + static_cast<uint64_t>(worth));
	}
	g_logger().info("[TRADE_DELIVERY] bundle-drop bot='{}' bundle='{}' kind={} refunded={} why={}", bp->getName(), desc, coins ? "coins" : "goods",
		coins ? worth : 0, why ? why : "-");
}

void BotEngine::tradeCapRestore(const std::shared_ptr<Player> &bp, uint32_t boost) {
	if (bp && boost > 0) {
		bp->bonusCapacity -= std::min(bp->bonusCapacity, boost);
	}
}

void BotEngine::endTradeForBot(BotState &bot, const char* why) {
	if (!s_routerHolds.empty()) {
		s_routerHolds.erase(bot.guid);
	}
	if (s_tradeSessions.contains(bot.guid)) {
		finishTradeSession(bot, bot.getPlayer(), false, why, std::string());
	}
	// #450: a delivery taken out of the world by another path (explicit hibernate, deactivate)
	if (!s_deliveries.empty()) {
		if (const auto d = s_deliveries.find(bot.guid); d != s_deliveries.end()) {
			const auto bp = bot.getPlayer() ? bot.getPlayer() : getHibernatedBotPlayer(bot.guid);
			tradeCapRestore(bp, d->second.capBoost);
			++s_delCnt.released;
			g_logger().info("[TRADE_DELIVERY] release bot='{}' player='{}' phase={} why={}", bot.name, d->second.playerName,
				deliveryPhaseName(d->second.phase), why);
			s_deliveries.erase(d);
		}
	}
}

void BotEngine::tickTrade(BotState &bot) {
	const auto bp = bot.getPlayer();
	auto sit = s_tradeSessions.find(bot.guid);
	if (!bp || bp->isRemoved()) {
		if (sit != s_tradeSessions.end()) {
			finishTradeSession(bot, nullptr, false, "bot_gone", std::string());
		}
		if (!s_deliveries.empty() && s_deliveries.contains(bot.guid)) {
			endTradeForBot(bot, "bot_gone");
		}
		return;
	}
	if (sit == s_tradeSessions.end()) {
		// #450: a delivery walks, opens its window, then leaves (its open window is a session)
		if (!s_deliveries.empty() && s_deliveries.contains(bot.guid)) [[unlikely]] {
			tickTradeDelivery(bot, bp);
			return;
		}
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
	// #450: at most botTradePairLimit completed trades between one bot and one player
	if (pairAtLimit(bot.guid, partnerGuid)) {
		++s_negCnt.pairLimit;
		std::string line = talkLine("pair_limit");
		refuse("pair_limit", line.empty() ? std::string("We've done enough business for now.") : line);
		return;
	}
	// #450: a bot on its way to a delivery serves only that customer
	if (const auto d = s_deliveries.find(bot.guid); d != s_deliveries.end() && d->second.playerGuid != partnerGuid) {
		refuse("delivery_busy", "One customer at a time.");
		return;
	}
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
	s.firstStartedMs = nowMs;
	s.phaseSinceMs = nowMs;
	s.actAtMs = nowMs + uniform_random(kReactMinMs, kReactMaxMs);
	s.lastHealth = bp->getHealth();
	s.creditPct = creditPctFor(bot.guid, partnerGuid, nowMs);
	// #72: the customer this bot was holding for. A wtb ("I have 37 gmp") pre-selects that item and
	// count, so the coins the player puts up buy exactly what the PM quoted.
	if (const auto h = s_routerHolds.find(bot.guid); h != s_routerHolds.end() && h->second.playerGuid == partnerGuid) {
		s.routed = true;
		if (h->second.mode == 1) {
			s.wantItemId = h->second.itemId;
			s.wantCount = h->second.count;
		}
		++s_negCnt.routerTraded;
		g_logger().info("[TRADE_ROUTER] hold-end bot='{}' player='{}' why=traded held_for={}s", bot.name, s.partnerName,
			(nowMs - (h->second.untilMs - s_routerHoldMs)) / 1000);
		s_routerHolds.erase(h);
	}
	s_tradeSessions[bot.guid] = std::move(s);

	// Stand still for the trade (range 2 is checked by the stock accept as well).
	bp->listWalkDir.clear();
	bp->stopEventWalk();
	botSay(bp, "One moment please.");
}

void BotEngine::driveTradeSession(BotState &bot, const std::shared_ptr<Player> &bp) {
	auto &s = s_tradeSessions[bot.guid];
	const int64_t nowMs = OTSYS_TIME();

	const auto partner = g_game().getPlayerByID(s.partnerId);
	if (!partner || partner->isRemoved()) {
		finishTradeSession(bot, bp, false, "partner_gone", std::string());
		return;
	}
	if (nowMs - s.startedMs > kSessionTimeoutMs || (s.firstStartedMs > 0 && nowMs - s.firstStartedMs > kNegotiationCapMs)) {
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

	// ---- #71: window closed, the session waits for the player ----
	if (s.phase == TradePhase::TALK || s.phase == TradePhase::REOFFER) {
		// Someone else asked for a trade while this one is being negotiated: one customer at a time.
		if (bp->tradeState != TRADE_NONE && bp->tradePartner != partner) {
			g_game().internalCloseTrade(bp);
			botSay(bp, "One customer at a time.");
			return;
		}
		// The player opened a fresh window on the bot meanwhile: that is a player-initiated trade
		// again, and the offer step honours what was asked for (wantItemId/wantCount).
		// #450: a delivery re-offers its own bundle; the player's window is closed and the bot's
		// re-offer follows (the stock request would otherwise make it a player-initiated trade).
		if (s.delivery && bp->tradeState == TRADE_ACKNOWLEDGE && bp->tradePartner == partner) {
			g_game().internalCloseTrade(bp);
			s.actAtMs = nowMs + uniform_random(kReofferMinMs, kReofferMaxMs);
			s.phaseSinceMs = nowMs;
			return;
		}
		if (bp->tradeState == TRADE_ACKNOWLEDGE && bp->tradePartner == partner && partner->tradeItem) {
			s.partnerItem = partner->tradeItem;
			s.phase = TradePhase::PENDING;
			s.phaseSinceMs = nowMs;
			s.startedMs = nowMs;
			s.actAtMs = nowMs + uniform_random(kReactMinMs, kReactMaxMs);
			return;
		}
		if (s.phase == TradePhase::TALK) {
			if (nowMs - s.phaseSinceMs > kTalkPhaseTimeoutMs) {
				// copied out: finishTradeSession moves the session (and this string) away
				const std::string why = s.talkWhy.empty() ? std::string("talk_timeout") : s.talkWhy;
				finishTradeSession(bot, bp, false, why.c_str(), std::string());
			}
			return;
		}
		// REOFFER: re-open the window as the initiator with exactly the agreed stack.
		if (bp->tradeState != TRADE_NONE || partner->tradeState != TRADE_NONE) {
			if (nowMs - s.phaseSinceMs > kReofferStuckMs) {
				finishTradeSession(bot, bp, false, bp->tradeState != TRADE_NONE ? "reoffer_stuck" : "partner_busy", std::string());
			}
			return;
		}
		if (nowMs < s.actAtMs) {
			return;
		}
		std::shared_ptr<Item> item;
		bool split = false;
		if (s.delivery) {
			// #450: the same minted bundle again
			if (!s.bundle || s.bundle->isRemoved() || s.bundle->getHoldingPlayer() != bp) {
				g_logger().info("[BOT_TRADE] reoffer bot='{}' player='{}' -> failed why=bundle_gone", bot.name, s.partnerName);
				finishTradeSession(bot, bp, false, "bundle_gone", std::string());
				return;
			}
			item = s.bundle;
		} else if (const char* err = prepareStack(bp, s.wantItemId, s.wantCount, item, split)) {
			g_logger().info("[BOT_TRADE] reoffer bot='{}' player='{}' item={} count={} -> failed why={}", bot.name, s.partnerName, s.wantItemId, s.wantCount, err);
			finishTradeSession(bot, bp, false, err, talkLine("dont_have", { { "%item", itemLabel(s.wantItemId, 2) } }));
			return;
		}
		if (const char* why = roomFailure(partner, item, false)) {
			finishTradeSession(bot, bp, false, why, "You can't carry that.");
			return;
		}
		if (!offerFromBot(bp, partner, item)) {
			g_logger().info("[BOT_TRADE] reoffer bot='{}' player='{}' item='{}' -> failed why=offer_failed", bot.name, s.partnerName, describeItem(item));
			finishTradeSession(bot, bp, false, "offer_failed", std::string());
			return;
		}
		s.botItem = item;
		s.botSig = offerSig(item);
		s.phase = TradePhase::AWAIT_PAY;
		s.phaseSinceMs = nowMs;
		s.actAtMs = 0;
		g_logger().info("[BOT_TRADE] reoffer bot='{}' player='{}' item='{}' price={} split={} strikes={} -> offered", bot.name, s.partnerName,
			describeItem(item), s.priceGp, split ? 1 : 0, s.strikes);
		return;
	}

	if (bp->tradeState == TRADE_NONE) {
		const char* why = s.phase == TradePhase::OFFERED ? "closed" : (s.phase == TradePhase::AWAIT_PAY ? "declined" : "closed_early");
		finishTradeSession(bot, bp, false, why, std::string());
		return;
	}
	if (bp->tradePartner != partner) {
		finishTradeSession(bot, bp, false, "partner_gone", std::string());
		return;
	}

	// ---- #71 AWAIT_PAY: the bot's agreed stack is up, the player's coins are not (yet) ----
	if (s.phase == TradePhase::AWAIT_PAY) {
		if (bp->tradeItem != s.botItem || !s.botItem || s.botItem->isRemoved() || s.botItem->getHoldingPlayer() != bp || offerSig(s.botItem) != s.botSig) {
			finishTradeSession(bot, bp, false, "bot_item_changed", std::string());
			return;
		}
		const auto payItem = partner->tradeItem;
		if (!payItem || partner->tradePartner != bp || (partner->tradeState != TRADE_INITIATED && partner->tradeState != TRADE_ACCEPT)) {
			if (nowMs - s.phaseSinceMs > kAwaitPayTimeoutMs) {
				finishTradeSession(bot, bp, false, "no_payment", talkLine("cancel"));
			}
			return;
		}
		if (s.actAtMs == 0) {
			s.actAtMs = nowMs + uniform_random(kPayReactMinMs, kPayReactMaxMs);
			return;
		}
		if (nowMs < s.actAtMs) {
			return;
		}
		const OfferScan scan = scanOffer(payItem, bot.guid, s.creditPct);
		const bool coinsOnly = !scan.blocked && scan.goods == 0;
		bool ok = false;
		const char* wrongKey = coinsOnly ? "wrong_offer" : "wrong_goods";
		std::string goodsLog;
		if (s.delivery && s.mode == TradeMode::BUY) {
			// #450 wts delivery: exactly the agreed item and count (stacks / containers as the player
			// likes), no coins, nothing else
			const GoodsCheck g = checkGoods(payItem, s.wantItemId);
			ok = !g.blocked && g.coins == 0 && g.other == 0 && g.count == s.wantCount;
			wrongKey = "delivery_wrong_items";
			goodsLog = fmt::format(" want={}x{} got_count={} coins={} other={}{}", s.wantCount, s.wantItemId, g.count, g.coins, g.other,
				g.otherName.empty() ? std::string() : fmt::format(" ('{}')", g.otherName));
		} else {
			ok = coinsOnly && scan.coinGp >= s.priceGp;
		}
		g_logger().info("[BOT_TRADE] payment bot='{}' player='{}' needed={} offered={} goods={}{} delivery={} -> {} strike={}/{}", bot.name, s.partnerName,
			s.priceGp, scan.coinGp, scan.goods, goodsLog, s.delivery ? 1 : 0, ok ? "ok" : "wrong", s.strikes + (ok ? 0 : 1), kScamStrikes);
		if (!ok) {
			++s.strikes;
			++s_negCnt.strikes;
			const uint16_t wn = std::max<uint16_t>(1, s.wantCount);
			const TalkVars vars { { "%price", gpText(s.priceGp) }, { "%offered", gpText(scan.coinGp) }, { "%count", std::to_string(wn) },
				                  { "%item", s.wantItemId ? itemLabel(s.wantItemId, wn) : std::string("items") } };
			if (s.strikes >= kScamStrikes) {
				callScammer(bp, s.partnerName);
				finishTradeSession(bot, bp, false, "scammer", talkLine("scammer"));
				return;
			}
			tradeSay(bp, partner, s.viaPm, talkLine(wrongKey, vars));
			g_game().internalCloseTrade(bp);
			s.phase = TradePhase::REOFFER;
			s.phaseSinceMs = nowMs;
			s.startedMs = nowMs;
			s.actAtMs = nowMs + uniform_random(kRetryMinMs, kRetryMaxMs);
			s.botItem = nullptr;
			return;
		}
		if (const char* why = roomFailure(bp, payItem, true)) {
			finishTradeSession(bot, bp, false, why, "I can't carry that.");
			return;
		}
		s.partnerItem = payItem;
		s.partnerSig = offerSig(payItem);
		s.partnerValue = scan.coinGp;
		s.phase = TradePhase::OFFERED;
		s.phaseSinceMs = nowMs;
		s.acceptAtMs = 0;
		// a delivery's bundle may be a bag of stacks: name the deal, not the wrapper
		const auto n = s.delivery ? std::max<uint16_t>(1, s.wantCount) : static_cast<uint16_t>(std::max<int32_t>(1, s.botItem->getItemCount()));
		const uint16_t nameId = s.delivery ? s.wantItemId : s.botItem->getID();
		const TalkVars vars { { "%count", std::to_string(n) },
			                  { "%item", itemLabel(nameId, n) },
			                  { "%price", gpText(s.priceGp) },
			                  { "%offered", gpText(scan.coinGp) } };
		const char* okKey = (s.delivery && s.mode == TradeMode::BUY) ? "delivery_goods_ok" : (scan.coinGp > s.priceGp ? "counter_ok_over" : "counter_ok");
		tradeSay(bp, partner, s.viaPm, talkLine(okKey, vars));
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
	} else if (s.delivery) {
		// #450 wts delivery: the agreed item and count, nothing else (priced at the agreed deal)
		const GoodsCheck g = checkGoods(partnerItem, s.wantItemId);
		if (g.coins > 0 || g.other > 0 || g.count != s.wantCount) {
			finishTradeSession(bot, bp, false, "mismatch", "That's not what we agreed. Declined!");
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
	// Round 13: an overpayment is given back as change (10 000 for a 3gp cheese used to keep
	// 9 997). A trade window holds one item and is closed by now, so the change goes from the bot's
	// bank to the player's bank: no item to place, nothing to drop, it cannot fail on capacity. The
	// coins were deposited into the bot's bank above, so this only moves the player's own gold back.
	int64_t change = 0;
	if (s.mode == TradeMode::SELL && coinsIn > s.priceGp) {
		change = std::min<int64_t>(coinsIn - s.priceGp, static_cast<int64_t>(bp->getBankBalance()));
		if (change > 0) {
			bp->setBankBalance(bp->getBankBalance() - static_cast<uint64_t>(change));
			partner->setBankBalance(partner->getBankBalance() + static_cast<uint64_t>(change));
			s_tradeCnt.changeGp += change;
			++s_tradeCnt.changeTrades;
		}
		s.logTail += fmt::format(" change={} to='bank' player_bank={}", change, partner->getBankBalance());
	}
	auto &cr = s_tradeCredit[pairKey(bot.guid, s.partnerGuid)];
	++cr.trades;
	cr.volumeGp += s.priceGp;
	cr.lastMs = nowMs;
	std::string thanks = talkLine("thanks");
	if (thanks.empty()) {
		static constexpr std::array<const char*, 4> kThanks { "A pleasure doing business.", "Fair trade.", "Thanks!", "ty, come again" };
		thanks = kThanks[uniform_random(0, static_cast<int32_t>(kThanks.size()) - 1)];
	}
	if (change > 0) {
		std::string changeLine = talkLine("change", { { "%change", gpText(change) } });
		if (changeLine.empty()) {
			changeLine = fmt::format("Your change, {}, is in your bank.", gpText(change));
		}
		thanks = changeLine + " " + thanks;
	}
	finishTradeSession(bot, bp, true, "", thanks);
}

void BotEngine::makeTradeOffer(BotState &bot, const std::shared_ptr<Player> &bp, const std::shared_ptr<Player> &partner) {
	auto &s = s_tradeSessions[bot.guid];
	const int64_t nowMs = OTSYS_TIME();
	const OfferScan scan = scanOffer(s.partnerItem, bot.guid, s.creditPct);
	if (scan.blocked) {
		finishTradeSession(bot, bp, false, "untradeable", "I can't take that.");
		return;
	}
	// #71: the window shuts but the session waits for the player to say what they want (only with
	// the chat layer on; otherwise slice 1's plain refusal).
	auto enterTalk = [&](const char* why, const std::string &line, uint16_t propItem, uint16_t propCount, int64_t propPrice) {
		if (!s_tradeChatOn || !s_talk.loaded || line.empty()) {
			return false;
		}
		if (bp->tradeState != TRADE_NONE && bp->tradeState != TRADE_TRANSFER) {
			g_game().internalCloseTrade(bp);
		}
		s.phase = TradePhase::TALK;
		s.phaseSinceMs = nowMs;
		s.talkWhy = why;
		s.partnerItem = nullptr;
		if (propItem != 0 && propCount > 0) {
			s.proposal = { propItem, propCount, propPrice, nowMs };
		}
		tradeSay(bp, partner, s.viaPm, line);
		g_logger().info("[BOT_TRADE] talk bot='{}' player='{}' phase=talk why={} offered={} proposal='{}' price={}", bot.name, s.partnerName, why,
			scan.coinGp, propItem ? fmt::format("{}x {}", propCount, Item::items[propItem].name) : std::string("-"), propPrice);
		return true;
	};

	if (scan.coinGp > 0 && scan.goods == 0) {
		// ---- the player pays: the bot sells the dearest stack the coins cover ----
		s.mode = TradeMode::SELL;
		if (s.wantItemId != 0) {
			// #71/#72: the player named the item (chat or router): exactly that, as many as asked
			// (or as many as the coins cover), one window max.
			const int64_t unit = unitSellQuote(bot.guid, s.wantItemId, s.creditPct);
			const StockInfo st = stockOf(bp, s.wantItemId, 0);
			const uint16_t maxOne = maxPerWindow(st);
			if (unit <= 0 || maxOne == 0) {
				if (!enterTalk("no_stock", talkLine(unit <= 0 ? "not_sold" : "dont_have", { { "%item", itemLabel(s.wantItemId, 2) } }), 0, 0, 0)) {
					finishTradeSession(bot, bp, false, "no_stock", "I have nothing to sell right now.");
				}
				return;
			}
			const auto byCoins = static_cast<uint16_t>(std::clamp<int64_t>(std::min(scan.coinGp, kMaxTradeGp) / unit, 0, maxOne));
			const uint16_t want = s.wantCount > 0 ? std::min<uint16_t>(s.wantCount, maxOne) : byCoins;
			if (want == 0 || unit * want > scan.coinGp) {
				const uint16_t ask = std::max<uint16_t>(1, want);
				if (!enterTalk("underpaid", talkLine("underpaid_talk", { { "%count", std::to_string(ask) }, { "%item", itemLabel(s.wantItemId, ask) }, { "%price", gpText(unit * ask) } }), s.wantItemId, ask, unit * ask)) {
					finishTradeSession(bot, bp, false, "underpaid", fmt::format("Not enough. {}x {} is {}.", ask, Item::items[s.wantItemId].name, gpText(unit * ask)));
				}
				return;
			}
			std::shared_ptr<Item> item;
			bool split = false;
			if (const char* err = prepareStack(bp, s.wantItemId, want, item, split)) {
				finishTradeSession(bot, bp, false, err, talkLine("dont_have", { { "%item", itemLabel(s.wantItemId, 2) } }));
				return;
			}
			s.botItem = item;
			s.priceGp = unit * want;
			s.pricePct = pctOfRef(s.wantItemId, unit);
			s.partnerValue = scan.coinGp;
		} else {
			std::shared_ptr<Item> best, cheapest;
			int64_t bestQuote = 0, cheapestQuote = 0;
			for (const auto &i : tradeStockFor(bp)) {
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
					const auto n = static_cast<uint16_t>(std::max<int32_t>(1, cheapest->getItemCount()));
					if (!enterTalk("underpaid", talkLine("underpaid_talk", { { "%count", std::to_string(n) }, { "%item", itemLabel(cheapest->getID(), n) }, { "%price", gpText(cheapestQuote) } }), cheapest->getID(), n, cheapestQuote)) {
						finishTradeSession(bot, bp, false, "underpaid", fmt::format("Not enough. {} is {}.", describeItem(cheapest), gpText(cheapestQuote)));
					}
				} else {
					finishTradeSession(bot, bp, false, "no_stock", "I have nothing to sell right now.");
				}
				return;
			}
			s.botItem = best;
			s.priceGp = bestQuote;
			s.pricePct = pctOfRef(best->getID(), unitSellQuote(bot.guid, best->getID(), s.creditPct));
			s.partnerValue = scan.coinGp;
		}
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
	s.phaseSinceMs = nowMs;
	if (s.mode == TradeMode::SELL) {
		tradeSay(bp, partner, s.viaPm, scan.coinGp > s.priceGp
			? fmt::format("{} for {}, you offered {}. Change goes to your bank. Accept when ready.", describeItem(s.botItem), gpText(s.priceGp), gpText(scan.coinGp))
			: fmt::format("{} for {}. Accept when ready.", describeItem(s.botItem), gpText(s.priceGp)));
	} else {
		tradeSay(bp, partner, s.viaPm, fmt::format("I'll give you {} for that. Accept when ready.", gpText(s.priceGp)));
	}
}

// ============================================================================
// #71: what the open-trade partner says (a local say, or a PM to that bot)
// ============================================================================

bool BotEngine::tradeHearPartner(uint32_t playerId, const std::string &text, uint32_t pmBotGuid) {
	if (s_tradeSessions.empty() || !s_talk.loaded || !s_tradeChatOn) {
		return false;
	}
	tradeCatalogIntent(0);  // #461: player-typed names resolve against the catalog's own ids
	uint32_t botGuid = 0;
	for (const auto &[guid, sess] : s_tradeSessions) {
		if (sess.partnerId == playerId && (pmBotGuid == 0 || guid == pmBotGuid)) {
			botGuid = guid;
			break;
		}
	}
	if (botGuid == 0) {
		return false;
	}
	BotState* bot = getBotState(botGuid);
	const auto bp = bot ? bot->getPlayer() : nullptr;
	const auto partner = g_game().getPlayerByID(playerId);
	if (!bot || !bp || bp->isRemoved() || !partner) {
		return false;
	}
	auto &s = s_tradeSessions[botGuid];
	const int64_t nowMs = OTSYS_TIME();
	const TalkIntent in = parseTalk(text);
	const bool viaPm = pmBotGuid != 0;

	// #450: a delivery's deal was agreed before the bot came: no re-negotiation in the window, only
	// "cancel" and "how much" (anything else is small talk for the reply layer).
	if (s.delivery) {
		if (in.cancel) {
			g_logger().info("[BOT_TRADE] talk bot='{}' player='{}' pm={} heard='{}' delivery=1 -> cancel", bot->name, s.partnerName, viaPm ? 1 : 0, heardForLog(text));
			finishTradeSession(*bot, bp, false, "player_cancel", talkLine("cancel"));
			return true;
		}
		if (in.price) {
			const uint16_t n = std::max<uint16_t>(1, s.wantCount);
			tradeSay(bp, partner, viaPm, talkLine("price_offer", { { "%count", std::to_string(n) }, { "%item", itemLabel(s.wantItemId, n) }, { "%price", gpText(s.priceGp) } }));
			g_logger().info("[BOT_TRADE] talk bot='{}' player='{}' pm={} heard='{}' delivery=1 -> price", bot->name, s.partnerName, viaPm ? 1 : 0, heardForLog(text));
			return true;
		}
		return false;
	}

	// The item the line is about: named, else the pending quote, else the one in the window.
	uint16_t itemId = in.itemId;
	if (itemId == 0) {
		if (s.proposal.itemId != 0 && nowMs - s.proposal.atMs < kProposalTtlMs) {
			itemId = s.proposal.itemId;
		} else if (s.mode == TradeMode::SELL && s.botItem && !s.botItem->isRemoved()) {
			itemId = s.botItem->getID();
		} else {
			itemId = s.wantItemId;
		}
	}
	const int64_t unit = itemId != 0 ? unitSellQuote(bot->guid, itemId, s.creditPct) : 0;
	// round 13: a bare number is an order only alone or with a count word ("5", "give me 5",
	// "5 more"); "I'm level 50" / "lvl 50" / "I have 100 hp" are chatter (parseTalk)
	const bool request = in.request;
	const bool understood = in.cancel || in.stock || in.price || in.yes || in.no || (request && itemId != 0);
	if (!understood) {
		// #441: `number`, not `count`: the level rule zeroes the count of "I'm level 50", which logged nothing.
		if (in.chatter && (in.number > 0 || in.itemId != 0)) {
			g_logger().info("[BOT_TRADE] talk bot='{}' player='{}' pm={} heard='{}' item={} count={} number={} -> chatter (not an order)", bot->name,
				s.partnerName, viaPm ? 1 : 0, heardForLog(text), in.itemId, in.count, in.number);
		}
		return false;  // small talk: the ordinary reply layer may answer it
	}
	if (nowMs - s.lastTalkMs < kTalkGapMs) {
		return true;  // a burst of lines: act on the first
	}
	s.lastTalkMs = nowMs;
	s.viaPm = viaPm;
	++s.talkLines;
	++s_negCnt.talk;

	std::string act;
	std::string line;
	auto doRequest = [&](bool quoteOnly) {
		if (unit <= 0) {
			act = "not_sold";
			line = talkLine("not_sold", { { "%item", itemLabel(itemId, 1) } });
			return;
		}
		const StockInfo st = stockOf(bp, itemId, 0);
		const uint16_t maxOne = maxPerWindow(st);
		if (maxOne == 0) {
			act = "dont_have";
			line = talkLine("dont_have", { { "%item", itemLabel(itemId, 2) } });
			return;
		}
		int64_t want = in.all ? maxOne : (in.count > 0 ? in.count : 1);
		const char* key = nullptr;
		if (want > maxOne) {
			want = maxOne;
			key = st.stackable ? "only_have" : "one_at_a_time";
		}
		if (unit * want > kMaxTradeGp) {
			want = std::max<int64_t>(1, kMaxTradeGp / unit);
			key = "only_have";
		}
		const auto count = static_cast<uint16_t>(want);
		const int64_t price = unit * want;
		const TalkVars vars { { "%count", std::to_string(count) }, { "%item", itemLabel(itemId, count) }, { "%price", gpText(price) } };
		if (s.phase == TradePhase::PENDING) {
			// the bot has not countered yet: its counter-offer will be exactly this
			s.wantItemId = itemId;
			s.wantCount = count;
			act = "want";
			return;
		}
		const bool sameAsWindow = (s.phase == TradePhase::OFFERED || s.phase == TradePhase::AWAIT_PAY) && s.mode == TradeMode::SELL && s.botItem
			&& s.botItem->getID() == itemId && static_cast<int64_t>(std::max<int32_t>(1, s.botItem->getItemCount())) == want;
		if (sameAsWindow && key == nullptr) {
			act = "same";
			line = talkLine("same_offer");
			return;
		}
		if (quoteOnly || key != nullptr) {
			s.proposal = { itemId, count, price, nowMs };
			act = key ? key : "quote";
			line = talkLine(key ? key : "quote", vars);
			return;
		}
		beginReoffer(s, bp, itemId, count, price, nowMs);
		act = "reoffer";
		line = talkLine("reoffer", vars);
	};

	if (in.cancel) {
		g_logger().info("[BOT_TRADE] talk bot='{}' player='{}' pm={} heard='{}' -> cancel", bot->name, s.partnerName, viaPm ? 1 : 0, heardForLog(text));
		finishTradeSession(*bot, bp, false, "player_cancel", talkLine("cancel"));
		return true;
	}
	if (in.stock) {
		std::string list;
		int32_t shown = 0;
		std::unordered_set<uint16_t> seen;
		for (const auto &i : tradeStockFor(bp)) {
			if (shown >= 5 || !seen.insert(i->getID()).second) {
				continue;
			}
			const int64_t u = unitSellQuote(bot->guid, i->getID(), s.creditPct);
			if (u <= 0) {
				continue;
			}
			const StockInfo st = stockOf(bp, i->getID(), 0);
			list += fmt::format("{}{} {} ({} ea)", list.empty() ? "" : ", ", st.total, itemLabel(i->getID(), st.total), gpText(u));
			++shown;
		}
		act = "stock";
		line = list.empty() ? talkLine("stock_empty") : talkLine("stock", { { "%list", list } });
	} else if (request && itemId != 0) {
		doRequest(in.price);
	} else if (in.price) {
		act = "price";
		if (s.mode == TradeMode::SELL && s.botItem && !s.botItem->isRemoved() && (s.phase == TradePhase::OFFERED || s.phase == TradePhase::AWAIT_PAY)) {
			const auto n = static_cast<uint16_t>(std::max<int32_t>(1, s.botItem->getItemCount()));
			line = talkLine("price_offer", { { "%count", std::to_string(n) }, { "%item", itemLabel(s.botItem->getID(), n) }, { "%price", gpText(s.priceGp) } });
		} else if (s.proposal.itemId != 0 && nowMs - s.proposal.atMs < kProposalTtlMs) {
			line = talkLine("quote", { { "%count", std::to_string(s.proposal.count) }, { "%item", itemLabel(s.proposal.itemId, s.proposal.count) }, { "%price", gpText(s.proposal.priceGp) } });
		} else if (itemId != 0 && unit > 0) {
			line = talkLine("price_each", { { "%item", itemLabel(itemId, 1) }, { "%unit", gpText(unit) } });
		}
	} else if (in.yes) {
		if (s.proposal.itemId != 0 && nowMs - s.proposal.atMs < kProposalTtlMs) {
			// re-quoted at the current price (credit may have moved), never above the quote
			const int64_t u = unitSellQuote(bot->guid, s.proposal.itemId, s.creditPct);
			const int64_t price = std::min<int64_t>(s.proposal.priceGp, u * s.proposal.count);
			const uint16_t count = s.proposal.count;
			const uint16_t id = s.proposal.itemId;
			beginReoffer(s, bp, id, count, price, nowMs);
			act = "yes";
			line = talkLine("reoffer", { { "%count", std::to_string(count) }, { "%item", itemLabel(id, count) }, { "%price", gpText(price) } });
		} else if (s.phase == TradePhase::OFFERED) {
			act = "hint";
			line = talkLine("accept_hint");
		} else {
			act = "yes_nothing";
		}
	} else if (in.no) {
		if (s.phase == TradePhase::TALK) {
			g_logger().info("[BOT_TRADE] talk bot='{}' player='{}' pm={} heard='{}' -> no", bot->name, s.partnerName, viaPm ? 1 : 0, heardForLog(text));
			finishTradeSession(*bot, bp, false, "player_no", talkLine("no_more"));
			return true;
		}
		act = "no";
		if (s.proposal.itemId != 0) {
			s.proposal = {};
			line = talkLine("no_more");
		}
	}
	tradeSay(bp, partner, viaPm, line);
	g_logger().info("[BOT_TRADE] talk bot='{}' player='{}' pm={} phase={} heard='{}' item={} count={} all={} -> {}{}", bot->name, s.partnerName,
		viaPm ? 1 : 0, static_cast<int>(s.phase), heardForLog(text), in.itemId, in.count, in.all ? 1 : 0, act.empty() ? "none" : act,
		s.phase == TradePhase::REOFFER ? fmt::format(" want={}x{} price={}", s.wantCount, s.wantItemId, s.priceGp) : std::string());
	return true;
}

// ============================================================================
// #72 wts/wtb router, #450 rules -- a "wtb great mana potion" / "selling sd" posted in the
// ADVERTISING channel (only: no local say, no World Chat) for an item of the bots' advertising
// catalog is answered by ONE sleeping bot with ONE PM quote. The deal waits for the player's "yes";
// then that bot comes to the player (TRADE_DELIVERY below). Cooldown per (player, mode, item), a
// per-player gap and an hourly cap. No bot that can serve -> no reply at all.
// ============================================================================

namespace {
	int64_t botSpentPeek(uint32_t botGuid, int64_t nowMs) {
		const auto it = s_botBuyBudget.find(botGuid);
		return (it == s_botBuyBudget.end() || nowMs - it->second.dayStartMs > kDayMs) ? 0 : it->second.spentGp;
	}

	int64_t playerSoldPeek(uint32_t playerGuid, int64_t nowMs) {
		const auto it = s_tradeRate.find(playerGuid);
		return (it == s_tradeRate.end() || nowMs - it->second.dayStartMs > kDayMs) ? 0 : it->second.soldGp;
	}

	void queueRouterReply(uint32_t botGuid, uint32_t playerId, std::string line, int64_t nowMs) {
		if (line.empty()) {
			return;
		}
		RouterPending p;
		p.fireAtMs = nowMs + uniform_random(kRouterPmDelayMinMs, kRouterPmDelayMaxMs);
		p.botGuid = botGuid;
		p.playerId = playerId;
		p.line = std::move(line);
		s_routerPending.push_back(std::move(p));
	}

	// The largest count one delivery carries: one backpack of stacks / pieces, and (a wtb) what a
	// player can put up in one window.
	uint16_t deliveryMaxCount(uint16_t itemId, uint8_t mode, int64_t unit) {
		int64_t cap = Item::items[itemId].stackable ? kMaxDeliveryStack : kMaxDeliveryPieces;
		if (mode == 1 && unit > 0) {
			cap = std::min<int64_t>(cap, kMaxDeliveryGp / unit);
		}
		return static_cast<uint16_t>(std::max<int64_t>(0, cap));
	}

	// The quote for a deal (count > 0) or the "how many?" question (count == 0).
	std::string dealLine(uint8_t mode, uint16_t itemId, uint16_t count, int64_t unit, const std::string &town) {
		const uint16_t n = std::max<uint16_t>(1, count);
		const TalkVars vars { { "%count", std::to_string(n) },
			                  { "%item", itemLabel(itemId, count == 0 ? 2 : n) },
			                  { "%unit", gpText(unit) },
			                  { "%price", gpText(unit * n) },
			                  { "%town", town } };
		if (count == 0) {
			return talkLine(mode == 1 ? "router_ask_count" : "router_ask_count_buy", vars);
		}
		return talkLine(mode == 1 ? "router_sell" : "router_buy", vars);
	}

} // namespace

std::shared_ptr<Player> BotEngine::tradeBotBody(const BotState &bot) const {
	if (bot.hibernated) {
		return getHibernatedBotPlayer(bot.guid);
	}
	auto bp = bot.getPlayer();
	return (bp && !bp->isRemoved()) ? bp : nullptr;
}

// #450: -1 = not an item bots advertise; else the catalog side (0 both, 1 bots sell it, 2 bots buy
// it). Built from phrases.json trade_items (tradeCatalog_) on first use after each engine load.
int32_t BotEngine::tradeCatalogIntent(uint16_t itemId) {
	if (!s_catalogBuilt && !tradeCatalog_.empty()) {
		s_catalogBuilt = true;
		s_catalog.clear();
		s_catalogNames.clear();
		size_t unresolved = 0;
		size_t idFixed = 0;
		std::string missing;
		for (const auto &e : tradeCatalog_) {
			const std::string lname = asLowerCaseString(e.name);
			// #461: the catalog's own id, ranked among every items.xml id with that name; the generic
			// lookup (aliases, plurals) only for a name items.xml does not have.
			size_t candidates = 0;
			uint16_t id = catalogIdForName(lname, e.priceMinGp, e.priceMaxGp, candidates);
			if (id == 0) {
				id = itemIdForName(lname);
			}
			for (size_t a = 0; id == 0 && a < e.aliases.size(); ++a) {
				id = itemIdForName(asLowerCaseString(e.aliases[a]));
			}
			if (id == 0) {
				++unresolved;
				if (missing.size() < 300) {
					missing += (missing.empty() ? "" : ",") + e.name;
				}
				continue;
			}
			// Load-time check: a name the generic lookup maps to another id would quote, route and
			// mint the wrong item without this table.
			if (const uint16_t generic = Item::items.getItemIdByName(lname); generic != 0 && generic != id) {
				++idFixed;
				const auto gr = tradeRefFor(generic);
				const auto cr = tradeRefFor(id);
				g_logger().warn("[BOT_TRADE] catalog id-mismatch name='{}' generic={} (ref={} worn={}) catalog={} (ref={} worn={}) ids={} -> using {}", e.name,
					generic, gr ? gr->ref : 0, Item::items[generic].transformDeEquipTo != 0 ? 1 : 0, id, cr ? cr->ref : 0,
					Item::items[id].transformDeEquipTo != 0 ? 1 : 0, candidates, id);
			}
			s_catalogNames[lname] = id;
			for (const auto &a : e.aliases) {
				s_catalogNames.emplace(asLowerCaseString(a), id);  // the first catalog row owning an alias keeps it
			}
			auto [it, fresh] = s_catalog.emplace(id, e.intent);
			if (!fresh && it->second != e.intent) {
				it->second = 0;  // listed for both sides
			}
		}
		g_logger().info("[BOT_TRADE] catalog items={} unresolved={} id_fixed={} names_mapped={}{}{}", s_catalog.size(), unresolved, idFixed,
			s_catalogNames.size(), missing.empty() ? "" : " names=", missing);
	}
	const auto it = s_catalog.find(itemId);
	return it == s_catalog.end() ? -1 : static_cast<int32_t>(it->second);
}

// #450: may this bot be sent to `playerGuid`? nullptr = yes. Sleeping town bots only: an awake bot
// is never torn off what a player may be watching it do. `named` (the test hook) may use a pinned bot.
// #473: `awakeOk` (startTradeDelivery: the deal is already agreed) also takes an awake bot that is idle
// in town (the same gates below), so a wake between the quote and the "yes" never fails the deal. The
// router's pick (tradeRouterHear) stays sleeping-only.
const char* BotEngine::tradeDeliveryRefuses(const BotState &b, uint32_t playerGuid, bool named, bool awakeOk) {
	if (!b.active || (!b.hibernated && !awakeOk)) {
		return "not_hibernated";
	}
	if (b.state != BotAIState::IDLE && b.state != BotAIState::DWELLING) {
		return "busy_state";
	}
	if (b.huntScriptId > 0 || b.partyHuntId > 0 || b.advStoneActive || b.isQuestBot) {
		return "busy_trip";
	}
	if (b.aiPaused || b.deathPauseUntil > 0 || dyingBots_.contains(b.guid)) {
		return "paused_or_dead";
	}
	if (!named && s_debugPinned.count(b.guid)) {
		return "pinned";
	}
	if (s_roam.count(b.guid) || s_roamLedger.count(b.guid) || s_rvMember.count(b.guid) || s_botToPartyHunt.count(b.guid)
	    || s_gangByGuid.count(b.guid) || s_reclaimToInactive.count(b.guid) || assistAllies_.count(b.guid)) {
		return "busy_errand";
	}
	if (isHouseVisiting(b.guid) || isShrineVisiting(b.guid) || isFishing(b.guid) || bedSleepRefusesWake(b)) {
		return "busy_errand";
	}
	if (s_deliveries.contains(b.guid) || s_tradeSessions.contains(b.guid)) {
		return "trading";
	}
	if (const auto h = s_routerHolds.find(b.guid); h != s_routerHolds.end() && OTSYS_TIME() < h->second.untilMs && h->second.playerGuid != playerGuid) {
		return "held_for_other";
	}
	if (pairAtLimit(b.guid, playerGuid)) {
		return "pair_limit";
	}
	return nullptr;
}

// #473: wakeBot's proximity gate. A sleeping bot holding a router quote stays asleep until the player
// answers (its "yes" wakes it off-screen near the player) or the hold ends.
bool BotEngine::tradeQuoteHoldsWake(uint32_t guid) {
	if (s_routerHolds.empty()) {
		return false;
	}
	const auto it = s_routerHolds.find(guid);
	const int64_t nowMs = OTSYS_TIME();
	if (it == s_routerHolds.end() || nowMs >= it->second.untilMs) {
		return false;
	}
	++s_delCnt.holdWake;
	if (!it->second.wakeHeldLogged) {
		it->second.wakeHeldLogged = true;
		const BotState* b = getBotState(guid);
		g_logger().info("[TRADE_DELIVERY] hold_wake bot='{}' player='{}' leftMs={} -> proximity wake refused (quote hold)", b ? b->name : std::to_string(guid),
			it->second.playerName, it->second.untilMs - nowMs);
	}
	return true;
}

bool BotEngine::tradeRouterHear(uint32_t playerId, uint16_t channelId, const std::string &text) {
	if (!s_routerOn || !s_talk.loaded) {
		return false;
	}
	// #450 (owner): the Advertising channel only. World Chat is the LFG feature's (#451).
	if (channelId != kAdvertisingChannel) {
		return false;
	}
	tradeCatalogIntent(0);  // #461: build the catalog name table before the line is parsed
	const RouterIntent ri = parseRouter(text);
	if (ri.mode == 0) {
		return false;
	}
	const auto player = g_game().getPlayerByID(playerId);
	if (!player || player->isRemoved() || player->isBotPlayer()) {
		return false;
	}
	++s_negCnt.routerHeard;
	const int64_t nowMs = OTSYS_TIME();
	const uint32_t pguid = player->getGUID();
	const char* modeTxt = ri.mode == 1 ? "wtb" : "wts";
	const std::string itemName = ri.itemId ? Item::items[ri.itemId].name : std::string("-");
	auto none = [&](const char* why) {
		++s_negCnt.routerNone;
		// one line per second at most: a keyword in a busy channel is common, an answer is not
		if (nowMs - s_routerLastNoneLogMs >= 1000) {
			s_routerLastNoneLogMs = nowMs;
			g_logger().info("[TRADE_ROUTER] player='{}' chan={} mode={} item='{}' count={} heard='{}' -> none why={}", player->getName(), channelId,
				modeTxt, itemName, ri.count, heardForLog(text), why);
		}
		return false;
	};
	if (ri.itemId == 0) {
		return none("no_item");
	}
	// #450 (owner): only the items bots advertise, on the side they advertise it
	const int32_t intent = tradeCatalogIntent(ri.itemId);
	if (intent < 0) {
		return none("not_catalog");
	}
	if ((ri.mode == 1 && intent == 2) || (ri.mode == 2 && intent == 1)) {
		return none("catalog_side");
	}
	if (!tradeRefFor(ri.itemId)) {
		return none("unpriced");
	}
	for (const auto &[guid, sess] : s_tradeSessions) {
		if (sess.partnerId == playerId) {
			return none("in_trade");
		}
	}
	for (const auto &[guid, d] : s_deliveries) {
		// #459: a bot that is only walking away (LEAVING) is done with this customer
		if (d.playerGuid == pguid && d.phase != DeliveryPhase::LEAVING) {
			return none("in_delivery");
		}
	}
	const uint64_t key = routerKey(pguid, ri.mode, ri.itemId);
	if (const auto cd = s_routerCooldown.find(key); cd != s_routerCooldown.end() && nowMs < cd->second) {
		return none("cooldown");
	}
	auto &rate = s_routerRate[pguid];
	if (rate.lastMs > 0 && nowMs - rate.lastMs < kRouterPlayerGapMs) {
		return none("rate");
	}
	if (nowMs - rate.hourStartMs > 3600 * 1000) {
		rate.hourStartMs = nowMs;
		rate.n = 0;
	}
	if (rate.n >= kRouterPerHour) {
		return none("rate_hour");
	}

	// ---- the bot: the nearest sleeping one that may be sent (it makes the goods itself) ----
	const Position ppos = player->getPosition();
	BotState* best = nullptr;
	int64_t bestScore = std::numeric_limits<int64_t>::max();
	int64_t bestUnit = 0;
	int32_t bestCredit = 0;
	uint32_t considered = 0;
	uint32_t atLimit = 0;
	for (auto &b : bots_) {
		if (const char* r = tradeDeliveryRefuses(b, pguid, false)) {
			atLimit += std::string_view(r) == "pair_limit" ? 1 : 0;
			continue;
		}
		if (b.currentPos.x == 0) {
			continue;
		}
		++considered;
		const int32_t credit = creditPctFor(b.guid, pguid, nowMs);
		const int64_t unit = ri.mode == 1 ? unitSellQuote(b.guid, ri.itemId, credit) : unitBuyQuote(b.guid, ri.itemId, credit);
		if (unit <= 0) {
			continue;
		}
		if (ri.mode == 2) {
			const auto bp = tradeBotBody(b);
			const int64_t want = unit * std::max<int32_t>(1, ri.count);
			if (!bp || botSpentPeek(b.guid, nowMs) + want > kBotBuyBudgetGpDay || static_cast<int64_t>(bp->getBankBalance()) < want) {
				continue;
			}
		}
		const int64_t dist = cheb2(b.currentPos, ppos) + static_cast<int64_t>(std::abs(static_cast<int32_t>(b.currentPos.z) - static_cast<int32_t>(ppos.z))) * kRouterZPenalty;
		if (dist < bestScore) {
			bestScore = dist;
			best = &b;
			bestUnit = unit;
			bestCredit = credit;
		}
	}
	if (!best) {
		if (atLimit > 0) {
			++s_negCnt.pairLimit;
		}
		return none(ri.mode == 1 ? "no_bot" : "no_buyer");
	}
	const uint16_t maxCount = deliveryMaxCount(ri.itemId, ri.mode, bestUnit);
	if (maxCount == 0) {
		return none("too_rich");
	}
	uint16_t count = static_cast<uint16_t>(std::clamp<int32_t>(ri.count, 0, maxCount));
	if (count == 0 && !Item::items[ri.itemId].stackable) {
		count = 1;  // "wtb boh": one
	}
	if (ri.mode == 2 && count > 0 && playerSoldPeek(pguid, nowMs) + bestUnit * count > kPlayerSellBudgetGpDay) {
		return none("player_budget");
	}

	// ---- answer: one deal per player (a new line replaces an older quote) ----
	std::erase_if(s_routerHolds, [pguid](const auto &kv) { return kv.second.playerGuid == pguid; });
	const std::string town = best->townName.empty() ? std::string("town") : best->townName;
	std::string line = dealLine(ri.mode, ri.itemId, count, bestUnit, town);
	if (line.empty()) {
		return none("no_line");
	}
	RouterHold h;
	h.playerGuid = pguid;
	h.playerId = playerId;
	h.playerName = player->getName();
	h.itemId = ri.itemId;
	h.count = count;
	h.mode = ri.mode;
	h.unit = bestUnit;
	h.credit = bestCredit;
	h.untilMs = nowMs + s_routerHoldMs;
	s_routerHolds[best->guid] = h;
	s_routerCooldown[key] = nowMs + s_routerCooldownMs;
	rate.lastMs = nowMs;
	++rate.n;
	queueRouterReply(best->guid, playerId, std::move(line), nowMs);
	g_logger().info("[TRADE_ROUTER] player='{}' chan={} mode={} item='{}' count={} heard='{}' -> pm bot='{}' dist={} town='{}' unit={} quote={} "
	                "candidates={} hold={}s",
		player->getName(), channelId, modeTxt, itemName, ri.count, heardForLog(text), best->name, bestScore, best->townName, bestUnit,
		count > 0 ? fmt::format("{}x={}", count, bestUnit * count) : std::string("ask_count"), considered, s_routerHoldMs / 1000);
	return true;
}

// A PM to a bot from the player it trades with (-> #71 talk), is coming to (-> #450 delivery), or
// quoted (-> the deal: "yes", a count, "how much", "nvm").
bool BotEngine::tradeHearPm(uint32_t botGuid, uint32_t playerId, const std::string &text) {
	if (tradeHearPartner(playerId, text, botGuid)) {
		return true;
	}
	if (!s_talk.loaded) {
		return false;
	}
	tradeCatalogIntent(0);  // #461
	const int64_t nowMs = OTSYS_TIME();
	const auto player = g_game().getPlayerByID(playerId);
	BotState* b = getBotState(botGuid);
	if (!player || !b) {
		return false;
	}
	const TalkIntent in = parseTalk(text);

	// ---- #450: the bot is already on its way ----
	if (const auto d = s_deliveries.find(botGuid); d != s_deliveries.end() && d->second.playerGuid == player->getGUID()) {
		std::string line;
		const char* act = "none";
		if (d->second.phase == DeliveryPhase::APPROACH && (in.cancel || in.no)) {
			act = "cancel";
			line = talkLine("cancel");
			d->second.outcome = "player_cancel";
			d->second.phase = DeliveryPhase::LEAVING;
			d->second.phaseSinceMs = nowMs;
			d->second.nextPlanMs = 0;
			++s_delCnt.failed;
			g_logger().info("[TRADE_DELIVERY] end bot='{}' player='{}' outcome=player_cancel phase=approach totalMs={} -> leaving", b->name,
				d->second.playerName, nowMs - d->second.startedMs);
		} else if (d->second.phase == DeliveryPhase::APPROACH) {
			act = "coming";
			line = talkLine("delivery_coming");
		} else {
			return false;
		}
		queueRouterReply(botGuid, playerId, std::move(line), nowMs);
		g_logger().info("[TRADE_ROUTER] pm-reply bot='{}' player='{}' heard='{}' delivery=1 -> {}", b->name, player->getName(), heardForLog(text), act);
		return true;
	}

	// ---- the quoted deal ----
	const auto hit = s_routerHolds.find(botGuid);
	if (hit == s_routerHolds.end() || nowMs >= hit->second.untilMs || hit->second.playerGuid != player->getGUID()) {
		return false;
	}
	RouterHold &h = hit->second;
	const std::string town = b->townName.empty() ? std::string("town") : b->townName;
	std::string act;
	std::string line;
	if (in.cancel || in.no) {
		act = "cancel";
		line = talkLine("cancel");
		s_routerHolds.erase(hit);
	} else if (in.request && (in.count > 0 || in.all)) {
		// a (new) count: re-quote. A different item in the line is not taken: one deal, one item.
		h.credit = creditPctFor(botGuid, h.playerGuid, nowMs);
		const int64_t unit = h.mode == 1 ? unitSellQuote(botGuid, h.itemId, h.credit) : unitBuyQuote(botGuid, h.itemId, h.credit);
		if (unit <= 0) {
			act = "not_sold";
			line = talkLine("not_sold", { { "%item", itemLabel(h.itemId, 1) } });
			s_routerHolds.erase(hit);
		} else {
			const uint16_t maxCount = std::max<uint16_t>(1, deliveryMaxCount(h.itemId, h.mode, unit));
			const auto count = static_cast<uint16_t>(std::clamp<int32_t>(in.all ? maxCount : in.count, 1, maxCount));
			h.unit = unit;
			h.count = count;
			h.untilMs = nowMs + s_routerHoldMs;
			act = fmt::format("quote count={} price={}", count, unit * count);
			line = dealLine(h.mode, h.itemId, count, unit, town);
		}
	} else if (in.yes) {
		if (h.count == 0) {
			act = "ask_count";
			line = dealLine(h.mode, h.itemId, 0, h.unit, town);
			h.untilMs = nowMs + s_routerHoldMs;
		} else {
			const RouterHold deal = h;
			s_routerHolds.erase(hit);
			std::string why;
			if (startTradeDelivery(*b, playerId, deal.mode, deal.itemId, deal.count, deal.unit, deal.credit, std::string(), why)) {
				act = "deal";
				line = talkLine("delivery_coming");
			} else {
				act = fmt::format("deal_failed why={}", why);
				line = talkLine(why == "pair_limit" ? "pair_limit" : "delivery_fail");
			}
		}
	} else if (in.where) {
		act = "where";
		line = talkLine("router_where", { { "%town", town } });
		h.untilMs = nowMs + s_routerHoldMs;
	} else if (in.price) {
		act = "price";
		line = dealLine(h.mode, h.itemId, h.count, h.unit, town);
	} else {
		return false;
	}
	queueRouterReply(botGuid, playerId, std::move(line), nowMs);
	g_logger().info("[TRADE_ROUTER] pm-reply bot='{}' player='{}' heard='{}' -> {}", b->name, player->getName(), heardForLog(text), act);
	return true;
}

// Fires the queued router answers (after their typing delay) and ends expired deals. Every tick.
void BotEngine::tickTradeRouter(int64_t nowMs) {
	if (!s_routerPending.empty()) {
		for (auto it = s_routerPending.begin(); it != s_routerPending.end();) {
			if (nowMs < it->fireAtMs) {
				++it;
				continue;
			}
			const RouterPending p = std::move(*it);
			it = s_routerPending.erase(it);
			const auto target = g_game().getPlayerByID(p.playerId);
			BotState* b = getBotState(p.botGuid);
			const auto bp = b ? tradeBotBody(*b) : nullptr;
			if (!target || target->isRemoved() || !bp) {
				g_logger().info("[TRADE_ROUTER] dropped bot_guid={} player_id={} why={}", p.botGuid, p.playerId, !target ? "player_gone" : "bot_gone");
				continue;
			}
			target->sendPrivateMessage(bp, TALKTYPE_PRIVATE_FROM, p.line);
			++s_negCnt.routerPm;
			g_logger().info("[TRADE_ROUTER] sent bot='{}' player='{}' via=pm", b->name, target->getName());
		}
	}
	if (!s_routerHolds.empty()) {
		for (auto it = s_routerHolds.begin(); it != s_routerHolds.end();) {
			if (nowMs < it->second.untilMs) {
				++it;
				continue;
			}
			BotState* b = getBotState(it->first);
			g_logger().info("[TRADE_ROUTER] hold-end bot='{}' player='{}' why=expired", b ? b->name : std::to_string(it->first), it->second.playerName);
			it = s_routerHolds.erase(it);
		}
	}
}

// ============================================================================
// #450 TRADE_DELIVERY: "the bot comes to you"
// ============================================================================

// Wakes the sleeping bot on a tile no player can see near the buyer and gives it the delivery.
bool BotEngine::startTradeDelivery(BotState &bot, uint32_t playerId, uint8_t mode, uint16_t itemId, uint16_t count, int64_t unit, int32_t credit,
                                   const std::string &forced, std::string &why) {
	const int64_t nowMs = OTSYS_TIME();
	const auto player = g_game().getPlayerByID(playerId);
	auto fail = [&](const char* w) {
		why = w;
		g_logger().info("[TRADE_DELIVERY] start bot='{}' player='{}' mode={} item={} count={} -> refused why={}{}", bot.name,
			player ? player->getName() : std::string("?"), mode == 1 ? "wtb" : "wts", itemId, count, w, forced.empty() ? "" : " (forced)");
		return false;
	};
	if (!player || player->isRemoved()) {
		return fail("player_gone");
	}
	const uint32_t pguid = player->getGUID();
	if (mode != 1 && mode != 2) {
		return fail("bad_mode");
	}
	if (count == 0 || unit <= 0 || itemId == 0) {
		return fail("no_deal");
	}
	if (const char* r = tradeDeliveryRefuses(bot, pguid, !forced.empty(), true)) {
		if (std::string_view(r) == "pair_limit") {
			++s_negCnt.pairLimit;
		}
		return fail(r);
	}
	bool awake = !bot.hibernated;  // #473: woken meanwhile (or the hook named an awake bot)
	const char* awakeHow = "walk";
	for (const auto &[guid, d] : s_deliveries) {
		if (d.playerGuid == pguid && d.phase != DeliveryPhase::LEAVING) {  // #459: a leaving bot is done
			return fail("player_has_delivery");
		}
	}
	const int64_t price = unit * count;
	if (count > deliveryMaxCount(itemId, mode, unit)) {
		return fail("too_much");
	}
	if (mode == 2) {
		const auto body = tradeBotBody(bot);
		if (playerSoldPeek(pguid, nowMs) + price > kPlayerSellBudgetGpDay) {
			return fail("player_budget");
		}
		if (botSpentPeek(bot.guid, nowMs) + price > kBotBuyBudgetGpDay) {
			return fail("bot_budget");
		}
		if (!body || static_cast<int64_t>(body->getBankBalance()) < price) {
			return fail("no_funds");
		}
	}

	// A tile nobody can see, reachable on foot from the player's (same-floor BFS out of it). #473: an
	// awake bot on someone's screen near the player needs none: it walks over from where it stands. One
	// nobody sees goes back to sleep here and takes the normal wake; a far one on someone's screen is refused.
	refreshAnchorsIfStale(100);
	const Position ppos = player->getPosition();
	const bool awakeNear = bot.currentPos.z == ppos.z && cheb2(bot.currentPos, ppos) <= kDeliveryAwakeWalkMax;
	if (awake && (!awakeNear || !wouldBeSeenByAnchor(bot.currentPos, 0))) {
		const Position was = bot.currentPos;
		bool slept = false;
		if (!wouldBeSeenByAnchor(was, 0)) {
			s_hibernatePath = "trade_delivery";
			slept = hibernateBot(bot.guid) && bot.hibernated;
		}
		g_logger().info("[TRADE_DELIVERY] awake_accept bot='{}' player='{}' at=({},{},{}) dist={} -> {}", bot.name, player->getName(), was.x, was.y, was.z,
			was.z == ppos.z ? cheb2(was, ppos) : -1, slept ? "unseen: rehibernated, wakes off-screen" : "far and seen: refused");
		if (!slept) {
			return fail(awakeNear ? "awake_unsleepable" : "awake_far");
		}
		awake = false;
		awakeHow = "rewake";
		++s_delCnt.awakeAccept;
	}
	const Position staging = awake ? bot.currentPos : findInViewStagingTile(bot, ppos, INVIEW_STAGE_RADIUS, INVIEW_STAGE_BUDGET, WAKE_VISIBLE_MARGIN + 1);
	if (staging.x == 0) {
		return fail("no_staging");
	}

	// The roam recruit's cleanup: virtual-sim leftovers that would freeze or teleport it in view.
	releasePartyMemberActivity(bot, "trade_delivery");
	s_depotLockerRerollTime.erase(bot.guid);
	s_depotDwellWalkTarget.erase(bot.guid);
	s_depotDwellWalkFails.erase(bot.guid);
	s_depotWalkRetries.erase(bot.guid);
	clearDepotBlacklist(bot.guid);
	s_staleWalkStart.erase(bot.guid);
	s_walkTargetTimer.erase(bot.guid);
	bot.consecutivePOIFails = 0;
	bot.pathFailCount = 0;
	bot.hasDepotTarget = false;
	s_routerHolds.erase(bot.guid);

	const Position home = bot.currentPos;
	const Position homeLast = bot.lastPos;
	bool woke = true;
	if (!awake) {
		beginWakeBurst();
		bot.currentPos = staging;
		bot.lastPos = staging;
		// A named wake (the player asked for this bot): past the density cap and `wakeproximity off`,
		// like `/cavebot wake`. The in-view guard's job is done by the staging tile, checked again below.
		s_proximityWake = false;
		s_forceWakeGuid = bot.guid;
		woke = wakeBot(bot.guid);
		s_forceWakeGuid = 0;
		s_proximityWake = true;
	}
	if (!woke || bot.hibernated) {
		bot.currentPos = home;
		bot.lastPos = homeLast;
		++s_delCnt.wakeFailed;
		return fail("wake_refused");
	}
	const auto bp = bot.getPlayer();
	refreshAnchorsIfStale(100);
	const bool seen = wouldBeSeenByAnchor(bot.currentPos, 0);
	const int32_t off = bot.currentPos.z != staging.z ? 99 : cheb2(bot.currentPos, staging);
	if (!bp || off > 8) {
		// chooseWakePosition put it somewhere else: never leave it there as a delivery
		why = "landing_off";
		++s_delCnt.wakeFailed;
		g_logger().info("[TRADE_DELIVERY] start bot='{}' player='{}' -> refused why=landing_off wanted=({},{},{}) got=({},{},{}) inview={}", bot.name,
			player->getName(), staging.x, staging.y, staging.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, seen ? 1 : 0);
		if (bp && !seen) {
			if (!isUnsafeWakeTile(bot, home)) {
				BOT_TELEPORT(bp, home, true);
				bot.currentPos = home;
				bot.lastPos = homeLast;
			}
			s_hibernatePath = "trade_delivery";
			hibernateBot(bot.guid);
		}
		return false;
	}
	bot.state = BotAIState::IDLE;
	bot.dwellUntil = 0;
	bot.activatedAt = 0;  // no doIdle 60 s activation fallback (temple teleport) once it is released
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	bot.pendingNavDest.clear();
	bot.followingCityRoute = false;
	clearPlannerWalk(bot.guid);
	if (awake && !bp->listWalkDir.empty()) {
		bp->listWalkDir.clear();  // #473: whatever it was walking to, it comes to the player now
		bp->stopEventWalk();
	}
	// #473: the FC machine does not run while the delivery holds the AI. A floor-change state carried
	// over the hibernation (round 18: Akida woke with fc=4 VERIFYING) froze the approach for 120 s.
	if (bot.fcState != FloorChangeState::NONE) {
		++s_delCnt.fcReset;
		g_logger().info("[TRADE_DELIVERY] fc_reset bot='{}' player='{}' where={} fc={} at=({},{},{})", bot.name, player->getName(), awake ? "awake" : "wake",
			static_cast<int>(bot.fcState), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		resetFloorChange(bot);
	}
	if (awake) {
		++s_delCnt.awakeAccept;
		g_logger().info("[TRADE_DELIVERY] awake_accept bot='{}' player='{}' at=({},{},{}) inview={} dist={} -> walks over (no wake)", bot.name,
			player->getName(), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, seen ? 1 : 0,
			bot.currentPos.z == ppos.z ? cheb2(bot.currentPos, ppos) : -1);
	}

	Delivery d;
	d.playerId = playerId;
	d.playerGuid = pguid;
	d.playerName = player->getName();
	d.mode = mode;
	d.itemId = itemId;
	d.count = count;
	d.priceGp = price;
	d.creditPct = credit;
	d.startedMs = nowMs;
	d.phaseSinceMs = nowMs;
	d.home = home;
	d.homeLast = homeLast;
	d.forced = forced;
	d.awake = awake || std::string_view(awakeHow) == "rewake";
	d.apLastPos = bp->getPosition();
	d.apLastMoveMs = nowMs;
	d.trail.push_back(bp->getPosition());  // #463: the off-screen landing, the retrace's goal
	s_deliveries[bot.guid] = d;
	++s_delCnt.started;
	g_logger().info("[TRADE_DELIVERY] start bot='{}' player='{}' mode={} item='{}' count={} price={} unit={} credit={} landing=({},{},{}) inview={} "
	                "player_at=({},{},{}) dist={} home=({},{},{}) awake={}{}{}",
		bot.name, d.playerName, mode == 1 ? "wtb" : "wts", Item::items[itemId].name, count, price, unit, credit, bot.currentPos.x, bot.currentPos.y,
		bot.currentPos.z, seen ? 1 : 0, ppos.x, ppos.y, ppos.z, cheb2(bot.currentPos, ppos), home.x, home.y, home.z, awake ? 1 : 0,
		std::string_view(awakeHow) == "rewake" ? " via=rewake" : "", forced.empty() ? "" : " (forced)");
	return true;
}

// #450: the minted bundle -- the agreed goods (wtb) or the agreed coins from the bank (wts): one
// item when it fits one slot, else a bag (<= 8 stacks) or a backpack (<= 20) holding them. Bot bags
// are seeded and temporary (#426): when two slots are not free (the bundle + what the player hands
// over), seeded pieces make room. A bonus capacity covers the bundle and the payment; the caller
// adds `capBoost` to its record (also on a failure) and takes it back at the end.
const char* BotEngine::tradeMintBundle(const std::shared_ptr<Player> &bp, bool coins, uint16_t itemId, uint16_t count, int64_t gp,
                                       std::shared_ptr<Item> &out, uint32_t &capBoost, std::string &freed) {
	capBoost = 0;
	const StackPlan plan = coins ? coinPlan(gp) : goodsPlan(itemId, count);
	if (plan.empty()) {
		return "empty";
	}
	if (plan.size() > kMaxDeliveryPieces) {
		return "too_many_stacks";
	}
	if (coins && static_cast<int64_t>(bp->getBankBalance()) < gp) {
		return "no_funds";
	}
	const auto bag = bp->getInventoryItem(CONST_SLOT_BACKPACK);
	const auto c = bag ? bag->getContainer() : nullptr;
	if (!c) {
		return "no_backpack";
	}
	while (c->size() + 2 > c->capacity()) {
		std::shared_ptr<Item> seeded;
		for (const auto &i : c->getItemList()) {
			if (!i->getContainer() && i->getWorth() == 0 && saveSeededItem(i->getID())) {
				seeded = i;
				break;
			}
		}
		if (!seeded) {
			break;
		}
		const std::string name = seeded->getName();
		if (g_game().internalRemoveItem(seeded) != RETURNVALUE_NOERROR) {
			break;
		}
		freed += (freed.empty() ? "" : ",") + name;
	}
	if (c->size() + 1 > c->capacity()) {
		return "no_room";
	}
	std::shared_ptr<Item> bundle;
	if (plan.size() == 1) {
		bundle = Item::CreateItem(plan.front().first, plan.front().second);
	} else {
		bundle = Item::CreateItem(plan.size() <= 8 ? ITEM_BAG : ITEM_BACKPACK);
		const auto bc = bundle ? bundle->getContainer() : nullptr;
		if (!bc) {
			return "no_bag";
		}
		for (const auto &[id, n] : plan) {
			auto piece = Item::CreateItem(id, n);
			if (!piece) {
				return "mint_failed";
			}
			bc->addItem(piece);
		}
	}
	if (!bundle) {
		return "mint_failed";
	}
	capBoost = bundle->getWeight() + kDeliveryCapMargin;
	bp->bonusCapacity += capBoost;
	// Coins: the bank pays what ACTUALLY arrived (money after - before), as mintPayment does.
	const uint64_t before = bp->getMoney();
	const ReturnValue ret = g_game().internalAddItem(c, bundle, INDEX_WHEREEVER, FLAG_IGNOREAUTOSTACK);
	if (coins) {
		const uint64_t after = bp->getMoney();
		if (after > before) {
			bp->setBankBalance(bp->getBankBalance() - std::min<uint64_t>(bp->getBankBalance(), after - before));
		}
	}
	if (ret != RETURNVALUE_NOERROR) {
		return "no_room";
	}
	if (bundle->isRemoved() || bundle->getHoldingPlayer() != bp) {
		return "merged";  // coins: in the bag and paid for by the bank; goods: a temporary leftover
	}
	if (coins && bundleWorth(bundle) != gp) {
		tradeDropBundle(bp, bundle, true, "mint_value");
		return "mint_value";
	}
	out = bundle;
	return nullptr;
}

void BotEngine::tickTradeDelivery(BotState &bot, const std::shared_ptr<Player> &bp) {
	const auto it = s_deliveries.find(bot.guid);
	if (it == s_deliveries.end()) {
		return;
	}
	Delivery &d = it->second;
	const int64_t nowMs = OTSYS_TIME();
	const auto partner = g_game().getPlayerByID(d.playerId);
	const Position cur = bp->getPosition();
	auto stopWalk = [&bp]() {
		if (!bp->listWalkDir.empty()) {
			bp->listWalkDir.clear();
			bp->stopEventWalk();
		}
	};
	// A bot drawn into a fight is no delivery any more: the normal AI fights it out, and the ordinary
	// hibernation loop retires it later.
	auto release = [&](const char* why) {
		tradeCapRestore(bp, d.capBoost);
		++s_delCnt.released;
		g_logger().info("[TRADE_DELIVERY] release bot='{}' player='{}' phase={} why={} -> normal AI", bot.name, d.playerName, deliveryPhaseName(d.phase), why);
		s_deliveries.erase(bot.guid);  // `d` is gone from here on
	};
	auto toLeaving = [&](const char* why, const char* lineKey) {
		s_fcStaleArm.erase(bot.guid);  // #473 test hook: never outlives the approach
		if (lineKey) {
			const std::string line = talkLine(lineKey);
			if (!line.empty() && partner && !partner->isRemoved()) {
				if (cur.z == partner->getPosition().z && cheb2(cur, partner->getPosition()) <= 7) {
					botSay(bp, line);
				} else {
					partner->sendPrivateMessage(bp, TALKTYPE_PRIVATE_FROM, line);
				}
			}
		}
		++s_delCnt.failed;
		d.outcome = why;
		g_logger().info("[TRADE_DELIVERY] end bot='{}' player='{}' outcome={} phase={} totalMs={} -> leaving", bot.name, d.playerName, why,
			deliveryPhaseName(d.phase), nowMs - d.startedMs);
		tradeCapRestore(bp, d.capBoost);
		d.capBoost = 0;
		d.phase = DeliveryPhase::LEAVING;
		d.phaseSinceMs = nowMs;
		d.nextPlanMs = 0;
		stopWalk();
	};

	if (botBusyFighting(bot, bp) || isBotPzLocked(bot)) {
		release("combat");
		return;
	}
	// #473: at the end of every tick (any return below) the walk as it stands is kept, so the next tick
	// can tell a several-tile move along it (a fast bot) from a jump.
	struct WalkSnap {
		uint32_t guid;
		const std::shared_ptr<Player> &bp;
		~WalkSnap() {
			if (const auto s = s_deliveries.find(guid); s != s_deliveries.end()) {
				s->second.snapFrom = bp->getPosition();
				s->second.snapDirs = bp->listWalkDir;
			}
		}
	} walkSnap { bot.guid, bp };
	if (d.phase != DeliveryPhase::LEAVING) {
		noteDeliveryTrail(d, bp, cur, bot.name);  // #463
	}

	if (d.phase == DeliveryPhase::APPROACH) {
		if (!partner || partner->isRemoved()) {
			toLeaving("player_gone", nullptr);
			return;
		}
		if (nowMs - d.startedMs > kDeliveryApproachMs) {
			toLeaving("unreachable", "delivery_unreachable");
			return;
		}
		// A window request meanwhile: the bot opens its own once it is there.
		if (bp->tradeState != TRADE_NONE) {
			if (bp->tradePartner == partner) {
				if (!d.heldLine) {
					d.heldLine = true;
					botSay(bp, talkLine("delivery_hold"));
				}
			} else {
				botSay(bp, "One customer at a time.");
			}
			g_game().internalCloseTrade(bp);
			return;
		}
		const Position ppos = partner->getPosition();
		const bool partnerNear = ppos.z == cur.z && Position::areInRange<2, 2, 0>(cur, ppos) && g_game().canThrowObjectTo(cur, ppos, SightLine_CheckSightLineAndFloor);
		if (cur != d.apLastPos) {
			d.apLastPos = cur;
			d.apLastMoveMs = nowMs;
		}
		if (!partnerNear) {
			d.arrived = false;
			// #473: the FC machine never runs while the delivery holds the AI (tradeHoldsBot), so a
			// floor-change state here never ends by itself: the old `return` froze the approach until the
			// 120 s cap (round 18: Akida fc=4, Theron). Reset it; when it keeps coming back (a goToWithDoors
			// hand-off to a staircase) with no step for kDeliveryFcStallMs, give up now, not at 120 s.
			if (const auto arm = s_fcStaleArm.find(bot.guid); arm != s_fcStaleArm.end()) {
				bot.fcState = FloorChangeState::VERIFYING;  // the test hook's stale state
				if (--arm->second == 0) {
					s_fcStaleArm.erase(arm);
				}
			}
			if (bot.fcState != FloorChangeState::NONE) {
				const int fc = static_cast<int>(bot.fcState);
				resetFloorChange(bot);
				stopWalk();
				++d.fcResets;
				++s_delCnt.fcReset;
				const int64_t stillMs = nowMs - d.apLastMoveMs;
				const bool giveUp = d.fcResets >= kDeliveryFcResetMax && stillMs >= kDeliveryFcStallMs;
				if (d.fcResets <= kDeliveryFcResetMax || d.fcResets % 10 == 0 || giveUp) {  // a re-handoff loop: not one line a tick
					g_logger().info("[TRADE_DELIVERY] fc_reset bot='{}' player='{}' where=approach fc={} resets={} stillMs={} at=({},{},{})", bot.name,
						d.playerName, fc, d.fcResets, stillMs, cur.x, cur.y, cur.z);
				}
				if (giveUp) {
					++s_delCnt.fcStuck;
					toLeaving("fc_stuck", "delivery_unreachable");
					return;
				}
			}
			if (nowMs < d.nextPlanMs) {
				return;
			}
			const bool moved = d.walkTo.x == 0 || d.walkTo.z != ppos.z || cheb2(d.walkTo, ppos) > 1;
			if (bp->listWalkDir.empty() || moved) {
				if (ppos.z == cur.z) {
					goToWithDoors(bot, ppos, 1);
				}
				d.walkTo = ppos;
			}
			d.nextPlanMs = nowMs + kDeliveryReplanMs;
			return;
		}
		stopWalk();
		if (partner->tradeState != TRADE_NONE) {
			return;  // trading with someone else: wait (the approach cap bounds it)
		}
		if (!d.arrived) {
			// first tick in range: a short human pause before the window opens
			d.arrived = true;
			d.nextPlanMs = nowMs + uniform_random(kReactMinMs, kReactMaxMs);
			if (!d.arrivedLogged) {
				d.arrivedLogged = true;
				++s_delCnt.arrived;
				g_logger().info("[TRADE_DELIVERY] arrive bot='{}' player='{}' approachMs={} at=({},{},{}) player_at=({},{},{})", bot.name, d.playerName,
					nowMs - d.startedMs, cur.x, cur.y, cur.z, ppos.x, ppos.y, ppos.z);
			}
			return;
		}
		if (nowMs < d.nextPlanMs) {
			return;
		}
		std::shared_ptr<Item> bundle;
		uint32_t boost = 0;
		std::string freed;
		const char* err = tradeMintBundle(bp, d.mode == 2, d.itemId, d.count, d.priceGp, bundle, boost, freed);
		d.capBoost += boost;
		if (err) {
			g_logger().info("[TRADE_DELIVERY] offer bot='{}' player='{}' -> failed why={} freed='{}'", bot.name, d.playerName, err, freed);
			toLeaving(err, "delivery_fail");
			return;
		}
		if (const char* why = roomFailure(partner, bundle, false)) {
			tradeDropBundle(bp, bundle, d.mode == 2, why);
			botSay(bp, "You can't carry that.");
			toLeaving(why, nullptr);
			return;
		}
		if (!offerFromBot(bp, partner, bundle)) {
			tradeDropBundle(bp, bundle, d.mode == 2, "offer_failed");
			tradeCapRestore(bp, d.capBoost);
			d.capBoost = 0;
			if (++d.offerTries >= 3) {
				toLeaving("offer_failed", "delivery_fail");
			} else {
				d.nextPlanMs = nowMs + 1500;
				g_logger().info("[TRADE_DELIVERY] offer bot='{}' player='{}' -> retry why=offer_failed try={}", bot.name, d.playerName, d.offerTries);
			}
			return;
		}
		TradeSession s;
		s.partnerId = partner->getID();
		s.partnerGuid = d.playerGuid;
		s.partnerName = d.playerName;
		s.mode = d.mode == 1 ? TradeMode::SELL : TradeMode::BUY;
		s.phase = TradePhase::AWAIT_PAY;
		s.botItem = bundle;
		s.botSig = offerSig(bundle);
		s.bundle = bundle;
		s.delivery = true;
		s.deliveryCoins = d.mode == 2;
		s.priceGp = d.priceGp;
		s.pricePct = pctOfRef(d.itemId, d.priceGp / std::max<uint16_t>(1, d.count));
		s.creditPct = d.creditPct;
		s.wantItemId = d.itemId;
		s.wantCount = d.count;
		s.routed = true;
		s.startedMs = nowMs;
		s.firstStartedMs = nowMs;
		s.phaseSinceMs = nowMs;
		s.lastHealth = bp->getHealth();
		s_tradeSessions[bot.guid] = std::move(s);
		++s_tradeCnt.requests;
		d.phase = DeliveryPhase::TRADING;
		s_fcStaleArm.erase(bot.guid);  // #473 test hook: never outlives the approach
		d.phaseSinceMs = nowMs;
		const TalkVars vars { { "%count", std::to_string(d.count) }, { "%item", itemLabel(d.itemId, d.count) }, { "%price", gpText(d.priceGp) } };
		botSay(bp, talkLine(d.mode == 1 ? "delivery_open_sell" : "delivery_open_buy", vars));
		g_logger().info("[TRADE_DELIVERY] offer bot='{}' player='{}' mode={} bundle='{}' price={} freed='{}' cap_boost={} -> await_pay", bot.name,
			d.playerName, d.mode == 1 ? "wtb" : "wts", describeItem(bundle), d.priceGp, freed, d.capBoost);
		return;
	}

	if (d.phase == DeliveryPhase::TRADING) {
		// tickTrade calls here only when no session is open, and finishTradeSession moves the record
		// to LEAVING: this is a session lost some other way.
		toLeaving("session_lost", nullptr);
		return;
	}

	// ---- LEAVING: off every screen, back home, log out ----
	// #459: "gone" means off EVERY observer's screen (real players + cast-watched bots, the §4a
	// anchor set, WAKE_VISIBLE_MARGIN wide), never "near the leave tile". A leave tile that is
	// reached while still in view, comes into view, or cannot be walked to is given up on and a
	// different, further one is picked; at kDeliveryLeaveMs the record is released regardless.
	if (bp->tradeState != TRADE_NONE) {
		g_game().internalCloseTrade(bp);
	}
	refreshAnchorsIfStale(200);
	const int64_t leaveMs = nowMs - d.phaseSinceMs;
	const bool offStrict = !wouldBeSeenByAnchor(cur, WAKE_VISIBLE_MARGIN);
	const bool capped = leaveMs > kDeliveryLeaveMs;
	// One line per finished leave: offscreen = not on any observer's screen (margin 0) when it ended.
	auto leaveLine = [&](const Delivery &rec, const char* result, const char* why, bool wentHome) {
		g_logger().info("[TRADE_DELIVERY] leave bot='{}' player='{}' outcome={} at=({},{},{}) offscreen={} leaveMs={} repicks={} viewers={} home={} -> {}{}{}", bot.name,
			rec.playerName, rec.outcome, cur.x, cur.y, cur.z, wouldBeSeenByAnchor(cur, 0) ? 0 : 1, leaveMs, rec.leaveRepicks, bp->getCastViewerCount(),
			wentHome ? 1 : 0, result, why[0] ? " why=" : "", why);
	};
	if (offStrict || (capped && !wouldBeSeenByAnchor(cur, 0))) {
		if (!capped && nowMs < d.nextLogoutMs) {
			return;
		}
		stopWalk();
		const Delivery copy = d;
		s_deliveries.erase(it);  // the record holds the bot: hibernateBot would refuse it
		bool wentHome = false;
		if (copy.home.x != 0 && bp->getCastViewerCount() == 0 && !isUnsafeWakeTile(bot, copy.home) && !wouldBeSeenByAnchor(copy.home, WAKE_VISIBLE_MARGIN)) {
			BOT_TELEPORT(bp, copy.home, true);
			bot.currentPos = copy.home;
			bot.lastPos = copy.homeLast;
			wentHome = true;
		}
		s_hibernatePath = "trade_delivery";
		if (hibernateBot(bot.guid)) {
			++s_delCnt.loggedOut;
			s_tradeRewakeHoldUntil[bot.guid] = nowMs + kDeliveryRewakeHoldMs;  // #463: no proximity re-wake churn
			g_logger().info("[TRADE_DELIVERY] logout bot='{}' player='{}' outcome={} at=({},{},{}) home={} offscreen=1 leaveMs={} repicks={} totalMs={}", bot.name,
				copy.playerName, copy.outcome, cur.x, cur.y, cur.z, wentHome ? 1 : 0, leaveMs, copy.leaveRepicks, nowMs - copy.startedMs);
			leaveLine(copy, "hibernated", capped ? "cap" : "", wentHome);
			return;
		}
		if (capped) {
			// The cap is the cap: the record goes, the normal AI and the ordinary hibernation loop
			// (which re-checks the in-view guard itself) retire the bot later.
			tradeCapRestore(bp, copy.capBoost);
			++s_delCnt.released;
			leaveLine(copy, "released", "leave_timeout_logout_refused", wentHome);
			g_logger().info("[TRADE_DELIVERY] release bot='{}' player='{}' phase=leaving why=leave_timeout offscreen={} leaveMs={} repicks={} -> normal AI", bot.name,
				copy.playerName, wouldBeSeenByAnchor(cur, 0) ? 0 : 1, leaveMs, copy.leaveRepicks);
			return;
		}
		Delivery &back = s_deliveries[bot.guid] = copy;
		back.nextLogoutMs = nowMs + kDeliveryLogoutRetryMs;
		g_logger().info("[TRADE_DELIVERY] logout refused bot='{}' at=({},{},{}) home={} (retry in {} ms)", bot.name, bot.currentPos.x, bot.currentPos.y,
			bot.currentPos.z, wentHome ? 1 : 0, kDeliveryLogoutRetryMs);
		return;
	}
	if (capped) {
		// Still on someone's screen after the cap: never keep the record (the customer, the AI).
		leaveLine(d, "released", "leave_timeout", false);
		g_logger().info("[TRADE_DELIVERY] release bot='{}' player='{}' phase=leaving why=leave_timeout offscreen=0 leaveMs={} repicks={} -> normal AI", bot.name,
			d.playerName, leaveMs, d.leaveRepicks);
		tradeCapRestore(bp, d.capBoost);
		++s_delCnt.released;
		stopWalk();
		s_deliveries.erase(it);
		return;
	}
	if (bot.fcState != FloorChangeState::NONE) {
		// #473: never ends by itself while the delivery holds the AI (see APPROACH): reset, no freeze
		++s_delCnt.fcReset;
		g_logger().info("[TRADE_DELIVERY] fc_reset bot='{}' player='{}' where=leaving fc={} at=({},{},{})", bot.name, d.playerName, static_cast<int>(bot.fcState),
			cur.x, cur.y, cur.z);
		resetFloorChange(bot);
		stopWalk();
		d.nextPlanMs = 0;
	}
	// #463: a jump while leaving (a teleport, a MoveEvent, a floor change under the bot) is exactly what
	// the walk below must never cause. Acceptance: 0 of these. #473: a move of 3+ tiles on the same
	// floor ALONG the walk the bot was given (a fast bot between two ticks) is no jump (`leaveBridge`).
	bool leaveJump = d.leaveLastMoveMs != 0 && (cur.z != d.leaveLastPos.z || cheb2(cur, d.leaveLastPos) > 2);
	if (leaveJump && cur.z == d.leaveLastPos.z) {
		std::vector<Position> mid;
		if (d.snapFrom == d.leaveLastPos && bridgeAlongWalk(d.leaveLastPos, d.snapDirs, cur, mid)) {
			leaveJump = false;
			++s_delCnt.leaveBridge;
		}
	}
	if (leaveJump) {
		++s_delCnt.leaveJump;
		g_logger().warn("[TRADE_DELIVERY] leave-jump bot='{}' player='{}' from=({},{},{}) to=({},{},{}) route={} leaveMs={}", bot.name, d.playerName,
			d.leaveLastPos.x, d.leaveLastPos.y, d.leaveLastPos.z, cur.x, cur.y, cur.z, d.leaveRoute, leaveMs);
		stopWalk();
		d.trailBroken = true;
		d.trail.clear();
		d.leaveTo = Position();
		d.nextPlanMs = 0;
	}
	if (d.leaveLastMoveMs == 0 || cur != d.leaveLastPos) {
		d.leaveLastPos = cur;
		d.leaveLastMoveMs = nowMs;
	}
	bool walking = !bp->listWalkDir.empty();
	// #463: whoever queued the walk (this planner, a desync replay, a yield step), no step ahead may be a
	// floor change, a teleport or a step-in MoveEvent cell: the Thais temple forcefield (32373,32236,7)
	// sent a leaving bot away on screen.
	if (walking
	    && (hasFloorChangeTileInPath(cur, bp->listWalkDir)
	        || botnav::anyWalkTile(cur, bp->listWalkDir, [](const Position &p) { return botIsStepTriggerCell(p); }))) {
		++s_delCnt.leaveHazard;
		g_logger().info("[TRADE_DELIVERY] leave-hazard bot='{}' player='{}' at=({},{},{}) steps={} route={} -> walk dropped", bot.name, d.playerName, cur.x,
			cur.y, cur.z, bp->listWalkDir.size(), d.leaveRoute);
		stopWalk();
		walking = false;
		d.nextPlanMs = 0;
	}
	const bool haveTile = d.leaveTo.x != 0;
	// Reasons to give the current leave tile up (we are still in view, or we would have left above).
	const char* giveUp = nullptr;
	if (haveTile) {
		if (d.leaveTo.z == cur.z && cheb2(cur, d.leaveTo) <= 1) {
			giveUp = "reached_in_view";
		} else if (nowMs - d.leaveLastMoveMs >= kDeliveryLeaveStuckMs) {
			giveUp = "stuck";
		} else if (wouldBeSeenByAnchor(d.leaveTo, WAKE_VISIBLE_MARGIN)) {
			giveUp = "tile_in_view";  // an observer walked toward it
		}
	}
	if (walking && !giveUp) {
		return;
	}
	if (giveUp) {
		d.leaveTried.push_back(d.leaveTo);
		++d.leaveRepicks;
		if (std::string_view(giveUp) == "stuck" && std::string_view(d.leaveRoute) == "retrace") {
			d.retraceOff = true;  // something stands on the way back: plan around it from here on
		}
		stopWalk();
	} else if (haveTile && nowMs < d.nextPlanMs) {
		return;  // a walk just ended short of its tile (capped, or a step refused): re-plan shortly
	}

	// #463: a leave walk is a path planned HERE, over the server's own walk test for this bot, so it is
	// both reachable and teleport-free by construction. #459 handed goToWithDoors a tile from
	// findInViewStagingTile, whose static flood passes blockers the walker cannot (the coal basins
	// round the Thais temple): the bot walked into the dead end at (32374,32232) and re-picked every 4 s.
	const int margin = WAKE_VISIBLE_MARGIN + 1 + 2 * static_cast<int>(std::min<uint32_t>(d.leaveRepicks, 4));
	// The tried tiles and a radius-2 block round each are no goal any more (they were reached in view,
	// came into view, or the walk to them stalled).
	std::unordered_set<uint64_t> blocked;
	for (const Position &t : d.leaveTried) {
		for (int32_t dx = -2; dx <= 2; ++dx) {
			for (int32_t dy = -2; dy <= 2; ++dy) {
				blocked.insert(packPosU64(Position(static_cast<uint16_t>(t.x + dx), static_cast<uint16_t>(t.y + dy), t.z)));
			}
		}
	}
	auto goalOk = [&](const Position &t) {
		return !blocked.count(packPosU64(t)) && !wouldBeSeenByAnchor(t, margin) && !isUnsafeWakeTile(bot, t);
	};
	std::vector<Position> path;  // start-exclusive, goal last
	Position goal;
	const char* route = nullptr;
	// 1. Retrace the approach: the bot walked in from an off-screen landing, so the same tiles walked
	// backwards leave by a known-good way. Stop at the first trail tile (walking back) off screen.
	if (!d.retraceOff && !d.trailBroken && !d.trail.empty()) {
		size_t k = d.trail.size();
		bool join = false;
		for (size_t i = d.trail.size(); i-- > 0;) {
			if (d.trail[i] == cur) {
				k = i;
				break;
			}
		}
		if (k == d.trail.size()) {
			// pushed / stepped aside: re-join the trail at its latest tile next to the bot
			for (size_t i = d.trail.size(); i-- > 0;) {
				if (d.trail[i].z == cur.z && cheb2(d.trail[i], cur) == 1 && leaveStepSafe(bp, cur, d.trail[i])) {
					k = i;
					join = true;
					break;
				}
			}
		}
		if (k < d.trail.size()) {
			Position prev = cur;
			if (join) {
				path.push_back(d.trail[k]);
				prev = d.trail[k];
				if (goalOk(prev)) {
					goal = prev;
				}
			}
			for (size_t i = k; goal.x == 0 && i-- > 0;) {
				if (!leaveStepSafe(bp, prev, d.trail[i])) {
					break;
				}
				path.push_back(d.trail[i]);
				prev = d.trail[i];
				if (goalOk(prev)) {
					goal = prev;
				}
			}
			if (goal.x != 0) {
				route = "retrace";
			} else {
				path.clear();
			}
		}
	}
	// 2. The nearest off-screen tile by walk steps: BFS out of the bot over leaveStepSafe (the same test
	// as every step of the walk), so the goal is reachable, and the path to it is the walk issued.
	if (!route) {
		static constexpr int32_t kOff[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };
		std::unordered_map<uint64_t, Position> parent;
		std::vector<Position> queue;
		size_t head = 0;
		parent.emplace(packPosU64(cur), cur);
		queue.push_back(cur);
		while (head < queue.size() && goal.x == 0 && parent.size() < INVIEW_STAGE_BUDGET) {
			const Position c = queue[head++];
			for (const auto &o : kOff) {
				const int32_t nx = static_cast<int32_t>(c.x) + o[0];
				const int32_t ny = static_cast<int32_t>(c.y) + o[1];
				if (nx < 1 || ny < 1 || nx > 65000 || ny > 65000) {
					continue;
				}
				const Position np(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), cur.z);
				if (cheb2(cur, np) > INVIEW_STAGE_RADIUS || parent.count(packPosU64(np)) || !leaveStepSafe(bp, c, np)) {
					continue;
				}
				parent.emplace(packPosU64(np), c);
				const auto tile = g_game().map.getTile(np);
				const auto creatures = tile ? tile->getCreatures() : nullptr;
				if (goalOk(np) && (!creatures || creatures->empty())) {
					goal = np;
					break;
				}
				queue.push_back(np);
			}
		}
		if (goal.x != 0) {
			for (Position p = goal; p != cur; p = parent[packPosU64(p)]) {
				path.push_back(p);
			}
			std::reverse(path.begin(), path.end());
			route = "walk";
		}
	}
	if (!route) {
		route = "home";  // no off-screen tile within reach on this floor: the old walk home (the cap bounds it)
		goal = d.home;
	}
	if (giveUp) {
		g_logger().info("[TRADE_DELIVERY] leave-repick bot='{}' player='{}' why={} from=({},{},{}) old=({},{},{}) new=({},{},{}) via={} margin={} repicks={} leaveMs={} steps={}",
			bot.name, d.playerName, giveUp, cur.x, cur.y, cur.z, d.leaveTo.x, d.leaveTo.y, d.leaveTo.z, goal.x, goal.y, goal.z, route, margin, d.leaveRepicks,
			leaveMs, path.size());
	} else if (!haveTile) {
		g_logger().info("[TRADE_DELIVERY] leave-plan bot='{}' player='{}' from=({},{},{}) to=({},{},{}) via={} steps={} trail={} bridges={} margin={}", bot.name,
			d.playerName, cur.x, cur.y, cur.z, goal.x, goal.y, goal.z, route, path.size(), d.trailBroken ? -1 : static_cast<int64_t>(d.trail.size()),
			d.trailBridges, margin);
	}
	if (!haveTile || giveUp) {
		++(route[0] == 'r' ? s_delCnt.leaveRetrace : route[0] == 'w' ? s_delCnt.leaveWalk : s_delCnt.leaveHome);
	}
	if (!haveTile || giveUp || d.leaveTo != goal) {
		d.leaveLastMoveMs = nowMs;  // a fresh goal gets the full stuck window
	}
	d.leaveTo = goal;
	d.leaveRoute = route;
	d.nextPlanMs = nowMs + kDeliveryLeaveRetryMs;
	if (!path.empty()) {
		std::vector<Direction> dirs;
		botPathToDirs(cur, path, dirs);
		botnav::keepFirstSteps(dirs, kDeliveryLeaveMaxSteps);
		issueAutoWalk(bot, bp, dirs);  // no leisure pause: a queued replay would start from a stale tile
		return;
	}
	// Same floor only, as before (a cross-floor leave would need the scoped planner, whose caller
	// set is kept small on purpose); a bot with no same-floor exit is released at the cap.
	if (d.leaveTo.x == 0 || d.leaveTo.z != cur.z || cheb2(cur, d.leaveTo) == 0) {
		return;
	}
	if (!goToWithDoors(bot, d.leaveTo, 0)) {
		// No path: give the tile up after a short pause (not on the next tick).
		d.leaveLastMoveMs = nowMs - kDeliveryLeaveStuckMs + kDeliveryLeaveRetryMs;
	}
}

// Engine-wide housekeeping, once a second: sessions whose bot left the awake set (deactivated,
// hibernated by a path that skipped endTradeForBot, reloaded) and the credit / rate maps.
void BotEngine::tickTradeSweep(int64_t nowMs) {
	if (!s_routerPending.empty() || !s_routerHolds.empty()) {
		tickTradeRouter(nowMs);  // #72: answers after their typing delay, hold expiry (every tick)
	}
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
	// #450: deliveries whose bot left the awake set by a path that skipped endTradeForBot
	if (!s_deliveries.empty()) {
		std::vector<uint32_t> stale;
		for (const auto &[guid, d] : s_deliveries) {
			const auto idx = guidToIndex_.find(guid);
			if (idx == guidToIndex_.end() || !bots_[idx->second].active || bots_[idx->second].hibernated || !bots_[idx->second].getPlayer()) {
				stale.push_back(guid);
			}
		}
		for (const uint32_t guid : stale) {
			if (const auto idx = guidToIndex_.find(guid); idx != guidToIndex_.end()) {
				endTradeForBot(bots_[idx->second], "bot_inactive");
			} else {
				s_deliveries.erase(guid);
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
		std::erase_if(s_routerCooldown, [nowMs](const auto &kv) { return kv.second < nowMs; });
		std::erase_if(s_routerRate, [nowMs](const auto &kv) { return nowMs - kv.second.lastMs > 3600 * 1000; });
		if (s_pairTrades.size() > kCreditCap) {
			s_pairTrades.clear();  // a courtesy cap, like credit: in memory, never a balance
		}
	}
}

// ============================================================================
// /cavebot trade [status|on|off|table <id,id,...> [bots]]
// ============================================================================

std::string BotEngine::tradeCommand(const std::string &argsIn) {
	std::string args = argsIn;
	tradeCatalogIntent(0);  // #461: test hooks (deliver, parse, hear) resolve names like the router
	while (!args.empty() && args.front() == ' ') {
		args.erase(args.begin());
	}
	if (args == "on" || args == "off") {
		s_tradeOn = args == "on";
		g_logger().info("[BOT_TRADE] switch {}", args);
		return fmt::format("[BOT_TRADE] trading {}", args);
	}
	// #71/#72 runtime switches (reset to config.lua at every engine load)
	const std::array<std::pair<const char*, bool*>, 3> kSwitches { { { "chat", &s_tradeChatOn }, { "router", &s_routerOn }, { "scamcall", &s_scamCallOn } } };
	for (const auto &[name, flag] : kSwitches) {
		const std::string head = std::string(name) + " ";
		if (args == head + "on" || args == head + "off") {
			*flag = args.ends_with("on");
			g_logger().info("[BOT_TRADE] switch {} {}", name, *flag ? "on" : "off");
			return fmt::format("[BOT_TRADE] {} {}", name, *flag ? "on" : "off");
		}
	}
	// #72 hook + test hook: `hear <channel> <#playerId|player name>;<text>`. The game.cpp public
	// channel hook passes `#<id>`; channel 0 = a local say (trade talk first, then the router).
	if (args.rfind("hear ", 0) == 0) {
		const std::string rest = args.substr(5);
		const size_t sp = rest.find(' ');
		const size_t semi = rest.find(';');
		if (sp == std::string::npos || semi == std::string::npos || semi < sp) {
			return "usage: trade hear <channel> <#playerId|name>;<text>";
		}
		const auto channel = static_cast<uint16_t>(std::atoi(rest.substr(0, sp).c_str()));
		const std::string who = rest.substr(sp + 1, semi - sp - 1);
		const std::string text = rest.substr(semi + 1);
		std::shared_ptr<Player> player = who.starts_with("#") ? g_game().getPlayerByID(static_cast<uint32_t>(std::strtoul(who.c_str() + 1, nullptr, 10)))
		                                                        : g_game().getPlayerByName(who);
		if (!player) {
			return "[BOT_TRADE] hear: no such player online";
		}
		if (channel == 0) {
			// #450: a local say is only ever open-trade talk; the router hears Advertising (5) only
			return tradeHearPartner(player->getID(), text, 0) ? "[BOT_TRADE] hear: trade talk" : "[BOT_TRADE] hear: not trade talk (local says are never routed)";
		}
		// #451: this is also the World Chat entry for team-finding ("lf ek, ed"). It goes first because
		// the router's buy words include "lf"/"need"/"looking for"; a line with a vocation is LFG, one
		// without ("lf boh", "need 100 sd") falls through to the router as before.
		if (channel != 0 && !player->isBotPlayer() && lfgHear(player->getID(), channel, text)) {
			return "[BOT_TRADE] hear: lfg (see [LFG])";
		}
		return tradeRouterHear(player->getID(), channel, text) ? "[BOT_TRADE] hear: routed" : "[BOT_TRADE] hear: no route (see [TRADE_ROUTER])";
	}
	// #450 test hooks (names split on ';'):
	//   deliver <bot>;<player>;<wtb|wts>;<item name|id>;<count>  a delivery from that sleeping bot (a pinned
	//       one too) without the router: catalog, budgets, pair limit and every safety gate still apply
	//   pm <bot>;<player>;<text>      the player's PM to that bot (the deal / delivery follow-ups)
	//   deliveries                     every delivery in flight
	//   pairs <bot>;<player> | pairreset <bot>;<player>|all   the botTradePairLimit counter
	//   fcstale <bot>[;approach[;N]]   #473: set a stale floor-change state (VERIFYING) on that bot, as a
	//       hibernation can leave it (`;approach;N`: on its next N approach ticks instead); a delivery must
	//       log `fc_reset` and walk on (N ticks with no step for 10 s: `outcome=fc_stuck`)
	//   proxwake <bot>                 #473: a plain proximity wake offer for that sleeping bot (a quote hold
	//       must refuse it: `hold_wake`)
	if (args.rfind("deliver ", 0) == 0 || args.rfind("pm ", 0) == 0 || args.rfind("pairs ", 0) == 0 || args.rfind("pairreset ", 0) == 0
	    || args.rfind("fcstale ", 0) == 0 || args.rfind("proxwake ", 0) == 0) {
		const std::string verb = args.substr(0, args.find(' '));
		std::vector<std::string> parts;
		{
			const std::string rest = args.substr(verb.size() + 1);
			size_t st = 0;
			while (st <= rest.size()) {
				size_t e = rest.find_first_of(";|", st);
				if (e == std::string::npos) {
					e = rest.size();
				}
				parts.push_back(botCsvTrim(rest.substr(st, e - st)));
				st = e + 1;
			}
		}
		auto findBot = [&](const std::string &n) -> BotState* {
			for (auto &b : bots_) {
				if (strcasecmp(b.name.c_str(), n.c_str()) == 0) {
					return &b;
				}
			}
			return nullptr;
		};
		if (verb == "pairreset" && !parts.empty() && parts[0] == "all") {
			const size_t n = s_pairTrades.size();
			s_pairTrades.clear();
			g_logger().info("[TRADE_DELIVERY] pairreset all -> {} cleared", n);
			return fmt::format("[TRADE_DELIVERY] pairreset all: {} pairs cleared", n);
		}
		if (verb == "fcstale" || verb == "proxwake") {
			BotState* t = parts.empty() ? nullptr : findBot(parts[0]);
			if (!t) {
				return fmt::format("[TRADE_DELIVERY] {}: '{}' is not a registered bot", verb, parts.empty() ? std::string() : parts[0]);
			}
			if (verb == "fcstale" && parts.size() >= 2 && parts[1] == "approach") {
				const uint32_t n = parts.size() >= 3 ? static_cast<uint32_t>(std::clamp(std::atoi(parts[2].c_str()), 1, 600)) : 1;
				s_fcStaleArm[t->guid] = n;
				g_logger().info("[TRADE_DELIVERY] fcstale bot='{}' armed approach ticks={} (test)", t->name, n);
				return fmt::format("[TRADE_DELIVERY] fcstale: '{}' armed for {} approach tick(s)", t->name, n);
			}
			if (verb == "fcstale") {
				t->fcState = FloorChangeState::VERIFYING;
				g_logger().info("[TRADE_DELIVERY] fcstale bot='{}' hibernated={} delivery={} -> fc=4 (test)", t->name, t->hibernated ? 1 : 0,
					s_deliveries.contains(t->guid) ? 1 : 0);
				return fmt::format("[TRADE_DELIVERY] fcstale: '{}' fc=VERIFYING (hibernated={})", t->name, t->hibernated ? 1 : 0);
			}
			if (!t->hibernated) {
				return fmt::format("[TRADE_DELIVERY] proxwake: '{}' is awake", t->name);
			}
			s_proximityWake = true;  // the plain ambient offer: no force, no roam / cascade / test bypass
			const bool woke = wakeBot(t->guid);
			g_logger().info("[TRADE_DELIVERY] proxwake bot='{}' -> {} (test)", t->name, woke ? "woken" : "refused");
			return fmt::format("[TRADE_DELIVERY] proxwake: '{}' {}", t->name, woke ? "woken" : "refused (see hold_wake / [WAKEPROX])");
		}
		if (parts.size() < 2) {
			return "usage: trade deliver <bot>;<player>;<wtb|wts>;<item>;<count> | trade pm <bot>;<player>;<text> | trade pairs|pairreset <bot>;<player> | trade pairreset all"
			       " | trade fcstale <bot> | trade proxwake <bot>";
		}
		BotState* b = findBot(parts[0]);
		if (!b) {
			return fmt::format("[TRADE_DELIVERY] '{}' is not a registered bot", parts[0]);
		}
		const auto player = g_game().getPlayerByName(parts[1]);
		if (verb == "pairs" || verb == "pairreset") {
			uint32_t pguid = player ? player->getGUID() : 0;
			if (!player) {
				return fmt::format("[TRADE_DELIVERY] player '{}' is not online", parts[1]);
			}
			const uint64_t k = pairKey(b->guid, pguid);
			if (verb == "pairreset") {
				s_pairTrades.erase(k);
				g_logger().info("[TRADE_DELIVERY] pairreset bot='{}' player='{}'", b->name, player->getName());
			}
			const auto it = s_pairTrades.find(k);
			return fmt::format("[TRADE_DELIVERY] pairs bot='{}' player='{}' trades={} limit={}", b->name, player->getName(), it == s_pairTrades.end() ? 0 : it->second, pairLimit());
		}
		if (!player) {
			return fmt::format("[TRADE_DELIVERY] player '{}' is not online", parts[1]);
		}
		if (verb == "pm") {
			if (parts.size() < 3) {
				return "usage: trade pm <bot>;<player>;<text>";
			}
			return tradeHearPm(b->guid, player->getID(), parts[2]) ? "[TRADE_DELIVERY] pm: consumed (see [TRADE_ROUTER] / [BOT_TRADE])" : "[TRADE_DELIVERY] pm: not a trade line";
		}
		if (parts.size() < 5) {
			return "usage: trade deliver <bot>;<player>;<wtb|wts>;<item name|id>;<count>";
		}
		const uint8_t mode = parts[2] == "wtb" ? 1 : (parts[2] == "wts" ? 2 : 0);
		uint16_t itemId = 0;
		if (isAllDigits(parts[3])) {
			itemId = static_cast<uint16_t>(std::atoi(parts[3].c_str()));
		} else {
			itemId = itemIdForName(asLowerCaseString(parts[3]));
		}
		const auto count = static_cast<uint16_t>(std::clamp(std::atoi(parts[4].c_str()), 0, 65535));
		if (mode == 0 || itemId == 0 || Item::items[itemId].id == 0) {
			return "[TRADE_DELIVERY] deliver: mode must be wtb|wts and the item must exist";
		}
		const int32_t intent = tradeCatalogIntent(itemId);
		if (intent < 0 || (mode == 1 && intent == 2) || (mode == 2 && intent == 1)) {
			return fmt::format("[TRADE_DELIVERY] deliver: '{}' is not in the advertising catalog for a {} (intent={})", Item::items[itemId].name, parts[2], intent);
		}
		const int32_t credit = creditPctFor(b->guid, player->getGUID(), OTSYS_TIME());
		const int64_t unit = mode == 1 ? unitSellQuote(b->guid, itemId, credit) : unitBuyQuote(b->guid, itemId, credit);
		std::string why;
		if (!startTradeDelivery(*b, player->getID(), mode, itemId, count, unit, credit, "deliver", why)) {
			return fmt::format("[TRADE_DELIVERY] deliver: refused why={}", why);
		}
		return fmt::format("[TRADE_DELIVERY] deliver: '{}' is coming to '{}' with {}x {} for {} gp (unit {})", b->name, player->getName(), count,
			Item::items[itemId].name, unit * count, unit);
	}
	if (args == "deliveries") {
		const int64_t nowMs = OTSYS_TIME();
		std::string out = fmt::format("[TRADE_DELIVERY] in_flight={} started={} wake_failed={} arrived={} done={} scammer={} failed={} logged_out={} released={} pair_limit={} limit={} "
		                              "leave_plans=retrace:{},walk:{},home:{} leave_hazard={} leave_jump={} rewake_held={} "
		                              "fc_reset={} fc_stuck={} hold_wake={} awake_accept={} trail_bridge={} trail_break={} leave_bridge={}",
			s_deliveries.size(), s_delCnt.started, s_delCnt.wakeFailed, s_delCnt.arrived, s_delCnt.done, s_delCnt.scammer, s_delCnt.failed,
			s_delCnt.loggedOut, s_delCnt.released, s_negCnt.pairLimit, pairLimit(), s_delCnt.leaveRetrace, s_delCnt.leaveWalk, s_delCnt.leaveHome,
			s_delCnt.leaveHazard, s_delCnt.leaveJump, s_tradeRewakeHeld, s_delCnt.fcReset, s_delCnt.fcStuck, s_delCnt.holdWake, s_delCnt.awakeAccept,
			s_delCnt.trailBridge, s_delCnt.trailBreak, s_delCnt.leaveBridge);
		for (const auto &[guid, d] : s_deliveries) {
			const BotState* b = getBotState(guid);
			out += fmt::format("\n  '{}' -> '{}' {} {}x{} price={} phase={} forS={} outcome={}", b ? b->name : std::to_string(guid), d.playerName,
				d.mode == 1 ? "wtb" : "wts", d.count, d.itemId, d.priceGp, deliveryPhaseName(d.phase), (nowMs - d.phaseSinceMs) / 1000,
				d.outcome.empty() ? "-" : d.outcome);
		}
		for (const auto &[guid, h] : s_routerHolds) {
			const BotState* b = getBotState(guid);
			out += fmt::format("\n  deal '{}' -> '{}' {} {}x{} unit={} leftS={}", b ? b->name : std::to_string(guid), h.playerName, h.mode == 1 ? "wtb" : "wts",
				h.count, h.itemId, h.unit, std::max<int64_t>(0, h.untilMs - nowMs) / 1000);
		}
		return out;
	}
	// Round 13 regression table: `parsecheck` runs the chat lines that went wrong live (and their
	// neighbours) through the talk parser and the reply wording, one journal line per case.
	if (args == "parsecheck") {
		struct Case {
			const char* text;
			bool request;
			int32_t count;  // -1 = any
			uint16_t item;  // 0 = none expected; 0xFFFF = some item; 0xFFFE = not checked
		};
		static const std::array<Case, 20> kCases { {
			{ "I'm level 50", false, -1, 0xFFFE },
			{ "Im level 50", false, -1, 0xFFFE },
			{ "lvl 50", false, -1, 0xFFFE },
			{ "lvl 50 pls", false, 0, 0 },
			{ "I have 100 hp", false, -1, 0xFFFF },
			{ "50k?", false, 0, 0 },
			{ "my ml is 80", false, -1, 0xFFFE },
			{ "I'm 25 years old", false, -1, 0xFFFE },
			{ "5", true, 5, 0 },
			{ "5x", true, 5, 0 },
			{ "give me 5", true, 5, 0 },
			{ "5 more", true, 5, 0 },
			{ "how much for 5", true, 5, 0 },
			{ "I'll take 3", true, 3, 0 },
			{ "2 great health potion", true, 2, 239 },
			{ "100 hp", true, 100, 0xFFFF },
			{ "I'm level 50, give me 5 gmp", true, 5, 0xFFFF },
			{ "2 brass legs", true, 2, 3372 },
			{ "soft boots", true, -1, 6529 },
			{ "all", true, -1, 0 },
		} };
		int32_t pass = 0;
		std::string fails;
		for (const auto &c : kCases) {
			const TalkIntent in = parseTalk(c.text);
			const bool ok = in.request == c.request && (c.count < 0 || in.count == c.count)
				&& (c.item == 0xFFFE || (c.item == 0xFFFF ? in.itemId != 0 : in.itemId == c.item));
			pass += ok ? 1 : 0;
			g_logger().info("[BOT_TRADE] parsecheck '{}' -> request={} chatter={} count={} number={} item={} {}", c.text, in.request ? 1 : 0,
				in.chatter ? 1 : 0, in.count, in.number, in.itemId, ok ? "PASS" : "FAIL");
			if (!ok) {
				fails += fmt::format(" '{}'", c.text);
			}
		}
		// #441: "I'm level 50" in an open trade logs `-> chatter` (chatter with a number, although no count)
		{
			const TalkIntent in = parseTalk("I'm level 50");
			const bool ok = in.chatter && !in.request && in.count == 0 && in.number == 50;
			pass += ok ? 1 : 0;
			g_logger().info("[BOT_TRADE] parsecheck chatter-log 'I'm level 50' -> chatter={} count={} number={} {}", in.chatter ? 1 : 0, in.count,
				in.number, ok ? "PASS" : "FAIL");
			if (!ok) {
				fails += " chatter-log";
			}
		}
		// wording: plurals and %them agreement
		struct Label {
			uint16_t id;
			int64_t count;
			const char* want;
		};
		static const std::array<Label, 6> kLabels { {
			{ 3372, 2, "brass legs" },
			{ 239, 1, "great health potion" },
			{ 239, 2, "great health potions" },
			{ 6529, 2, "pairs of soft boots" },
			{ 3492, 3, "worms" },
			{ 3607, 4, "cheese" },
		} };
		const int32_t total = static_cast<int32_t>(kCases.size() + 1 + kLabels.size() + 2);
		for (const auto &l : kLabels) {
			const std::string got = itemLabel(l.id, l.count);
			const bool ok = got == l.want;
			pass += ok ? 1 : 0;
			g_logger().info("[BOT_TRADE] parsecheck label {}x{} -> '{}' {}", l.count, l.id, got, ok ? "PASS" : "FAIL");
			if (!ok) {
				fails += fmt::format(" label:{}x{}='{}'", l.count, l.id, got);
			}
		}
		for (const int32_t n : { 1, 2 }) {
			const std::string got = talkLine("only_have", { { "%count", std::to_string(n) }, { "%item", itemLabel(239, n) }, { "%price", "1gp" } });
			const bool ok = got.find(n == 1 ? " them" : " it") == std::string::npos && got.find("%them") == std::string::npos && !got.empty();
			pass += ok ? 1 : 0;
			g_logger().info("[BOT_TRADE] parsecheck only_have count={} -> '{}' {}", n, got, ok ? "PASS" : "FAIL");
			if (!ok) {
				fails += fmt::format(" only_have:{}", n);
			}
		}
		return fmt::format("[BOT_TRADE] parsecheck pass={}/{}{}{}", pass, total, fails.empty() ? "" : " FAIL:", fails);
	}
	// #71/#72 parser check: `parse <text>` -> what the talk and router parsers read
	if (args.rfind("parse ", 0) == 0) {
		const std::string text = args.substr(6);
		const TalkIntent in = parseTalk(text);
		const RouterIntent ri = parseRouter(text);
		return fmt::format("[BOT_TRADE] parse talk: item={} '{}' count={} number={} request={} chatter={} all={} yes={} no={} cancel={} price={} stock={} where={} | router: mode={} item={} '{}' count={}",
			in.itemId, in.itemId ? Item::items[in.itemId].name : std::string("-"), in.count, in.number, in.request ? 1 : 0, in.chatter ? 1 : 0, in.all ? 1 : 0, in.yes ? 1 : 0, in.no ? 1 : 0,
			in.cancel ? 1 : 0, in.price ? 1 : 0, in.stock ? 1 : 0, in.where ? 1 : 0, ri.mode == 1 ? "wtb" : (ri.mode == 2 ? "wts" : "-"), ri.itemId,
			ri.itemId ? Item::items[ri.itemId].name : std::string("-"), ri.count);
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
		return "usage: trade [status|on|off|table <itemId,itemId,...> [bots]|chat on|off|router on|off|scamcall on|off"
		       "|hear <chan> <#id|name>;<text>|parse <text>|parsecheck|deliver <bot>;<player>;<wtb|wts>;<item>;<count>|pm <bot>;<player>;<text>"
		       "|deliveries|pairs <bot>;<player>|pairreset <bot>;<player>|all]";
	}
	return fmt::format("[BOT_TRADE] on={} sessions={} requests={} done={} cancelled={} refused={} gold_in={} gold_out={} change={}/{} "
	                   "refs={} credit_pairs={} band buy<={}% sell>={}% | chat={} talk={} reoffers={} strikes={} scammer_calls={} "
	                   "| router=adv:{} heard={} pm={} none={} deals={} pending={} scamcall={} talk_file={} "
	                   "| delivery in_flight={} started={} done={} scammer={} failed={} logged_out={} released={} pair_limit={}/{}",
		s_tradeOn ? 1 : 0, s_tradeSessions.size(), s_tradeCnt.requests, s_tradeCnt.done, s_tradeCnt.cancelled, s_tradeCnt.refused,
		s_tradeCnt.goldIn, s_tradeCnt.goldOut, s_tradeCnt.changeGp, s_tradeCnt.changeTrades, s_tradeRef.size(), s_tradeCredit.size(), bandBuyCeilPct(), bandSellFloorPct(),
		s_tradeChatOn ? 1 : 0, s_negCnt.talk, s_negCnt.reoffers, s_negCnt.strikes, s_negCnt.scammers,
		s_routerOn ? 1 : 0, s_negCnt.routerHeard, s_negCnt.routerPm, s_negCnt.routerNone,
		s_routerHolds.size(), s_routerPending.size(), s_scamCallOn ? 1 : 0, s_talk.loaded ? 1 : 0,
		s_deliveries.size(), s_delCnt.started, s_delCnt.done, s_delCnt.scammer, s_delCnt.failed, s_delCnt.loggedOut, s_delCnt.released,
		s_negCnt.pairLimit, pairLimit());
}
