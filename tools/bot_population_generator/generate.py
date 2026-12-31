# NOTE (public tree): a maintainer tool of the development repository. It reads or writes the numbered
# SQL parts (database/bots/NN_*.sql); this public tree ships them merged into database/bots/crystal_bots.sql
# (one `-- part NN_name.sql` section each), so the paths below do not exist here.
"""Bot Population Generator — emits a MySQL migration SQL that wipes the bot
account and re-inserts 997 fresh bot characters with deterministic but
distribution-aware level / vocation / town / name assignment.

Design:
- TOTAL_BOTS=997 is prime, picked so any plausible config value yields a
  non-trivial stride.
- Vocation + town are assigned via a SHUFFLED balanced sequence (Fisher-Yates
  with a fixed seed). Periodic assignment + integer-stride picking aliased
  catastrophically at target values where target * 4 ~ total (e.g. target=249
  collapsed to 100% sorcerers). Pre-shuffling guarantees ~uniform sampling
  for any target.
- Level distribution stays tiered by index range — wide tiers survive any
  stride, and we preserve the original 200-bot level shape scaled 5x.
- Names: character-level trigram Markov chain seeded from otservbr-npc.xml +
  the existing 200 bot first/last name pools. Generates ~1500 candidates,
  dedupes against itself and the corpus, builds 997 unique first+last combos.
- Bot equipment / imbuements / spells are runtime-applied by bot_engine.cpp and
  bot_system.lua on first activation — no per-bot DB seeding here.
- Visual identity (mount/outfit/colors): every bot owns the FULL catalog of
  mounts (235) and outfits (248 with all addons), seeded via player_storage.
  Initial looktype/addons/mount/colors are picked per-bot from a deterministic
  RNG keyed by bot id. The runtime engine reshuffles these on every server
  restart (see BOT_LIVENESS_PACK.md Phase C.1).

Run (Canary datapack: data-otservbr-global/world/otservbr-npc.xml; Crystal Server:
data-global/world/world-npc.xml plus --world-id N, which writes `players.world_id` and scopes
the wipe to that world):
    python tools/bot_population_generator/generate.py \\
        --npc-xml data-global/world/world-npc.xml --world-id 1 \\
        --outfits-xml data/XML/outfits.xml \\
        --mounts-xml data/XML/mounts.xml \\
        --out tools/bot_population_generator/bot_population_setup.sql
"""

from __future__ import annotations

import argparse
import math
import random
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # tools/
import dbguard  # noqa: E402


def sql_test_db_guard() -> list[str]:
    """#266: SQL that aborts the mysql client (no --force) unless the session database is a
    tools/dbguard.py test DB: a refused PREPARE references a table that cannot exist."""
    allowed = ", ".join(f"'{d}'" for d in sorted(dbguard.TEST_DBS))
    return [
        "-- #266 guard: refuse anything but an allowlisted test DB (tools/dbguard.py TEST_DBS); on any",
        "-- other database (the live 15.00 `canary` above all) the PREPARE fails and mysql stops here.",
        f"SET @bot_db_guard := IF(DATABASE() IN ({allowed}), 'DO 0',",
        "    'SELECT * FROM `REFUSED_266_not_an_allowlisted_test_database`');",
        "PREPARE bot_db_guard_stmt FROM @bot_db_guard;",
        "EXECUTE bot_db_guard_stmt;",
        "DEALLOCATE PREPARE bot_db_guard_stmt;",
    ]

# Bot population sizing — prime so stratified picker never aliases periodic
# voc/town assignment for any plausible target ≤ TOTAL_BOTS.
TOTAL_BOTS = 997
BOT_ACCOUNT_ID = 65000
BOT_ID_START = 65001

# Multi-world core (Crystal Server): the world the population belongs to. None = single-world
# schema (Canary, no `world_id` column). Set from --world-id.
WORLD_ID: int | None = None

# IDs in the bot range that are already in use by non-bot characters
# (admin/test accounts). The generator skips these when allocating bot IDs so
# we never collide. Verify with:
#   SELECT id FROM players WHERE id BETWEEN 65001 AND 67000 AND account_id != 65000
RESERVED_IDS = {65201, 65202, 65203, 65204, 65205, 65206, 65207}

# 14 major towns: Sandhill, Carlin, Thais, Venore, Ab'Dendriel, Kazordoon,
# Ankrahmun, Liberty Bay, Port Hope, Yalahar, Farmine, Edron, Darashia, Svargrond
TOWN_IDS = [5, 6, 7, 8, 9, 10, 11, 13, 14, 15, 16, 17, 20, 22]

# Levels assigned by index range (kept as widespread tiers so a stratified
# stride from any target still samples each tier proportionally).
#
# 2026-06-19 reshape: skew the population high (user request — "not enough
# bots level 500+"). Was ~60% at level 8-100 / ~7% at 500+.
# 2026-12-08 reshape (#476): max level 1200 -> 1800, and 900-1699 goes from
# 148 bots (15%) to 310 (31%). The bots come out of 100-899 (1100 levels of
# mid content keep 610 bots); level 8-99 keeps its 50. Applied in place by
# database/bots/28_bot_level_redistribution_1800.sql (--emit-update).
# Index ranges are contiguous and cover 0..TOTAL_BOTS-1; within a tier the
# level rises linearly with the index from lvl_lo to lvl_hi.
# NOTE: the forge tiers in bot_data.cpp::botForgeTierForLevel are a separate
# level->tier map (<100:0 <250:1 <375:2 <600:3 <800:4 <1050:5 else 6); the
# tier column below is what those bands give.
#   idx        count  level        forge tier
LEVEL_TIERS = [
    (0,   49,  8,    99  ),  # 50 bots   level 8-99      tier 0
    (50,  179, 100,  249 ),  # 130 bots  level 100-249   tier 1
    (180, 369, 250,  499 ),  # 190 bots  level 250-499   tier 2-3
    (370, 519, 500,  699 ),  # 150 bots  level 500-699   tier 3-4
    (520, 659, 700,  899 ),  # 140 bots  level 700-899   tier 4-5
    (660, 769, 900,  1099),  # 110 bots  level 900-1099  tier 5-6
    (770, 859, 1100, 1299),  # 90 bots   level 1100-1299 tier 6
    (860, 919, 1300, 1499),  # 60 bots   level 1300-1499 tier 6
    (920, 969, 1500, 1699),  # 50 bots   level 1500-1699 tier 6
    (970, 996, 1700, 1800),  # 27 bots   level 1700-1800 tier 6
]

# Level bands of the before/after histogram --emit-update prints (#476).
HIST_BANDS = [(0, 99), (100, 249), (250, 499), (500, 699), (700, 899), (900, 1099),
              (1100, 1299), (1300, 1499), (1500, 1699), (1700, 10**6)]


# ---------------------------------------------------------------------------
# Corpus extraction
# ---------------------------------------------------------------------------

