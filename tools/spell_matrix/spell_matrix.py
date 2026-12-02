#!/usr/bin/env python3
"""#358 spell coverage matrix: every player spell in data/scripts/spells x the bot engine.

Regenerate from the repo root (stdlib only, no server needed):

    python tools/spell_matrix/spell_matrix.py            # writes tools/spell_matrix/spell_matrix.csv
    python tools/spell_matrix/spell_matrix.py --check    # exit 1 if the CSV is stale or a castable
                                                         # spell has neither an engine path nor a reason

Rerun after every upstream sync: a new/renamed spell shows up as a row with engine_path=none and
needs either a code path or an entry in REASONS below.

What it reproduces (keep in step with the C++ it mirrors):
  * attack tables  -- BotEngine::buildSpellTables (bot_data.cpp) + parseLuaSpellFiles
                      (bot_engine_impl.hpp): dir attack/, aggressive, primary group attack, a
                      COMBAT_PARAM_TYPE, words and a CALLBACK_PARAM_ in the file.
  * heal ladder    -- getHealSpells (bot_data.cpp), the words are read from that function.
  * support pool   -- buildSupportSpellTables (bot_supply.cpp) filters.
  * conjure table  -- buildConjureTables (bot_supply.cpp): conjureItem(0|blank rune, id, ...).
  * other paths    -- any bot TU that names the words as a string literal (monk ladder, party
                      buffs, haste, utamo vita, cures, ...), listed by file.
Cast counts are NOT in the CSV (they are live data): see `[SPELL_CASTS]` in the journal.
"""
import csv
import math
import io
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SPELL_DIR = os.path.join(ROOT, "data", "scripts", "spells")
BOT_DIR = os.path.join(ROOT, "src", "creatures", "players", "bot")
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "spell_matrix.csv")

VOC_BASE = {
    "sorcerer": "MS", "master sorcerer": "MS", "druid": "ED", "elder druid": "ED",
    "paladin": "RP", "royal paladin": "RP", "knight": "EK", "elite knight": "EK",
    "monk": "MK", "exalted monk": "MK",
}
PROMOTED = {"master sorcerer": "MS", "elder druid": "ED", "royal paladin": "RP",
            "elite knight": "EK", "exalted monk": "MK"}
VOCS = ["MS", "ED", "RP", "EK", "MK"]

# Spells with no engine path ON PURPOSE. Key = words. Anything castable by a vocation, absent from
# every engine path and absent here fails --check.
REASONS = {
    # utility / movement / information: no combat or idle value, or actively harmful to a bot
    "exani tera": "blocked: magic rope moves the bot a floor (isSupportSpellBlocked)",
    "exana vita": "blocked: cancels utamo vita (isSupportSpellBlocked, product decision)",
    "exani hur": "levitate needs a direction param (hasParam); FC machine owns floor changes",
    "exiva": "find person needs a name param",
    "exiva moe res": "find fiend: needs a target name/param, information only",
    "exeta vis": "enchant staff: transforms the bot's staff item (conjuring dir, item reagent)",
    "uteta res sac": "OWNER #196: avatars are not cast by the engine (wontfix 2026-11-24; procs come from forge)",
    "uteta res ven": "OWNER #196: avatars are not cast by the engine (wontfix 2026-11-24; procs come from forge)",
    "uteta res dru": "OWNER #196: avatars are not cast by the engine (wontfix 2026-11-24; procs come from forge)",
    "uteta res eq": "OWNER #196: avatars are not cast by the engine (wontfix 2026-11-24; procs come from forge)",
    "uteta res tio": "OWNER #196: avatars are not cast by the engine (wontfix 2026-11-24; procs come from forge)",
    "utevo gran res sac": "owner 2026-12-01: not added",
    "utevo gran res ven": "owner 2026-12-01: not added",
    "utevo gran res dru": "owner 2026-12-01: not added",
    "utevo gran res eq": "owner 2026-12-01: not added",
    "utevo gran res tio": "owner 2026-12-01: not added",
    "utevo res": "summon creature needs a name param",
    "utevo res ina": "creature illusion needs a name param (cosmetic)",
    "exeta res": "challenge: blocker taunt, party/boss tactic (not selfTarget)",
    "exeta amp res": "chivalrous challenge: blocker taunt, party/boss tactic",
    "exura dis": "practise healing (lv1 rookgaard, vocation none) -- no leveled bot casts it",
    "exevo dis flam hur": "practise fire wave (rook, level<10 rule drops it)",
    "exori min flam": "apprentice's strike (lv1 rook, level<10 rule drops it at lv10+)",
    "exevo pan": "food: bots never starve (supply system feeds them)",
    "exura sio": "heal friend: party heal path names it (bot_party.cpp)",
    "exeta con": "enchant spear consumes a real spear (buildConjureTables rejects it)",
    "exevo grav vita": "wild growth rune conjure: field rune, not crafted (crafted set = combat runes)",
    "adevo res pox": "conjure rune: reagent rule",
    "utori virtu": "virtue: monk ladder (bot_monk.cpp virtueWords)",
    "utito virtu": "virtue: monk ladder (bot_monk.cpp virtueWords)",
    "utura tio": "virtue: monk ladder (bot_monk.cpp virtueWords)",
}

