# Annual Events - Orcsoberfest

The Orcsoberfest island (update 12.20, "Secluded Island" in
the client's world areas), loaded only while the event runs (2nd -> 3rd Friday of March and October). It
uses the same coordinates as [Percht Island](../winterlight_solstice/README.md). Winterlight Solstice
(December) and the Orcsoberfest windows never overlap (dates in `data/json/eventscheduler/events.json`; checked for 2026-2031).

## Credits

The map is by **✶ LuN**, shared on 2026-03-12
: the 12.20 island
with no spawns, NPCs or scripts. Its RME town "Orcsober Fest" marks it. `island.otbm` is generated from that
file. The original is not edited and is not in the repository.

## Files

| file | what |
|---|---|
| `island.otbm` | the overlay (generated): z1-7 from LuN's map, plus LuN's z8 rooms moved to z10 |
| `percht_clear.lua` | the generated list of Percht Island tiles that the overlay does not cover: runs `{z, y, x0, x1}` |
| `island-monster.xml` | spawns: own defaults, see below |
| `island-npc.xml` | Xaver (official position) |

## Placement

- LuN's local coordinates + **(32742, 29972)** puts the island on Canary's Percht Island. That offset came
  from a land-mask correlation against `winterlight_solstice/island.otbm` (10395 tiles overlap).
- Real Tibia = LuN + (32688, 29965), checked against the tibia-map-data `orcsoberfest-island` markers. So
  Canary = real Tibia + **(54, 7)** here; event positions officially are shifted the same way. For
  example, Xaver's official position 33776,31075,7 becomes 33830,31082,7.
- LuN's z8 floor holds the game rooms. At the surface offset they would overlap Soul War rooms on z8, so the
  generator moves them to **z10** (offset 32650, 29972, +2), where the base map is empty. Solid rock (1128)
  is dropped.
- The base `otservbr.otbm` keeps Percht Island all year. The overlay replaces z1-7 of the island tiles it
  covers. At activation `orcsoberfest.lua` removes the Percht tiles that are left over on z5/z6 (mountain
  tops) and z8/z9 (caves): the ground and every item, about 18.2k tiles. The z7 leftovers are sea and stay.
- The overlay is boot-only (owner rule 2026-12-16, as every event map): the island and the Feeding Grounds load at a
  server start on a day the event is on, and are not loaded by a later start outside the window (Percht Island is
  back then). They are never removed at the event's end.
- Towns, waypoints and zones of LuN's map are not copied. LuN's town 1 would rename Canary's town 1.

## Missing

- `island-monster.xml` is an **own default** (44 spawns: celebrating orgers around the games, cows and roast
  pork at the farm, sheep, bears, bandits and smugglers), because the official data has no spawn map of the island.