# Existing 200-bot first/last names — match the prior SQL stored procedure so
# the Markov corpus carries the same "fantasy" register.
#
# WARNING (2026-08-05): these lists no longer describe the live population. The 997 bots
# were renamed by `database/bots/19_bot_rename.sql`; the authoritative name list is now
# `bot_roster_updated.tsv` (new_name column), mirrored into `database/bots/02_players.sql`.
# A `--out bot_population_setup.sql` reseed regenerates names from THESE lists and will
# therefore produce the old `Aldric Steelarm`-style names again. That is only correct if
# you genuinely intend a brand-new population — never as a way to refresh the current one.
# For an in-place edit of the live population, use --emit-update or a targeted migration.
LEGACY_FIRST_NAMES = [
    "Aldric", "Lyra", "Theron", "Isolde", "Magnus",
    "Freya", "Ragnar", "Astrid", "Cedric", "Elara",
    "Finn", "Gwen", "Henrik", "Isla", "Jorik",
    "Keira", "Leander", "Mira", "Nikolai", "Ophelia",
]
LEGACY_LAST_NAMES = [
    "Steelarm", "Mistwalker", "Shadowbane", "Ironforge", "Stormwind",
    "Dawnbringer", "Nightwhisper", "Flamecrest", "Frostborn", "Stoneguard",
]

# Names matching these patterns are descriptive NPCs ("A Bearded Woman",
# "Captain Fearless"), not proper personal names — exclude from the corpus.
_DESCRIPTIVE_PREFIX = re.compile(r"^(A|The|An|Sir|Lady|Lord|Captain|Master|Mister|Mrs|Miss|Doctor|Father|Mother|Brother|Sister|Chief|King|Queen|Prince|Princess|Baron|Count|Duke|Madam|Mr|St|Saint|Old|Young|Dead|Crazy|Mad|Drunken|Insane|Stout)\b", re.I)
_HAS_NUMBER = re.compile(r"\d")
_HAS_PAREN = re.compile(r"[()]")
_VALID_NAME = re.compile(r"^[A-Z][a-z]+(?:[A-Z][a-z]+)?$")  # CamelCase or single capitalized word


def load_npc_names(npc_xml_path: Path) -> list[str]:
    """Extract proper-name candidates from otservbr-npc.xml."""
    tree = ET.parse(npc_xml_path)
    raw = set()
    for npc in tree.iter("npc"):
        n = npc.get("name")
        if n:
            raw.add(n.strip())

    keep = []
    for n in raw:
        if _DESCRIPTIVE_PREFIX.match(n):
            continue
        if _HAS_NUMBER.search(n) or _HAS_PAREN.search(n):
            continue
        # Split multi-word NPC names into individual tokens — each capitalized
        # alpha word becomes a corpus entry if it looks like a proper noun.
        for token in n.split():
            if _VALID_NAME.match(token) and 3 <= len(token) <= 12:
                keep.append(token)
    return sorted(set(keep))


# ---------------------------------------------------------------------------
# Trigram Markov name generator
# ---------------------------------------------------------------------------

_START = "^"
_END = "$"


def build_trigram_table(words: list[str]) -> dict[str, list[str]]:
    """Build a char-trigram next-char distribution from the corpus."""
    table: dict[str, list[str]] = {}
    for word in words:
        padded = _START + _START + word.lower() + _END
        for i in range(len(padded) - 2):
            key = padded[i:i + 2]
            nxt = padded[i + 2]
            table.setdefault(key, []).append(nxt)
    return table


def generate_name(table: dict[str, list[str]], rng: random.Random,
                  min_len: int = 4, max_len: int = 10) -> str | None:
    """Roll one name from the trigram table. Returns None on rejection."""
    out = []
    key = _START + _START
    for _ in range(max_len + 2):
        choices = table.get(key)
        if not choices:
            return None
        nxt = rng.choice(choices)
        if nxt == _END:
            break
        out.append(nxt)
        key = key[1] + nxt
    if len(out) < min_len:
        return None
    return out[0].upper() + "".join(out[1:])


def generate_unique_names(table: dict[str, list[str]], rng: random.Random,
                          n: int, corpus: set[str], min_len=4, max_len=10,
                          max_attempts: int = 50_000) -> list[str]:
    """Generate n distinct names not present in the source corpus."""
    seen: set[str] = set()
    out: list[str] = []
    attempts = 0
    while len(out) < n and attempts < max_attempts:
        attempts += 1
        name = generate_name(table, rng, min_len, max_len)
        if name is None:
            continue
        low = name.lower()
        if low in seen:
            continue
        # Reject generated names that exactly match a corpus name — keeps
        # the bot roster visually distinct from NPCs.
        if low in corpus:
            continue
        seen.add(low)
        out.append(name)
    if len(out) < n:
        raise RuntimeError(f"Markov generator exhausted: got {len(out)} of {n} requested")
    return out


# ---------------------------------------------------------------------------
# Bot row computation (levels / vocation / town / look / skills)
# ---------------------------------------------------------------------------

def level_for_index(i: int) -> int:
    for lo, hi, lvl_lo, lvl_hi in LEVEL_TIERS:
        if lo <= i <= hi:
            if lvl_lo == lvl_hi:
                return lvl_lo
            span = hi - lo
            return lvl_lo + math.floor((i - lo) * (lvl_hi - lvl_lo) / max(1, span))
    raise ValueError(f"No tier covers index {i}; check LEVEL_TIERS")


# Base vocations a bot can have (monk = 9, the unpromoted monk's vocation id; the engine
# derives it from the vocation id too, never from the server's baseid, which is 5 on Crystal).
BASE_VOCS = (1, 2, 3, 4, 9)


def base_vocation(voc: int) -> int:
    """Base vocation of a live `vocation` value: 5-8 -> 1-4, monk 9/10 -> 9."""
    if voc in (9, 10):
        return 9
    return ((voc - 1) % 4) + 1


def build_voc_assignment(total: int, rng: random.Random) -> list[int]:
    """Pre-shuffled vocation list — exactly ceil(total/5) of each base
    vocation (#197: monks included), then Fisher-Yates shuffled. Stratified
    picking at any stride samples roughly uniformly because the underlying
    sequence has no period."""
    per_voc = (total + len(BASE_VOCS) - 1) // len(BASE_VOCS)  # ceil — at total=997 -> 200x4 + 197
    seq = []
    for voc in BASE_VOCS:
        seq.extend([voc] * per_voc)
    seq = seq[:total]
    rng.shuffle(seq)
    return seq


def build_town_assignment(total: int, rng: random.Random) -> list[int]:
    """Pre-shuffled town list — ceil(total/14) of each, Fisher-Yates shuffled."""
    per_town = (total + len(TOWN_IDS) - 1) // len(TOWN_IDS)
    seq = []
    for town in TOWN_IDS:
        seq.extend([town] * per_town)
    seq = seq[:total]
    rng.shuffle(seq)
    return seq


def vocation_id(base_voc: int, level: int) -> int:
    """Apply promotion at level >= 20 (monk 9 -> exalted monk 10, not 13)."""
    if base_voc == 9:
        return 10 if level >= 20 else 9
    return base_voc + 4 if level >= 20 else base_voc


