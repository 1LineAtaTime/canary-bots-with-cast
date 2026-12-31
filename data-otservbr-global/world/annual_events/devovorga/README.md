# Annual Events - Rise of Devovorga

The five surface portals of Rise of Devovorga (September 1 -> 7),
loaded only while the event runs. The script is `data-otservbr-global/scripts/annual_events/devovorga/devovorga.lua`.

## Credits

The map is **"[9.6] Devovorga All Areas" by Wangsta** (2012): all Devovorga areas (the Vengoth lair, the
five incarnation lairs and their portals) as a 9.6 map, no scripts. Areas are marked with item 11794. The original
is not in the repository. `portals.otbm` is generated from it.

## Item ids

Wangsta's map uses 9.6 **server** ids. `devovorga_overlay.py idmap` maps them through the TFS v1.4.2 `items.otb`
(append-only, so the 9.6 server ids are still in it) to client ids, and checks each against Canary's `items.xml`
and `appearances.dat` (the item exists, the ground flag agrees). Result:
**1085 ids, all mapped, none failed**. 219 names differ only because Canary's `items.xml` leaves the item unnamed
or uses a generic name. Every id the overlay places was checked by hand:

| id | Wangsta (9.6) | Canary |
|---|---|---|
| 10838 / 10839 | skull pillar | skull pillar |
| 10842 | energy gate | dimensional portal (the same sprite) |

## Comparison with Canary's world map

Canary's `otservbr.otbm` (the real map) already has all six lairs at the same coordinates. Tile by tile
(`devovorga_overlay.py build`):

| area | Wangsta tiles | identical | differ | not on Canary |
|---|---:|---:|---:|---:|
| Vengoth: Devovorga's lair | 8319 | 4342 | 122 | 3855 |
| Soul portal (Anmothra), Plains of Havoc | 1073 | 824 | 4 | 245 |
| Fury portal (Irahsae), Drefia | 4552 | 1981 | 2571 | 0 |
| Dark Knowledge portal (Teneshpar), Folda | 4605 | 2977 | 1327 | 301 |
| Power portal (Chikhaton), Edron | 3101 | 1274 | 244 | 1583 |
| Hatred portal (Phrodomo), Ghostlands | 2044 | 1045 | 999 | 0 |
| Yalahar south (no event content) | 6550 | 6356 | 193 | 1 |

- "not on Canary" is filler around the areas (pitch black gap 8811, earth 101): not copied.
- "differ" is ground/wall variants, and newer content on Canary (Drefia z9/z10, the Ghostlands z8): **Canary wins**,
  nothing of Wangsta's is copied there.
- The only event content Canary lacks are the five surface portals. They are the overlay, 13 tiles: Canary's own
  tile plus Wangsta's items, so nothing of the base tile is lost:

| portal | tiles (z7) |
|---|---|
| Dark Knowledge (Teneshpar), Folda | 31964,31581-31583 |
| Hatred (Phrodomo), Ghostlands | 32168,31828-31830 |
| Soul (Anmothra), Plains of Havoc | 32628,32328-32330 |
| Fury (Irahsae), Drefia | 32975,32429 (the gate; Canary has the pillars) |
| Power (Chikhaton), Edron | 33326,31740-31742 |

- Not copied: Wangsta's "slain incarnation" blob (11325) at 31954,31557,8.
- The Vengoth energy gate and the gates inside the lairs are on Canary's base map.

## Loading

`devovorga.lua` declares the overlay (`area = "devovorga"`). Like the Orcsoberfest and Percht islands it is
**boot-only** (owner rule 2026-12-16, as every event map): the portals load at a server start on a day the event is
on (also when the window opens later that day) and stay until the next restart, also after the event's end; a start
on a day outside the window has none. The
script's step-in events work on the position, so a portal tile without its item does nothing.

## Re-check against footage (2026-12-16 follow-up)



## Regenerate

```
```