KV = lambda s, key: (lambda m: m.group(1) if m else "")(re.search(r"spell:" + key + r"\s*\(\s*([^)]*)\)", s))


def num_expr(expr):
    expr = expr.strip()
    if not expr:
        return ""
    if re.fullmatch(r"[\d\s*+./()-]+", expr):
        try:
            return str(int(eval(expr)))  # noqa: S307 -- digits/operators only
        except Exception:
            return expr
    return expr


def parse_spell(path):
    s = open(path, encoding="utf-8", errors="replace").read()
    words = re.search(r'spell:words\s*\(\s*"([^"]+)"', s)
    if not words:
        return None
    r = {"file": os.path.relpath(path, ROOT).replace("\\", "/"),
         "dir": os.path.basename(os.path.dirname(path)), "words": words.group(1)}
    nm = re.search(r'spell:name\s*\(\s*"([^"]+)"', s)
    r["name"] = nm.group(1) if nm else ""
    grp = re.search(r'spell:group\s*\(\s*"([^"]+)"(?:\s*,\s*"([^"]+)")?', s)
    r["group"] = grp.group(1) if grp else ""
    r["group2"] = (grp.group(2) or "") if grp else ""
    r["id"] = KV(s, "id")
    r["level"] = num_expr(KV(s, "level")) or "0"
    r["maglevel"] = num_expr(KV(s, "magicLevel"))
    r["mana"] = num_expr(KV(s, "mana")) or ("%" + KV(s, "manaPercent") if KV(s, "manaPercent") else "0")
    r["cooldown_ms"] = num_expr(KV(s, "cooldown"))
    gc = KV(s, "groupCooldown")
    r["group_cd_ms"] = ";".join(num_expr(p) for p in gc.split(",")) if gc else ""
    r["need_learn"] = "1" if re.search(r"spell:needLearn\s*\(\s*true", s) else "0"
    r["need_weapon"] = "1" if re.search(r"spell:needWeapon\s*\(\s*true", s) else "0"
    r["need_target"] = "1" if re.search(r"spell:needTarget\s*\(\s*true", s) else "0"
    r["self_target"] = "1" if re.search(r"spell:isSelfTarget\s*\(\s*true", s) else "0"
    r["has_param"] = "1" if re.search(r"spell:hasParams?\s*\(\s*true", s) else "0"
    agg = re.search(r"spell:isAggressive\s*\(\s*(true|false)", s)
    r["aggressive"] = "0" if (agg and agg.group(1) == "false") else "1"
    r["range"] = KV(s, "range")
    wod = re.search(r'revelationStageWOD\s*\(\s*"([^"]+)"', s)
    r["wheel"] = wod.group(1) if wod else ""
    other = []
    if re.search(r"getWeaponType|getSlotItem\(CONST_SLOT_LEFT", s):
        other.append("weapon-check")
    if re.search(r"getHarmony|harmony", s, re.I):
        other.append("harmony")
    if re.search(r"getVirtue|Virtue_t|VIRTUE_", s):
        other.append("virtue")
    if re.search(r"isInGhostMode|getParty\(\)", s):
        other.append("party")
    if re.search(r"conjureItem", s):
        other.append("conjure")
    if re.search(r"getStorageValue|kv\(\)", s):
        other.append("storage/kv")
    r["script_conditions"] = ";".join(other)
    vocs = re.search(r"spell:vocation\s*\(([^)]*)\)", s)
    base, prom = set(), set()
    if vocs:
        for v in re.findall(r'"([^";]+)(?:;[^"]*)?"', vocs.group(1)):
            v = v.strip().lower()
            if v in VOC_BASE:
                base.add(VOC_BASE[v])
            if v in PROMOTED:
                prom.add(PROMOTED[v])
    r["vocations"] = ";".join(v for v in VOCS if v in base)
    r["_prom"] = prom
    r["_src"] = s
    return r