def health_mana_cap(base_voc: int, level: int) -> tuple[int, int, int]:
    if base_voc == 9:  # Monk (vocations.xml: gainhp 10, gainmana 10, gaincap 25)
        return 185 + (level - 1) * 10, 90 + (level - 1) * 10, 470 + (level - 1) * 25
    if base_voc == 4:  # Knight
        return 185 + (level - 1) * 15, 90 + (level - 1) * 5, 470 + (level - 1) * 25
    if base_voc == 3:  # Paladin
        return 185 + (level - 1) * 10, 90 + (level - 1) * 15, 470 + (level - 1) * 20
    return 185 + (level - 1) * 5, 90 + (level - 1) * 30, 470 + (level - 1) * 10


def experience_for_level(level: int) -> int:
    return math.floor(50.0 * (level ** 3 - 6 * level ** 2 + 17 * level - 12) / 3.0)


def skills_for_vocation(base_voc: int, level: int, i: int) -> dict:
    # Flat 100 for every skill, every bot, every level. Matches the runtime
    # override in data/scripts/lib/bot_system.lua activateBot, so the DB seed
    # and the in-memory state stay consistent regardless of whether a bot is
    # in the currently-active rotation.
    return {"fist": 100, "sword": 100, "axe": 100, "club": 100, "dist": 100,
            "shield": 100, "fishing": 100, "maglevel": 100}


def look_colors_random(rng: random.Random) -> tuple[int, int, int, int]:
    """Per-bot random colors from the Tibia palette [0, 132]. Replaces the
    prior deterministic `(i*7+13)%133` formula which aliased every 8 bots to
    identical color tuples (every 16 indices repeat per sex)."""
    return (rng.randint(0, 132), rng.randint(0, 132),
            rng.randint(0, 132), rng.randint(0, 132))


def look_mount_colors_random(rng: random.Random) -> tuple[int, int, int, int]:
    """Same palette as outfit colors; only meaningful when the bot is mounted."""
    return (rng.randint(0, 132), rng.randint(0, 132),
            rng.randint(0, 132), rng.randint(0, 132))


def pick_looktype(outfit_catalog: dict[int, list[tuple[int, str]]],
                  sex: int, rng: random.Random) -> int:
    """Random looktype from the full catalog for the given sex (0=female, 1=male).
    Every bot owns every outfit via player_storage (see emit_storage_sql), so
    `canWear` accepts any choice here."""
    candidates = outfit_catalog.get(sex, [])
    if not candidates:
        return 138 if sex == 0 else 130  # fallback to starter outfit
    return rng.choice(candidates)[0]


def pick_addons(rng: random.Random) -> int:
    """Random addons in {0, 1, 2, 3}. Bot owns addons=3 for every outfit, so
    any value is valid."""
    return rng.randint(0, 3)


def pick_mount(mount_ids: list[int], rng: random.Random) -> int:
    if not mount_ids:
        return 0
    return rng.choice(mount_ids)


# ---------------------------------------------------------------------------
# Outfit + mount catalog loaders
# ---------------------------------------------------------------------------

def load_outfit_catalog(xml_path: Path) -> dict[int, list[tuple[int, str]]]:
    """Returns {sex_int: [(looktype, name), ...]} for every enabled outfit.
    sex 0 = female, 1 = male, matching the player.sex column convention."""
    tree = ET.parse(xml_path)
    out: dict[int, list[tuple[int, str]]] = {0: [], 1: []}
    for o in tree.iter("outfit"):
        if o.get("enabled", "yes") != "yes":
            continue
        sex = int(o.get("type"))
        lt = int(o.get("looktype"))
        name = o.get("name", "")
        out[sex].append((lt, name))
    return out


def load_mount_ids(xml_path: Path) -> list[int]:
    """Returns sorted list of all mount IDs from data/XML/mounts.xml."""
    tree = ET.parse(xml_path)
    ids = []
    for m in tree.iter("mount"):
        ids.append(int(m.get("id")))
    return sorted(ids)


# ---------------------------------------------------------------------------
# player_storage range encoding for mounts + outfits
# ---------------------------------------------------------------------------
# Mirrors src/utils/const.hpp:
#   PSTRG_OUTFITS_RANGE_START = 10001000, RANGE_SIZE = 500
#   PSTRG_MOUNTS_RANGE_START  = 10002001, RANGE_SIZE = 10
#   PSTRG_MOUNTS_CURRENTMOUNT = 10002011
# Mount ownership: 10 keys × 31 bits = 310 mount slots. Mount id N → bit
# (N-1) % 31 of key 10002001 + (N-1)/31. Verified against player.cpp:7601-7647.
# Outfit ownership: each owned outfit stored as one row with packed value
# (lookType << 16) | addons. Granting addons=3 grants both addon1 and addon2.

PSTRG_OUTFITS_RANGE_START = 10001000
PSTRG_OUTFITS_RANGE_SIZE = 500
PSTRG_MOUNTS_RANGE_START = 10002001
PSTRG_MOUNTS_RANGE_SIZE = 10
PSTRG_MOUNTS_CURRENTMOUNT = 10002011


def mount_ownership_bitmask_rows(mount_ids: list[int]) -> list[tuple[int, int]]:
    """Encode the full mount catalog into the bitmask key range.
    Returns list of (storage_key, int32_bitmask_value)."""
    bitmasks = [0] * PSTRG_MOUNTS_RANGE_SIZE
    for mid in mount_ids:
        if mid < 1:
            continue
        slot = (mid - 1) // 31
        bit = (mid - 1) % 31
        if slot < PSTRG_MOUNTS_RANGE_SIZE:
            bitmasks[slot] |= (1 << bit)
    return [(PSTRG_MOUNTS_RANGE_START + i, m) for i, m in enumerate(bitmasks) if m != 0]


def outfit_ownership_rows(outfit_catalog: dict[int, list[tuple[int, str]]],
                          sex: int) -> list[tuple[int, int]]:
    """One row per outfit (for the given sex) with addons=3 (both addons granted).
    Returns list of (slot_key, packed_value) where packed = (lookType<<16)|addons."""
    rows = []
    for slot, (lt, _name) in enumerate(outfit_catalog.get(sex, [])):
        if slot >= PSTRG_OUTFITS_RANGE_SIZE:
            break
        packed = (lt << 16) | 3
        rows.append((PSTRG_OUTFITS_RANGE_START + 1 + slot, packed))
    return rows


# ---------------------------------------------------------------------------
# SQL emission
# ---------------------------------------------------------------------------

INSERT_COLUMNS = (
    "`id`, `name`, `group_id`, `account_id`, `level`, `vocation`,"
    " `health`, `healthmax`, `experience`, `lookbody`, `lookfeet`, `lookhead`, `looklegs`,"
    " `looktype`, `lookaddons`,"
    " `lookmountbody`, `lookmountfeet`, `lookmounthead`, `lookmountlegs`,"
    " `maglevel`, `mana`, `manamax`, `manaspent`,"
    " `soul`, `town_id`, `posx`, `posy`, `posz`, `conditions`, `cap`, `sex`,"
    " `pronoun`, `lastlogin`, `lastip`, `save`, `skull`, `skulltime`,"
    " `lastlogout`, `blessings`, `blessings1`, `blessings2`, `blessings3`,"
    " `blessings4`, `blessings5`, `blessings6`, `blessings7`, `blessings8`,"
    " `onlinetime`, `deletion`, `balance`, `offlinetraining_time`, `offlinetraining_skill`,"
    " `stamina`,"
    " `skill_fist`, `skill_fist_tries`,"
    " `skill_club`, `skill_club_tries`,"
    " `skill_sword`, `skill_sword_tries`,"
    " `skill_axe`, `skill_axe_tries`,"
    " `skill_dist`, `skill_dist_tries`,"
    " `skill_shielding`, `skill_shielding_tries`,"
    " `skill_fishing`, `skill_fishing_tries`"
)


