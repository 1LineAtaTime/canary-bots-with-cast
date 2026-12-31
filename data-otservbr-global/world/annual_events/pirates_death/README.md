# Annual Events - A Pirate's Death to Me

The map of A Pirate's Death to Me, the Ghost Captain's world
task (Friday -> Monday when the Friday is the 18th-23rd of a month). The script is
`data-otservbr-global/scripts/annual_events/pirates_death/pirates_death.lua`.

## The event map: `pirates_death.otbm`

One standalone map, editable in RME, loaded like any other map (owner rule, 2026-12-16): **at a server start on a day
the event is on** (`AnnualEvents.register` `overlay`), never at a live start, and never removed at the event's end: a later
server start outside the window simply does not load it.

| place | where | in the map |
|---|---|---|
| Smaralda's tent south of the Thais lighthouse | 32228-32233 x 32291-32298, floor 7 (roof floor 6) | the tent (`tent.txt`): Canary's own tent walls (as the tent at 32068-32076,32018-32025,7), carpets, the big table with the crystal ball (9105, action id 52501), candelabrum, chair, wardrobe, barrel, hide, stones; the two glowing switches; the roof |
| the Ghost Captain's cave under Calcanea | 32156-32180 x 32294-32321, floor 8 | the cave (`cave.txt`) |
| the ghost ship | 32188-32226 x 32300-32322, floors 11-14 | the ship (`ship.txt`) |

The script still places Smaralda (32235,32295,7, outside the tent as in the footage and officially), the two Ghost
Captains (once the map is in) and everything a journey uses (flame, kit, duster, bats, rats, wraiths). It reads the
switches, the lever, the exit, the vortices, the grates and the deck tiles from the loaded map (`scanMap`).

## Sources

- **Shape**: the tibia-map-data minimap (`tibiamaps/tibia-map-data`, MIT): floor 8 (the cave),
  floors 11-14 (the ship), the red outline on floor 7 (the tent); the cave's walls checked against the walkability
  layer `floor-08-path.png`.
- **Looks**, checked side by side against the footage (comparisons in
  `<workspace>\research\event_maps_verify\pirates_death\compare\`):
- The the official quest details pictures (`Quest3.jpg`, the lever and the plates; `Upper_deck_2.png` and
  `A_Pirate's_Death_to_Me_Trapped_Soul_Spark.png`, the core in its bone cage; `Pwq1.jpg`, the purple flame and its
  charging plank) and the middle-deck minimap marks on the official quest details.
- The NPC lines: the official Smaralda dialogue, the official Ghost Captain dialogue and s2ward/tibia
  `data/npcs/text/Thais/Smaralda.txt`. The guide book (on its stone block in the cave): the official data "A Pirate's Death to
  Me (Book)".


## What is where

| floor | what |
|---|---|
| 7 | the tent; the two glowing switches 10145 (action id 52502) at 32230/32231,32296 |
| 8 | the cave: the pool north (cave water 4597-4602), the corridor (lit torches 2921), the hall (cave floor 351-355, CipSoft's earth edge pieces 5631-5648 on the blocked edge row, earth 101 beyond), skull pillars 7058, the guide book on a stone block (2342 + 2821) at 32163,32311, the plank 5299 and the way back (magic forcefield 1949, action id 52505, no edge piece under it) at 32174/32175,32311, the lever block (2342 + lever 2772, action id 52504) at 32167,32317 and the four glowing switches (10145, action id 52503) at 32168-32171,32317 |
| 11 | the captain's cabin (the second Ghost Captain at 32214,32312) |
| 12 | the upper deck: the core's tile, the telescopes 938 (action id 52506) at x 32201/32205/32209/32213, y 32307 |
| 13 | the middle deck: the charging plank (8308, action id 52507) at 32196,32312, the three shrines 12136 / 12238 / 12242 (action id 52508), five iron grates 12065 (action id 52510), six spectral vortices 12135 (action id 52509) |
| 14 | the lowest deck, afloat |

The decks are the planks 8308-8312 (footage); ladders 1948 under trapdoors 432 between the floors.

## Files

| file | what |
|---|---|
| `pirates_death.otbm` | the event map (built from its map specs `cave.txt`, `ship.txt`, `tent.txt` and the book text `guide_book.txt` with the event-map builder of the development repository) |

Built with the event-map builder of the development repository.

## Open points

- **The ship's hull** is still the minimap hand-map (diagonal rail pieces 4881-4920 picked per tile). The 2016
  footage (a video) shows a stepped hull of window walls with moss, cannons and a figurehead at the bow;
  the deck texture matches, the hull does not yet.
- Outside the tent the footage shows a cart, crates, lying barrels and red flowers; they are not on the map yet (the
  sprite match was not confident enough for exact ids).
- The corridor north of the hall: the minimap's walkability layer has it one tile wide at x=32169; ours is the same,
  but its north end meets the pool one tile earlier than on the minimap.