def parsed_by_attack_parser(r):
    """parseLuaSpellFiles: needs COMBAT_PARAM_TYPE (not NONE), words and a CALLBACK_PARAM_."""
    s = r["_src"]
    m = re.search(r"COMBAT_PARAM_TYPE\s*,\s*(COMBAT_\w+)", s)
    if not m or m.group(1) == "COMBAT_NONE":
        return False, "parser: no COMBAT_PARAM_TYPE"
    if not re.search(r"CALLBACK_PARAM_(\w+)", s):
        # #358: condition-only damage (utori *) is kept as damage over time
        if re.search(r"Condition\s*\(\s*CONDITION_\w+", s) and re.search(r"addDamage\s*\(", s):
            return True, "dot"
        return False, "parser: no CALLBACK_PARAM_ (condition-only / custom damage)"
    area = bool(re.search(r"createCombatArea\s*\(\s*AREA_\w+", s) or re.search(r"[,(]\s*(AREA_\w+)", s))
    return True, "aoe" if area else "single"


def heal_ladder():
    src = open(os.path.join(BOT_DIR, "bot_data.cpp"), encoding="utf-8").read()
    m = re.search(r"BotEngine::getHealSpells\(.*?\n}\n", src, re.S)
    out = {}
    if not m:
        return out
    body = m.group(0)
    for blk in re.finditer(r"static const std::vector<RealHealSpell> (\w+) = \{(.*?)\};", body, re.S):
        for w in re.findall(r'\{\s*\d+\s*,\s*"([^"]+)"', blk.group(2)):
            out.setdefault(w, set()).add(blk.group(1))
    voc_of = {"mageHeals": {"MS", "ED"}, "paladinHeals": {"RP"}, "knightHeals": {"EK"}, "monkHeals": {"MK"}}
    return {w: set().union(*(voc_of.get(t, set()) for t in tabs)) for w, tabs in out.items()}


def literal_refs(all_words):
    refs = {w: [] for w in all_words}
    for fn in sorted(os.listdir(BOT_DIR)):
        if not fn.endswith((".cpp", ".hpp")):
            continue
        src = open(os.path.join(BOT_DIR, fn), encoding="utf-8", errors="replace").read()
        for w in all_words:
            if any(('"' + w + tail) in src for tail in ('"', ' \\"', ' up"', ' down"')):
                refs[w].append(fn)
    return refs


def build():
    rows = []
    for d, _, files in os.walk(SPELL_DIR):
        for f in sorted(files):
            if f.endswith(".lua") and not f.startswith("#"):
                r = parse_spell(os.path.join(d, f))
                if r:
                    rows.append(r)
    rows.sort(key=lambda r: (r["dir"], r["words"]))
    ladder = heal_ladder()
    refs = literal_refs([r["words"] for r in rows])
    conj_dirs = {"conjuring", "party"}
    for r in rows:
        paths, notes = [], []
        if r["dir"] == "house":
            r["player_spell"] = "0"
        else:
            r["player_spell"] = "1" if r["_prom"] or r["words"] == "exura dis" else "0"
        # attack table
        if r["dir"] == "attack":
            ok, why = parsed_by_attack_parser(r)
            if r["aggressive"] == "1" and r["group"] == "attack" and ok:
                paths.append("attack-" + why)
            else:
                notes.append(why if not ok else "attack: not aggressive/attack group")
        if r["words"] in ladder:
            paths.append("heal-ladder(" + ";".join(sorted(ladder[r["words"]])) + ")")
        # support pool emulation
        if r["group"] in ("support", "healing") and not r["group2"] and r["self_target"] == "1" \
                and r["aggressive"] == "0" and r["need_target"] == "0" and r["need_weapon"] == "0" \
                and r["has_param"] == "0" and r["need_learn"] == "0" and r["dir"] not in conj_dirs \
                and r["words"] not in ("exani tera", "exana vita") and r["_prom"]:
            paths.append("support-pool(idle)")
        if r["dir"] == "conjuring":
            m = re.search(r"conjureItem\s*\(\s*(\d+)\s*,\s*(\d+)", r["_src"])
            if m and m.group(1) in ("0", "3147"):
                paths.append("conjure-table")
        lits = [f for f in refs[r["words"]] if f not in ("bot_data.cpp",) or r["words"] not in ladder]
        if lits:
            paths.append("literal:" + "+".join(lits))
        r["engine_path"] = " | ".join(paths) if paths else "none"
        reason = REASONS.get(r["words"], "")
        if not paths and not reason and notes:
            reason = "; ".join(notes)
        r["reason_if_none"] = reason if not paths else ""
    return rows