def emit_sql(bots: list[dict], mount_ids: list[int],
             outfit_catalog: dict[int, list[tuple[int, str]]],
             out_path: Path) -> None:
    lines = [
        "-- ============================================================================",
        "-- Bot Population Setup — 997 simulated players for Canary 13.x",
        "-- Generated by tools/bot_population_generator/generate.py",
        "--",
        "-- Idempotent: filters by account_id (not by ID range) so re-runs with a",
        "-- different TOTAL_BOTS leave no orphans.",
        "--",
        "-- Run: mysql -h $DB_HOST -u $DB_USER -p$DB_PASS canary_1525_port < bot_population_setup.sql",
        "-- (a test DB only: the guard below aborts on any other database, #266)",
        "-- ============================================================================",
        "",
        *sql_test_db_guard(),
        "",
        "-- Bot account (id=65000, premium forever). Nobody logs in to it: '*' matches no password. Idempotent.",
        f"INSERT INTO `accounts` (`id`, `name`, `password`, `email`, `premdays`, `premdays_purchased`,",
        "        `lastday`, `type`, `coins`, `coins_transferable`, `creation`)",
        f"VALUES ({BOT_ACCOUNT_ID}, 'botaccount', '*', 'bot@localhost',",
        "        99999, 0, UNIX_TIMESTAMP(), 1, 0, 0, UNIX_TIMESTAMP())",
        "ON DUPLICATE KEY UPDATE `premdays` = 99999, `password` = '*';",
        "",
        "-- Wipe all existing bot characters by account (cascades to player_items,",
        "-- player_storage, etc. via FK ON DELETE CASCADE).",
        *([
            "-- Stale bot AI-state and command-queue rows reference names/guids that may",
            "-- not exist after repopulation. Truncate so the new bots start clean.",
            f"DELETE FROM `players` WHERE `account_id` = {BOT_ACCOUNT_ID};",
            "TRUNCATE `bot_state_persistence`;",
            "TRUNCATE `bot_commands`;",
        ] if WORLD_ID is None else [
            f"-- Multi-world: only world {WORLD_ID}'s bot rows (another world keeps its own population).",
            f"DELETE FROM `bot_state_persistence` WHERE `guid` IN (SELECT `id` FROM `players` "
            f"WHERE `account_id` = {BOT_ACCOUNT_ID} AND `world_id` = {WORLD_ID});",
            f"DELETE FROM `bot_commands` WHERE `world_id` = {WORLD_ID};",
            f"DELETE FROM `players` WHERE `account_id` = {BOT_ACCOUNT_ID} AND `world_id` = {WORLD_ID};",
        ]),
        "",
        "-- Bot character rows.",
        f"INSERT INTO `players` ({INSERT_COLUMNS}{', `world_id`' if WORLD_ID is not None else ''}) VALUES",
    ]
    value_rows = []
    for b in bots:
        value_rows.append(
            "(" + ", ".join(str(x) if not isinstance(x, str) else f"'{x}'" for x in (
                b["id"], b["name"], 1, BOT_ACCOUNT_ID, b["level"], b["vocation"],
                b["hp"], b["hp"], b["exp"], b["lookbody"], b["lookfeet"], b["lookhead"], b["looklegs"],
                b["looktype"], b["addons"],
                b["lookmountbody"], b["lookmountfeet"], b["lookmounthead"], b["lookmountlegs"],
                b["maglevel"], b["mana"], b["mana"], 0,
                100, b["town_id"], 0, 0, 0, "", b["cap"], b["sex"],
                0, 0, 0, 1, 0, 0,
                0, 0, 1, 1, 1, 1, 1, 1, 1, 1,
                0, 0, 100000, 43200, -1,
                2520,
                b["fist"], 0,
                b["club"], 0,
                b["sword"], 0,
                b["axe"], 0,
                b["dist"], 0,
                b["shield"], 0,
                b["fishing"], 0,
            ) + ((WORLD_ID,) if WORLD_ID is not None else ())) + ")"
        )
    lines.append(",\n".join(value_rows) + ";")

    # ---- player_storage: visual identity ownership grants ----
    # Every bot owns the full mount catalog + every outfit (with addons=3) for
    # their sex. Initial selected mount stored under PSTRG_MOUNTS_CURRENTMOUNT.
    # Runtime engine (Phase C.1) shuffles the displayed looktype/addons/mount/
    # colors at every server restart by UPDATEing the players row.
    mount_rows = mount_ownership_bitmask_rows(mount_ids)  # 8 non-zero rows for 235 mounts
    outfits_by_sex = {0: outfit_ownership_rows(outfit_catalog, 0),
                      1: outfit_ownership_rows(outfit_catalog, 1)}
    lines.extend([
        "",
        f"-- player_storage: grant every bot the full mount catalog ({len(mount_ids)} mounts)",
        f"-- + every outfit for their sex (female={len(outfits_by_sex[0])}, male={len(outfits_by_sex[1])})",
        f"-- + their initially-selected mount. Total rows: {len(bots)} * (~{len(mount_rows)+1} mount + ~{len(outfits_by_sex[0])} outfit).",
        "INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES",
    ])
    storage_rows = []
    for b in bots:
        pid = b["id"]
        # Mount ownership bitmask rows (same for every bot)
        for key, val in mount_rows:
            storage_rows.append(f"({pid}, {key}, {val})")
        # Currently-selected mount (per-bot random)
        storage_rows.append(f"({pid}, {PSTRG_MOUNTS_CURRENTMOUNT}, {b['chosen_mount']})")
        # Outfit ownership rows for this bot's sex
        for key, val in outfits_by_sex[b["sex"]]:
            storage_rows.append(f"({pid}, {key}, {val})")

    if WORLD_ID is not None:
        # Crystal Server: ownership lives in player_outfits / player_mounts / players.currentmount
        # (the reserved storage ranges are Canary-only; Crystal logs "Unknown reserved key").
        outfit_rows, mount_rows_t, current = [], [], []
        mount_set = sorted(m for m in mount_ids if m >= 1)
        for b in bots:
            pid = b["id"]
            for _key, val in outfits_by_sex[b["sex"]]:
                outfit_rows.append(f"({pid}, {val >> 16}, {val & 3})")
            for mid in mount_set:
                mount_rows_t.append(f"({pid}, {mid})")
            current.append(f"UPDATE `players` SET `currentmount` = {b['chosen_mount']} WHERE `id` = {pid};")
        lines[-1] = "-- Crystal: outfit / mount ownership tables (see database/bots/29_crystal_outfits_mounts.sql)."
        CHUNK = 2000
        for table, cols, rows in (("player_outfits", "(`player_id`, `outfit_id`, `addons`)", outfit_rows),
                                  ("player_mounts", "(`player_id`, `mount_id`)", mount_rows_t)):
            for i in range(0, len(rows), CHUNK):
                lines.append(f"INSERT INTO `{table}` {cols} VALUES\n" + ",\n".join(rows[i:i + CHUNK]) + ";")
        lines.extend(current)
        storage_rows = []
    # Emit in chunks to keep individual statement size reasonable.
    CHUNK = 2000
    for i in range(0, len(storage_rows), CHUNK):
        chunk = storage_rows[i:i + CHUNK]
        prefix = "INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES\n" if i > 0 else ""
        terminator = ";\n" if i + CHUNK < len(storage_rows) else ";"
        lines.append(prefix + ",\n".join(chunk) + terminator)
    print(f"    Storage rows emitted: {len(storage_rows):,}")

    lines.extend([
        "",
        "-- Verification.",
        f"SELECT COUNT(*) AS bot_count FROM `players` WHERE `account_id` = {BOT_ACCOUNT_ID};",
        "SELECT `vocation`, COUNT(*) FROM `players` WHERE `account_id` = "
        f"{BOT_ACCOUNT_ID} GROUP BY `vocation` ORDER BY `vocation`;",
        "SELECT `town_id`, COUNT(*) FROM `players` WHERE `account_id` = "
        f"{BOT_ACCOUNT_ID} GROUP BY `town_id` ORDER BY `town_id`;",
        f"SELECT COUNT(DISTINCT `looktype`) AS unique_looktypes FROM `players` WHERE `account_id` = {BOT_ACCOUNT_ID};",
        f"SELECT COUNT(*) AS storage_rows FROM `player_storage` WHERE `player_id` BETWEEN {BOT_ID_START} AND {BOT_ID_START + TOTAL_BOTS + 10};",
    ])
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")


