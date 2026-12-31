# Annual Events - Nimmersatt's Lair

The map of Nimmersatt's Lair, a world-quest raid every 6
months: Banor's Eye (an Ice Island north-west of Carlin) and the dragon cave under it. The script is
`data-otservbr-global/scripts/annual_events/nimmersatt/nimmersatt.lua`.

## Credits

- **The cave** is in no map we found (the community, GitHub, the community). It is the event map
  `lair.otbm`, rebuilt tile by tile from:
  - the tibia-map-data minimap (`tibiamaps/tibia-map-data`, MIT): floor 8 colours for the
    materials and the **walkability layer `floor-08-path.png` for every wall**: a tile is walkable in our map exactly
    when it is walkable there (checked by `walkcheck.py` in the research folder; the only differences are the three
    snow heaps, the lava wall line and five single tiles in the lair, see "Open points");
  - the positions the official data ("Invasoes em Carlin") gives (the snow heaps, the lava wall).


## Files

| file | what |
|---|---|
| `lair.otbm` | the cave, built from its map spec with the event-map builder of the development repository |

## The island

Mifuno's island is **already on Canary's `otservbr.otbm`**, tile for tile (checked once with a tile comparison, with
Mifuno's offset +31219,+30557): of the file's 1702 tiles 1439 are identical and 263 differ only in the water
variant (4609-4614 vs 4597-4602), none is missing. All 43 ids exist in Canary's `appearances.dat` (client ids, no
conversion). So nothing of the island is loaded or copied: without Rascalio nobody reaches it. Compared with the
tibia-map-data minimap it is a little larger than the real island (604 land tiles against 453), but it holds the
frozen lake with the hole at its real place (32252,31588,7).

## The cave: `lair.otbm`

Loaded like any other map (owner rule, 2026-12-16): **at a server start on a day the event is on** (the window starts
at a random time of its day: the map is loaded at the start of that day, `AnnualEvents.register` `overlay`), never at a live
start, and never removed at the event's end. Without it (a live start) the hole in the lake stays shut.

| what | Canary ids |
|---|---|
| the south: cave floor | 351-355, earth 101 beyond the blocked edge row with CipSoft's earth edge pieces (5631-5648) |
| the north: the ice field | ice 6683-6686, the snow wall 6838 beyond the blocked edge row with the snow edge pieces (6822-6829); cave floor meeting ice: the ice edge pieces 6695-6702 |
| the nests (footage: round tan nests on the ice and on the floor) | sand 231 with the sand edge pieces 979-987 on the 8 tiles round each sand tile |
| grey rock (minimap grey) | mountain 1128 |
| the three snow heaps (officially: 32244,31566 / 32243,31559 / 32238,31557) | ice + snow heap 611 (action id 52301) |
| the stair under the hole | 32252,31588: cave floor + ladder 1948 |
| the lava wall line | x=32260, y 31582-31587: cave floor (the script puts the Lava Wall creature at 32260,31586 and lava wall items 5011 on the other five while the heist runs) |
| the lair (the east room) | cave floor; the reward chest 19250 at 32266,31586 and two hoards of dragon gold 21964 are script-placed once the wall falls |

The edge rows follow CipSoft's own layout (checked on Canary's caves against the same walkability layer): walkable
floor, then the blocked edge row (floor + edge piece; the minimap's dark ring), then the wall. With the wall up, the
lair is sealed (a BFS from the ladder reaches 939 of the 1092 walkable tiles; the lair only after the wall falls).

## Open points

- Five single tiles in the lair (32262,31580 / 32259,31584 / 32262-32263,31587 / 32260,31592) are blocked on the
  minimap's walkability layer and walkable here: decoration in the real lair that no footage shows clearly.
- Single grey minimap tiles inside the ice field are plain mountain 1128; the footage shows small rock piles there.