COLS = ["dir", "name", "words", "vocations", "player_spell", "level", "maglevel", "mana", "cooldown_ms",
        "group", "group2", "group_cd_ms", "need_learn", "wheel", "need_weapon", "need_target",
        "self_target", "aggressive", "has_param", "range", "script_conditions", "engine_path",
        "reason_if_none", "file"]


def render(rows):
    buf = io.StringIO()
    w = csv.DictWriter(buf, fieldnames=COLS, extrasaction="ignore", lineterminator="\n")
    w.writeheader()
    for r in rows:
        w.writerow(r)
    return buf.getvalue()


def formula_parts(src):
    """Mirror of parseLuaSpellFiles' #358 formula capture (bot_engine_impl.hpp)."""
    f = src.find("function onGetFormulaValues")
    e = src.find("\nend", f) if f >= 0 else -1
    if f < 0 or e < 0:
        return [], "", ""
    call = re.search(r"return\s+(\w+)\s*\(", src[f:e])
    if call:  # `return formulaFunction(...)`: read the helper's body (energy beam/wave)
        h = src.find("function " + call.group(1) + "(")
        he = src.find("\nend", h) if h >= 0 else -1
        if h >= 0 and he >= 0:
            f, e = h, he
    locs, mn, mx = [], "", ""
    for ln in src.split("\n"):  # file-level numeric constants (`local SPELL_BASE_POWER = 50`)
        m = re.fullmatch(r"local\s+(\w+)\s*=\s*(-?[\d.]+)\s*(--.*)?", ln.rstrip("\r"))
        if m:
            locs.append((m.group(1), m.group(2)))
    for ln in src[f:e].split("\n"):
        ln = ln.rstrip("\r")
        if "--" in ln and "return" not in ln:
            ln = ln[:ln.find("--")]
        m = re.search(r"^\s*local\s+(\w+)\s*=\s*(.+?)\s*$", ln)
        if m:
            locs.append((m.group(1), m.group(2)))
            continue
        m = re.search(r"^\s*return\s+(.+?)\s*(--.*)?$", ln)
        if m:
            r, depth = m.group(1), 0
            for i, ch in enumerate(r):
                depth += ch == "("
                depth -= ch == ")"
                if ch == "," and depth == 0:
                    mn, mx = r[:i], r[i + 1:]
                    break
    return locs, mn, mx


def eval_expr(expr, env):
    """Mirror of botEvalSpellFormula: + - * / ( ), numbers, known names; anything else fails."""
    e = expr
    for a, b in (("player:getLevel()", "level"), ("creature:getLevel()", "level"),
                 ("player:getMagicLevel()", "maglevel"), ("creature:getMagicLevel()", "maglevel"),
                 ("player:calculateFlatDamageHealing()", "flatDamageHealing")):
        e = e.replace(a, b)
    if not e.strip() or not re.fullmatch(r"[\w\s.+\-*/()]*", e):
        return None
    for name in re.findall(r"[A-Za-z_]\w*", e):
        if name not in env:
            return None
    try:
        return float(eval(e, {"__builtins__": {}}, dict(env)))  # noqa: S307 -- grammar checked above
    except Exception:
        return None


def flat_damage_healing(level):
    """Mirror of Player::calculateFlatDamageHealing (player.cpp): level/5, smaller factor per tier from 500."""
    agg, base, factor, threshold, step, tier = 0.0, 0, 1 / 5, 500, 600, 1
    while level >= threshold:
        base, factor = threshold, 1 / (5 + tier)
        agg += threshold * (1 / (5 + tier - 1))
        tier, threshold, step = tier + 1, threshold + step, step + 100
    return min(math.ceil(agg + (level - base) * factor), 65535)