# ---------------------------------------------------------------------------
# Level-only in-place UPDATE migration
# ---------------------------------------------------------------------------

def read_id_vocation_csv(csv_path: Path) -> list[tuple[int, int]]:
    """Read a `id,vocation[,level]` CSV (one row per bot, header optional), ordered as
    given (caller must produce it `ORDER BY id ASC`). Returns [(id, voc), ...].
    The optional third column (the CURRENT level) only feeds the before/after
    histogram — see read_current_levels."""
    rows: list[tuple[int, int]] = []
    for raw in csv_path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line:
            continue
        parts = [p.strip() for p in line.replace("\t", ",").split(",")]
        if len(parts) < 2:
            continue
        if not parts[0].lstrip("-").isdigit():  # skip header row
            continue
        rows.append((int(parts[0]), int(parts[1])))
    return rows


def read_current_levels(csv_path: Path) -> dict[int, int]:
    """id -> current level from the optional third column of the --emit-update CSV."""
    out: dict[int, int] = {}
    for raw in csv_path.read_text(encoding="utf-8").splitlines():
        parts = [p.strip() for p in raw.strip().replace("\t", ",").split(",")]
        if len(parts) >= 3 and parts[0].isdigit() and parts[2].isdigit():
            out[int(parts[0])] = int(parts[2])
    return out


def print_level_histogram(title: str, rows: list[tuple[int, int]]) -> None:
    """rows = [(base_voc, level), ...] -> band x vocation table (#476 dry-run comparison)."""
    names = {1: "MS", 2: "ED", 3: "RP", 4: "EK", 9: "MK"}
    print(f"    {title}")
    print("      band        " + "".join(f"{names[v]:>6}" for v in BASE_VOCS) + "  total")
    for lo, hi in HIST_BANDS:
        cells = [sum(1 for bv, lv in rows if bv == v and lo <= lv <= hi) for v in BASE_VOCS]
        label = f"{lo}-{hi}" if hi < 10**6 else f"{lo}+"
        print(f"      {label:<11} " + "".join(f"{c:>6}" for c in cells) + f"  {sum(cells):>5}")
    tot = [sum(1 for bv, _ in rows if bv == v) for v in BASE_VOCS]
    print("      all         " + "".join(f"{c:>6}" for c in tot) + f"  {len(rows):>5}")
    print(f"      max level {max(lv for _, lv in rows)}; 900-1699: "
          f"{sum(1 for _, lv in rows if 900 <= lv <= 1699)}; 900+: {sum(1 for _, lv in rows if lv >= 900)}")


def emit_level_update_sql(id_voc_rows: list[tuple[int, int]], out_path: Path,
                          current_levels: dict[int, int] | None = None) -> None:
    """Emit an idempotent, transactional in-place UPDATE migration that rewrites
    ONLY level-derived columns for the existing bot rows — leaving names, ids,
    looks, town, vocation BASE, and player_storage untouched.

    Index `i` = rank of the id in ascending order (matches the generator's
    index→level tiering). base_voc is recovered seed-independently from the live
    vocation column as ((voc-1)%4)+1, then re-promoted for the NEW level.

    Idempotent: keyed by id, recomputed from a pure function of (index, base_voc);
    re-running yields the same result. Wrapped in a single transaction so the
    rewrite is atomic.
    """
    total = len(id_voc_rows)
    lines = [
        "-- ============================================================================",
        "-- Bot Level Redistribution — in-place UPDATE migration",
        "-- Generated by tools/bot_population_generator/generate.py --emit-update",
        "--",
        f"-- Rewrites level-derived columns for {total} bot rows (account_id="
        f"{BOT_ACCOUNT_ID}) to the LEVEL_TIERS distribution. Touches ONLY:",
        "--   level, vocation, health, healthmax, mana, manamax, experience, cap",
        "-- Does NOT touch names/ids/looks/town/skills/player_storage (no FK cascade).",
        "-- vocation keeps its BASE (monks stay monks); only the promotion is recomputed.",
        "--",
        "-- RUN WITH CANARY STOPPED: every save rewrites the whole players row from memory,",
        "-- so a running server silently reverts this (memory: project_bot_rename_997).",
        "-- SAFETY: back up the bot rows first; there is no automatic rollback once committed:",
        f"--   mysqldump ... <db> players --where=\"account_id={BOT_ACCOUNT_ID}\" > bots_backup.sql",
        "-- tools/bot_population_generator/apply_level_redistribution.sh does the backup, a",
        "-- rollback .sql regenerated from the live rows, the apply and the verification.",
        "-- ============================================================================",
        "",
        "START TRANSACTION;",
        "",
    ]

    for i, (pid, cur_voc) in enumerate(id_voc_rows):
        level = level_for_index(i)
        base_voc = base_vocation(cur_voc)  # recover base from promoted/base voc (monk 9/10 -> 9)
        voc = vocation_id(base_voc, level)
        hp, mana, cap = health_mana_cap(base_voc, level)
        exp = experience_for_level(level)
        lines.append(
            f"UPDATE `players` SET `level`={level}, `vocation`={voc}, "
            f"`health`={hp}, `healthmax`={hp}, `mana`={mana}, `manamax`={mana}, "
            f"`experience`={exp}, `cap`={cap} "
            f"WHERE `id`={pid} AND `account_id`={BOT_ACCOUNT_ID};"
        )

    lines.extend([
        "",
        "COMMIT;",
        "",
        "-- Verification (run after commit):",
        "SELECT FLOOR(`level`/100)*100 AS lvl_band, COUNT(*) FROM `players` "
        f"WHERE `account_id`={BOT_ACCOUNT_ID} GROUP BY lvl_band ORDER BY lvl_band;",
        "SELECT SUM(`level`>=500) AS lvl_500_plus, COUNT(*) AS total FROM `players` "
        f"WHERE `account_id`={BOT_ACCOUNT_ID};",
        "SELECT `vocation`, COUNT(*) FROM `players` "
        f"WHERE `account_id`={BOT_ACCOUNT_ID} GROUP BY `vocation` ORDER BY `vocation`;",
    ])
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")  # LF on Windows too
    n500 = sum(1 for i in range(total) if level_for_index(i) >= 500)
    print(f"[*] Emitted level UPDATE migration for {total} bots -> {out_path}")
    print(f"    Level 500+: {n500} ({100*n500/max(1,total):.1f}%)")
    if current_levels:
        print_level_histogram("BEFORE (current levels from the CSV)",
                              [(base_vocation(v), current_levels[pid]) for pid, v in id_voc_rows
                               if pid in current_levels])
    print_level_histogram("AFTER (LEVEL_TIERS)",
                          [(base_vocation(v), level_for_index(i)) for i, (_, v) in enumerate(id_voc_rows)])


