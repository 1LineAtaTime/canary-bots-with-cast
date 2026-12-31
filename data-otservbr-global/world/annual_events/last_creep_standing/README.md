# Annual Events - Last Creep Standing

The map of Last Creep Standing, Kurik's monthly world task
north of Darashia (the 20th to the 25th, not in March, September and October). The script is
`data-otservbr-global/scripts/annual_events/last_creep_standing/last_creep_standing.lua`.

## The event map: `stage.otbm`

One standalone map, editable in RME, loaded like any other map (owner rule, 2026-12-16): **at a server start on a day
the event is on** (`AnnualEvents.register` `overlay`, `data-otservbr-global/lib/others/annual_events.lua`), never at a live start, and
never removed at the event's end: a later server start outside the window simply does not load it.

| place | where | in `stage.otbm` |
|---|---|---|
| the stairs north of Darashia | 33261-33262,32363,7 -> floor 8 -> floor 9 | no (Canary's `otservbr.otbm`) |
| Casper's room (the coloured carpet) | 33253-33269 x 32353-32367, floor 9 | the room is `otservbr.otbm`'s; the map adds the eight dummies and the two rule books (`casper.txt`) |
| the reward room | 33255-33265 x 32355-32369, floor 10 | the room is `otservbr.otbm`'s; the map adds the reward chest 2478 (action id 52401) at 33260,32357 |
| Kurik's illusionist stage | 33240-33281 x 32337-32379, floor 11 | **all of it** (`stage.txt`): 1806 tiles |

Casper himself is the only thing the script still places (at activation, 33261,32364,9); the slime puddles and the
magic floor come and go with a round. The script reads the white start floor (409), the magic floor (429) and the
teleporters from the loaded map (`scanStage`).

## Sources

- **Shape**: the tibia-map-data minimap (`tibiamaps/tibia-map-data`, MIT), floor 11 (colours)
  and its walkability layer `floor-11-path.png` (checked: every walkable tile of ours is walkable there; the only
  differences are 20 single blocked minimap tiles inside the chamber/rooms, see "Open points").
- **Looks**, checked side by side against the footage (comparisons in
  `<workspace>\research\event_maps_verify\last_creep_standing\compare\`):
- The the official quest details pictures (`Last_creep_standing_2.jpg`, `Last_Creep_Standing_Creatures.jpg`) and
  the official direction table; the rule book text: Last Creep Standing (Book).
- Fermantor's the community post "Last Creep Standing World Event (Darashian Journey)" (2013-08-29, TFS 0.x) is the only
  prior art: their map lacked the stage. It gave the magic tile ids (old server ids 13272-13280 = Canary's client
  ids 12285-12293) and the round / cycle / kick structure; no code was copied.


## What is where

| tile | Canary ids |
|---|---|
| central chamber and side rooms | stone tile 429 (magic tiles 12285-12293, random and self-decaying, during a round) |
| the 3 x 3 start tiles at the centre | white marble floor 409 ("Use your wand of tricks while standing on the white ground floor") |
| the eight teleporters (N 33261,32348, NE 33270,32349, E 33271,32358, SE 33270,32367, S 33261,32368, SW 33252,32367, W 33251,32358, NW 33252,32349) | 429 + magic forcefield 1949 (the script's step-in event decides) |
| the 16 dummies beside the teleporters | 429 + the dummy of the nearest teleporter's creature (12047-12056) |
| the walls | earth 101 with CipSoft's earth faces 4417 / 4418 / 4425 (64 px pieces, so each stands on the tile south-east of its earth tile, as on Canary's own maps) |
| side-room corners | fire basin 2112 (footage) |

## Files

| file | what |
|---|---|
| `stage.otbm` | the event map (built from its map specs `stage.txt` + `casper.txt` with the event-map builder of the development repository) |

Built with the event-map builder of the development repository (every id is checked against
`appearances.dat` and `items.xml`).

## Open points

- The white start floor: the footage shows a neutral white; 409 is a little cream. No closer ground was found.
- The minimap's walkability layer has ~20 single blocked tiles inside the chamber and the side rooms that are
  asymmetric (e.g. 33260,32348 next to the N teleporter but not its mirror 33262,32348); they are left walkable
  (decoration or recording noise, not visible in the footage).