# Reference characters for --order (stats a bot of that level typically carries here).
REF_CHARS = {
    "MS": dict(level=300, maglevel=95, skill=20, attack=0),
    "ED": dict(level=300, maglevel=95, skill=20, attack=0),
    "RP": dict(level=300, maglevel=30, skill=110, attack=50),
    "EK": dict(level=300, maglevel=12, skill=110, attack=50),
    "MK": dict(level=300, maglevel=12, skill=110, attack=50),
}


def choice_order(rows):
    """Expected damage per resolved attack spell for each reference character, best first: the order
    selectAttackSpell / selectAoeSpell rank them in when everything is off cooldown and in range."""
    out = []
    for voc, ch in REF_CHARS.items():
        env = dict(ch, magicLevel=ch["maglevel"], magLevel=ch["maglevel"], factor=1.0,
                   flatDamageHealing=flat_damage_healing(ch["level"]))
        ranked, dots = [], []
        for r in rows:
            if voc not in r["vocations"].split(";") or not r["engine_path"].startswith("attack-"):
                continue
            if int(r["level"] or 0) > ch["level"] or (0 < int(r["level"] or 0) < 10):
                continue
            kind = r["engine_path"].split()[0].replace("attack-", "")
            if kind == "dot":
                tot = dur = 0.0
                for cnt, iv, dmg in re.findall(r"addDamage\s*\(\s*(math\.random\s*\([^)]*\)|[^,]+?)\s*,\s*(\d+)\s*,\s*(-?[\d.]+)\s*\)", r["_src"]):
                    m = re.search(r"math\.random\s*\(\s*(\d+)\s*,\s*(\d+)", cnt)
                    n = (int(m.group(1)) + int(m.group(2))) / 2 if m else float(cnt)
                    tot += n * abs(float(dmg))
                    dur += n * float(iv)
                dots.append((tot, dur, r["words"]))
                continue
            locs, mn, mx = formula_parts(r["_src"])
            loc_env = dict(env)
            for name, e in locs:
                v = eval_expr(e, loc_env)
                if v is not None:
                    loc_env[name] = v
            a, b = eval_expr(mn, loc_env), eval_expr(mx, loc_env)
            if a is not None and b is not None and (abs(a) + abs(b)) > 0:
                ranked.append(((abs(a) + abs(b)) / 2, r["words"], kind + ",f"))
            else:
                ranked.append((-1, r["words"], kind + ",coef-fallback"))
        # botDotDeliveredShare: a DoT scores payload x min(1, ttk / duration), ttk = HP / bestStrike x 2 s.
        # It wins over the best strike above this target HP (never when payload <= best strike).
        best = max([t[0] for t in ranked if t[0] > 0 and "aoe" not in t[2]] or [0])
        for tot, dur, w in dots:
            if tot <= best or best <= 0:
                note = f"dot(total {dur / 1000:.0f}s; never beats the best strike {best:.0f})"
            else:
                note = f"dot(total {dur / 1000:.0f}s; beats the best strike {best:.0f} above target HP {best / tot * dur / 2000 * best:.0f})"
            ranked.append((tot, w, note))
        ranked.sort(key=lambda t: -t[0])
        out.append(f"{voc} {ch}:")
        for dmg, w, how in ranked:
            out.append(f"   {('%.0f' % dmg) if dmg >= 0 else '   ?':>7}  {w:<22} {how}")
    return "\n".join(out)


def main():
    rows = build()
    if "--order" in sys.argv:
        print(choice_order(rows))
        return
    text = render(rows)
    bad = [r for r in rows if r["player_spell"] == "1" and r["engine_path"] == "none" and not r["reason_if_none"]]
    if "--check" in sys.argv:
        cur = open(OUT, encoding="utf-8").read() if os.path.exists(OUT) else ""
        stale = cur != text
        for r in bad:
            print("UNCOVERED:", r["words"], r["file"])
        print(f"rows={len(rows)} uncovered={len(bad)} stale={int(stale)}")
        sys.exit(1 if (stale or bad) else 0)
    open(OUT, "w", encoding="utf-8", newline="").write(text)
    none = [r for r in rows if r["player_spell"] == "1" and r["engine_path"] == "none"]
    print(f"wrote {OUT}: rows={len(rows)} player-spells={sum(r['player_spell']=='1' for r in rows)} "
          f"no-engine-path={len(none)} uncovered(no reason)={len(bad)}")
    for r in none:
        print(f"  NONE {r['words']:<24} {r['vocations']:<14} lv{r['level']:<4} {r['reason_if_none'] or '<<NO REASON>>'}")


if __name__ == "__main__":
    main()