# ---------------------------------------------------------------------------
# #197 monk conversion (in place; never a reseed — a reseed undoes the 964-bot rename)
# ---------------------------------------------------------------------------

MONK_LEVEL_BANDS = [(0, 99), (100, 249), (250, 499), (500, 699), (700, 899), (900, 10**6)]
MONK_OUTFIT = {0: 1825, 1: 1824}  # sex -> looktype (outfits.xml type 0 = female, 1 = male)


def _band_of(level: int) -> int:
    for i, (lo, hi) in enumerate(MONK_LEVEL_BANDS):
        if lo <= level <= hi:
            return i
    return len(MONK_LEVEL_BANDS) - 1


def _picked_indices(total: int, target: int) -> set[int]:
    """0-based indices the bot_manager.lua stratified picker loads
    (`floor(i*total/target)+1`, 1-based) over the id-ASC roster."""
    if target >= total:
        return set(range(total))
    return {(i * total) // target for i in range(target)}


def read_roster_tsv(path: Path) -> list[dict]:
    rows = []
    lines = path.read_text(encoding="utf-8").splitlines()
    hdr = lines[0].split("\t")
    for line in lines[1:]:
        if not line.strip():
            continue
        f = line.split("\t")
        r = dict(zip(hdr, f))
        for k in ("id", "vocation", "level", "sex", "looktype", "lookaddons", "health",
                  "healthmax", "mana", "manamax", "cap"):
            r[k] = int(r[k])
        rows.append(r)
    rows.sort(key=lambda r: r["id"])
    return rows


def emit_monk_conversion(roster_path: Path, out_path: Path, seed: int, pct: int,
                         loaded_target: int, outfit_pct: int) -> int:
    rows = read_roster_tsv(roster_path)
    if not rows:
        print(f"[!] empty roster {roster_path}", file=sys.stderr)
        return 1
    if any(r["vocation"] in (9, 10) for r in rows):
        print("[!] roster already has monks — the conversion is meant to run once", file=sys.stderr)
        return 1
    total = len(rows)
    loaded = _picked_indices(total, loaded_target)
    # Stratum = (in the loaded set at --loaded-target?, base vocation, level band). Picking the
    # same share of EVERY stratum keeps the level shape, the vocation balance and the loaded
    # share all at ~pct, whatever the picker's target.
    strata: dict[tuple[int, int, int], list[int]] = {}
    for i, r in enumerate(rows):
        key = (1 if i in loaded else 0, base_vocation(r["vocation"]), _band_of(r["level"]))
        strata.setdefault(key, []).append(i)
    rng = random.Random(seed ^ 0x197)
    # Quotas: exact per loaded/unloaded group (round(n*pct)), split over that group's
    # (vocation, band) cells by largest remainder, so no rounding drifts the total or the
    # loaded share (per-cell rounding alone lost 1-2 bots and 4 points of loaded share).
    quota: dict[tuple[int, int, int], int] = {}
    for grp in (0, 1):
        keys = sorted(k for k in strata if k[0] == grp)
        n = sum(len(strata[k]) for k in keys)
        want = int(round(n * pct / 100.0))
        exact = {k: len(strata[k]) * pct / 100.0 for k in keys}
        for k in keys:
            quota[k] = int(exact[k])
        rest = want - sum(quota[k] for k in keys)
        for k in sorted(keys, key=lambda k: (-(exact[k] - int(exact[k])), k))[:max(0, rest)]:
            quota[k] += 1
    chosen: list[int] = []
    for key in sorted(strata):
        idxs = strata[key][:]
        rng.shuffle(idxs)
        chosen.extend(idxs[:quota[key]])
    chosen.sort()
    outfit_rng = random.Random(seed ^ 0x1971)
    conv = []
    for i in chosen:
        r = rows[i]
        lvl = r["level"]
        hp, mana, cap = health_mana_cap(9, lvl)
        look = r["looktype"]
        if outfit_rng.randrange(100) < outfit_pct:
            look = MONK_OUTFIT.get(r["sex"], look)
        conv.append({"i": i, "id": r["id"], "name": r.get("name", ""), "old": r, "level": lvl,
                     "voc": vocation_id(9, lvl), "hp": hp, "mana": mana, "cap": cap, "look": look})

    # ---- report ----
    by_voc: dict[int, int] = {}
    by_band: dict[int, int] = {}
    for c in conv:
        bv = base_vocation(c["old"]["vocation"])
        by_voc[bv] = by_voc.get(bv, 0) + 1
        by_band[_band_of(c["level"])] = by_band.get(_band_of(c["level"]), 0) + 1
    after = {v: 0 for v in BASE_VOCS}
    chosen_set = set(chosen)
    for i, r in enumerate(rows):
        after[9 if i in chosen_set else base_vocation(r["vocation"])] += 1
    print(f"[*] monk conversion: {len(conv)} of {total} bots ({100 * len(conv) / total:.1f}%)")
    print(f"    taken from base voc: {dict(sorted(by_voc.items()))}")
    print(f"    per level band {[f'{lo}-{hi if hi < 10**6 else chr(43)}' for lo, hi in MONK_LEVEL_BANDS]}: "
          f"{[by_band.get(b, 0) for b in range(len(MONK_LEVEL_BANDS))]}")
    print(f"    roster after (base voc): {after}")
    for t in (50, 100, 150, 200, 250, 300, 400, 500, 750):
        picked = _picked_indices(total, t)
        m = sum(1 for i in picked if i in chosen_set)
        print(f"    loaded monks at botPlayersOnline={t:>3}: {m:>3}/{len(picked)} = {100 * m / len(picked):.1f}%")
    print(f"    monk outfit: {sum(1 for c in conv if c['look'] != c['old']['looktype'])} of {len(conv)}")

    ids = ",".join(str(c["id"]) for c in conv)
    hdr = [
        "-- ============================================================================",
        "-- #197 monk conversion — in-place UPDATE (generate.py --emit-monk-conversion)",
        f"-- {len(conv)} of {total} bots (account_id={BOT_ACCOUNT_ID}) become monks: {pct}% of every",
        f"-- (loaded@{loaded_target}, base vocation, level band) stratum, seed {seed}.",
        "-- Touches ONLY vocation, health(max), mana(max), cap and, for some, looktype.",
        "-- Names, ids, levels, experience, skills (all 100), houses, storage: unchanged.",
        "--",
        "-- RUN WITH CANARY STOPPED: a save rewrites the whole players row from memory, so a",
        "-- running server reverts this silently (project_bot_rename_997). Rollback:",
        "-- the matching .before.sql (regenerate it from the live rows right before applying;",
        "-- tools/bot_population_generator/apply_monk_conversion.sh does both).",
        "-- Idempotent: values are computed from `level`, keyed by id.",
        "-- ============================================================================",
        "",
    ]
    body = ["START TRANSACTION;", ""]
    body.append(
        "UPDATE `players` SET `vocation` = IF(`level` >= 20, 10, 9), "
        "`health` = 185 + (`level` - 1) * 10, `healthmax` = 185 + (`level` - 1) * 10, "
        "`mana` = 90 + (`level` - 1) * 10, `manamax` = 90 + (`level` - 1) * 10, "
        "`cap` = 470 + (`level` - 1) * 25"
        f" WHERE `account_id` = {BOT_ACCOUNT_ID} AND `id` IN ({ids});")
    by_look: dict[int, list[int]] = {}
    for c in conv:
        if c["look"] != c["old"]["looktype"]:
            by_look.setdefault(c["look"], []).append(c["id"])
    for look, lids in sorted(by_look.items()):
        body.append(f"UPDATE `players` SET `looktype` = {look} WHERE `account_id` = {BOT_ACCOUNT_ID} "
                    f"AND `id` IN ({','.join(map(str, lids))});")
    body += ["", "COMMIT;", "",
             "-- Verification (expect ~200 per base vocation; every monk on the 10/10/25 formula):",
             f"SELECT `vocation`, COUNT(*) FROM `players` WHERE `account_id` = {BOT_ACCOUNT_ID} GROUP BY `vocation` ORDER BY `vocation`;",
             f"SELECT COUNT(*) AS bad_monk_rows FROM `players` WHERE `account_id` = {BOT_ACCOUNT_ID} AND `vocation` IN (9, 10) "
             "AND (`healthmax` <> 185 + (`level` - 1) * 10 OR `manamax` <> 90 + (`level` - 1) * 10 "
             "OR `cap` <> 470 + (`level` - 1) * 25 OR `vocation` <> IF(`level` >= 20, 10, 9));"]
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(hdr + body) + "\n", encoding="utf-8")

    before = out_path.with_name(out_path.stem + ".before.sql")
    bl = [
        "-- ============================================================================",
        "-- #197 monk conversion ROLLBACK — the pre-conversion values of the converted rows",
        f"-- (snapshot: {roster_path.name}). Regenerate from the live rows right before the",
        "-- apply (apply_monk_conversion.sh does) so health/mana of a row changed since the",
        "-- snapshot are restored exactly. Run with canary STOPPED.",
        "-- ============================================================================",
        "", "START TRANSACTION;", "",
    ]
    for c in conv:
        o = c["old"]
        bl.append(f"UPDATE `players` SET `vocation`={o['vocation']}, `health`={o['health']}, "
                  f"`healthmax`={o['healthmax']}, `mana`={o['mana']}, `manamax`={o['manamax']}, "
                  f"`cap`={o['cap']}, `looktype`={o['looktype']} "
                  f"WHERE `id`={c['id']} AND `account_id`={BOT_ACCOUNT_ID};")
    bl += ["", "COMMIT;"]
    before.write_text("\n".join(bl) + "\n", encoding="utf-8")
    ids_path = out_path.with_name(out_path.stem + ".ids.txt")
    ids_path.write_text("\n".join(f"{c['id']}\t{c['level']}\t{c['old']['vocation']}\t{c['voc']}\t{c['name']}"
                                   for c in conv) + "\n", encoding="utf-8")
    print(f"[*] wrote {out_path}, {before.name}, {ids_path.name}")
    return 0


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--npc-xml", type=Path,
                   help="NPC XML for the name corpus (full regen only): Canary "
                        "data-otservbr-global/world/otservbr-npc.xml, Crystal data-global/world/world-npc.xml")
    p.add_argument("--world-id", type=int, default=None,
                   help="Crystal Server (multi-world): write players.world_id and scope the wipe "
                        "to this world. Omit on Canary (single-world schema).")
    p.add_argument("--outfits-xml", type=Path,
                   default=Path("data/XML/outfits.xml"),
                   help="Path to data/XML/outfits.xml for visual catalog grants")
    p.add_argument("--mounts-xml", type=Path,
                   default=Path("data/XML/mounts.xml"),
                   help="Path to data/XML/mounts.xml for visual catalog grants")
    p.add_argument("--out", type=Path, required=True,
                   help="Where to write the migration SQL")
    p.add_argument("--seed", type=int, default=20260523,
                   help="RNG seed for deterministic name + look generation")
    p.add_argument("--emit-monk-conversion", type=Path, metavar="ROSTER_TSV",
                   help="#197 monk conversion mode: read a roster TSV exported read-only "
                        "(SELECT id, vocation, level, sex, looktype, lookaddons, health, "
                        "healthmax, mana, manamax, cap, skill_fist, name ... ORDER BY id) and "
                        "write --out (the conversion) plus <out>.before.sql (the rollback).")
    p.add_argument("--monk-pct", type=int, default=20,
                   help="monk conversion: percent of every stratum to convert (default 20)")
    p.add_argument("--loaded-target", type=int, default=200,
                   help="monk conversion: botPlayersOnline the picker uses; the loaded set is "
                        "its own stratum so it gets exactly --monk-pct monks (default 200)")
    p.add_argument("--monk-outfit-pct", type=int, default=50,
                   help="monk conversion: percent of converted bots that switch to the Monk "
                        "outfit (1824 male / 1825 female, unlocked for everyone; default 50)")
    p.add_argument("--emit-update", type=Path, metavar="ID_VOC_CSV",
                   help="Level-only in-place UPDATE mode: read an `id,vocation[,level]` CSV "
                        "(ORDER BY id ASC, one row per existing bot) and emit a "
                        "migration that rewrites only level-derived columns. Skips "
                        "the full INSERT regen entirely.")
    args = p.parse_args()
    global WORLD_ID
    WORLD_ID = args.world_id

    if args.emit_monk_conversion:
        return emit_monk_conversion(args.emit_monk_conversion, args.out, args.seed,
                                    args.monk_pct, args.loaded_target, args.monk_outfit_pct)

    # Level-only UPDATE migration: recompute level/derived columns for existing
    # bots from LEVEL_TIERS, keyed by id, base_voc from the live vocation column.
    if args.emit_update:
        id_voc_rows = read_id_vocation_csv(args.emit_update)
        if not id_voc_rows:
            print(f"[!] No id,vocation rows read from {args.emit_update}", file=sys.stderr)
            return 1
        if len(id_voc_rows) != TOTAL_BOTS:
            print(f"[!] WARNING: CSV has {len(id_voc_rows)} rows but TOTAL_BOTS="
                  f"{TOTAL_BOTS}; index→level tiering assumes the full sorted pool.",
                  file=sys.stderr)
        emit_level_update_sql(id_voc_rows, args.out, read_current_levels(args.emit_update))
        return 0

    if not args.npc_xml:
        print("[!] --npc-xml is required for full regeneration", file=sys.stderr)
        return 1

    # Three independent RNG streams. Voc + town seeds were empirically chosen
    # (search over 50 + 200 candidates) to minimize max-min variance at the
    # default target values (200 and 300). Don't change without re-checking
    # distribution across the full target range.
    rng = random.Random(args.seed)
    voc_rng = random.Random(22)
    town_rng = random.Random(56)

    print(f"[*] Loading NPC name corpus from {args.npc_xml}")
    npc_names = load_npc_names(args.npc_xml)
    print(f"    {len(npc_names)} proper-name candidates after filtering")

    print(f"[*] Loading outfit catalog from {args.outfits_xml}")
    outfit_catalog = load_outfit_catalog(args.outfits_xml)
    print(f"    {len(outfit_catalog[0])} female outfits, {len(outfit_catalog[1])} male outfits")

    print(f"[*] Loading mount catalog from {args.mounts_xml}")
    mount_ids = load_mount_ids(args.mounts_xml)
    print(f"    {len(mount_ids)} mounts (IDs {mount_ids[0]}..{mount_ids[-1]})")

    corpus = npc_names + LEGACY_FIRST_NAMES + LEGACY_LAST_NAMES
    corpus_lower = {n.lower() for n in corpus}
    print(f"    {len(corpus)} total corpus entries ({len(corpus_lower)} unique)")

    print("[*] Training trigram Markov model")
    table = build_trigram_table(corpus)

    # Need 997 unique first+last combos. With 50 firsts × 25 lasts = 1250 combos.
    # Use the legacy first names as a "real-Tibian-feel" anchor for the first 20.
    print("[*] Generating Markov names (50 firsts + 25 lasts)")
    firsts = list(LEGACY_FIRST_NAMES)
    firsts.extend(generate_unique_names(
        table, rng, n=30, corpus=corpus_lower | {f.lower() for f in firsts},
        min_len=4, max_len=8,
    ))
    lasts = list(LEGACY_LAST_NAMES)
    lasts.extend(generate_unique_names(
        table, rng, n=15, corpus=corpus_lower | {l.lower() for l in lasts},
        min_len=5, max_len=10,
    ))
    print(f"    {len(firsts)} firsts, {len(lasts)} lasts -> {len(firsts) * len(lasts)} combos available")

    # Pre-shuffle vocation + town assignments so stratified picking samples
    # uniformly at ANY target value (periodic assignment aliased badly).
    voc_assignment = build_voc_assignment(TOTAL_BOTS, voc_rng)
    town_assignment = build_town_assignment(TOTAL_BOTS, town_rng)

    # Allocate TOTAL_BOTS contiguous IDs, skipping any reserved IDs in the range.
    bot_ids = []
    candidate = BOT_ID_START
    while len(bot_ids) < TOTAL_BOTS:
        if candidate not in RESERVED_IDS:
            bot_ids.append(candidate)
        candidate += 1
    print(f"    Bot ID range: {bot_ids[0]}..{bot_ids[-1]} (skipped {len(RESERVED_IDS)} reserved IDs)")

    # Assign first+last by index. Cycle firsts through lasts; each combo unique.
    bots = []
    used_names: set[str] = set()
    for i in range(TOTAL_BOTS):
        first = firsts[i % len(firsts)]
        last = lasts[(i // len(firsts)) % len(lasts)]
        name = f"{first} {last}"
        if name in used_names:
            # Pathological case — cycle further. Shouldn't trigger at 50×25=1250 >> 997.
            for shift in range(1, len(lasts)):
                alt = f"{first} {lasts[(i // len(firsts) + shift) % len(lasts)]}"
                if alt not in used_names:
                    name = alt
                    break
        used_names.add(name)

        level = level_for_index(i)
        base_voc = voc_assignment[i]
        voc = vocation_id(base_voc, level)
        hp, mana, cap = health_mana_cap(base_voc, level)
        skills = skills_for_vocation(base_voc, level, i)
        sex = i % 2

        # Per-bot RNG seeded from bot id + master seed. Independent stream per bot
        # so colors / outfit / mount are uncorrelated across bots but reproducible
        # across regenerator runs.
        bot_rng = random.Random(bot_ids[i] ^ args.seed)
        lb, lf, lh, ll = look_colors_random(bot_rng)
        mlb, mlf, mlh, mll = look_mount_colors_random(bot_rng)
        chosen_looktype = pick_looktype(outfit_catalog, sex, bot_rng)
        chosen_addons = pick_addons(bot_rng)
        chosen_mount = pick_mount(mount_ids, bot_rng)

        bots.append({
            "id": bot_ids[i],
            "name": name,
            "level": level,
            "vocation": voc,
            "hp": hp, "mana": mana, "cap": cap,
            "exp": experience_for_level(level),
            "lookbody": lb, "lookfeet": lf, "lookhead": lh, "looklegs": ll,
            "lookmountbody": mlb, "lookmountfeet": mlf, "lookmounthead": mlh, "lookmountlegs": mll,
            "looktype": chosen_looktype,
            "addons": chosen_addons,
            "chosen_mount": chosen_mount,
            "maglevel": skills["maglevel"],
            "town_id": town_assignment[i],
            "sex": sex,
            "fist": skills["fist"], "sword": skills["sword"], "axe": skills["axe"],
            "club": skills["club"], "dist": skills["dist"], "shield": skills["shield"],
            "fishing": skills["fishing"],
        })

    # Sanity check distribution
    voc_counts = {v: 0 for v in BASE_VOCS}
    town_counts = {t: 0 for t in TOWN_IDS}
    for b in bots:
        voc_counts[base_vocation(b["vocation"])] += 1
        town_counts[b["town_id"]] += 1
    print(f"    Vocation distribution: {voc_counts}")
    print(f"    Town distribution:     {town_counts}")
    print(f"    Level range: {min(b['level'] for b in bots)} -> {max(b['level'] for b in bots)}")

    # Verify visual variety distribution
    unique_looktypes = len({b["looktype"] for b in bots})
    unique_color_tuples = len({(b["lookbody"], b["lookfeet"], b["lookhead"], b["looklegs"]) for b in bots})
    unique_mounts = len({b["chosen_mount"] for b in bots})
    print(f"    Visual variety: {unique_looktypes} unique looktypes, "
          f"{unique_color_tuples} unique color tuples, {unique_mounts} unique starting mounts")

    print(f"[*] Emitting SQL to {args.out}")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    emit_sql(bots, mount_ids, outfit_catalog, args.out)
    print(f"    Done. {len(bots)} bots -> {args.out.stat().st_size:,} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
