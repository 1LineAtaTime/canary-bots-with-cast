# Third-Party Notices

This project (a fork of Crystal Server) bundles or derives data from the
third-party sources listed below. The original upstream Crystal Server code and all
modifications in this fork are distributed under **GPL-3.0** (see `LICENSE`; upstream Crystal
Server moved from GPL-2.0 to GPL-3.0 in December 2026).

## Upstream projects

- **Crystal Server** — https://github.com/zimbadev/crystalserver — GPL-3.0 (GPL-2.0 before
  December 2026). This repository is a fork; all server code and modifications inherit its license.
- **Canary** — https://github.com/opentibiabr/canary — GPL-2.0. The bot-player and cast
  systems were first written on Canary (our
  [canary-bots-with-cast](https://github.com/1LineAtaTime/canary-bots-with-cast) fork) and
  ported to Crystal Server here; a few Canary fixes were cherry-picked with their authorship kept.

## Bot behaviour designs

- **Deletera** (OT server). Several bot behaviours were modelled on its bot system: condition
  cures, monster retaliation outside hunts, a data-only reload and a reset command. Thanks to its
  developers.

- **AzerothCore mod-playerbots** (https://github.com/mod-playerbots/mod-playerbots). The seasonal
  event strategies (trigger nodes + multipliers per event stage) and the single `/event` GM
  command follow its raid strategies and AzerothCore's `.event` command. No code was copied.

## Bundled bot data — community waypoint scripts

The bot hunt routes, target definitions, and city-navigation waypoints shipped in
`data/bot/authored/` were derived (parsed and transformed) from **publicly shared
community cavebot scripts** — waypoint files and routes shared by the OTServ and
Tibia community and in public script collections.

This data is the single largest third-party contribution to this project. The
original authors recorded these routes by hand, walking every corridor, and chose
to publish them for free. We are grateful, and we redistribute the transformed
result in the same spirit.

Per-row data-provenance fields (`source`, `source_file`) are generic in the
distributed data — they identified the local import batch, not an author, and
carried no attribution value. Attribution is therefore given here collectively.
**If you recognise your work in this data and would like specific credit, or
would like it removed, please open an issue.** Redistributors should verify the
licensing of any third-party-derived data they reuse.

Recording new routes for this server is done with the
[OTClient Redemption](https://github.com/opentibiabr/otclient) cavebot, whose
`.cfg` format the bundled importer (`tools/cfg_importer/`) reads directly
([CrystalOTC](https://github.com/zimbadev/CrystalOTC) derives from it).

## Bundled market price data

The market item-price reference data in
`database/bots/crystal_bots.sql` (its `11_bot_market_item_prices` part and the
market prices of its `32_canary_prod_state` part) is derived in part from the Tibia
community wiki (tibiawiki / `tibia.fandom.com`), which is licensed under
**Creative Commons Attribution-ShareAlike 3.0 (CC BY-SA 3.0)**:
https://creativecommons.org/licenses/by-sa/3.0/

Attribution: **Tibia Wiki / Fandom** (`tibia.fandom.com`) contributors. Per
CC BY-SA 3.0, this derived data is provided under the same ShareAlike terms.

## Bundled house content

House NPCs and house decoration items used by the bot house system are credited
to **Gunzodus** (community content). Used with thanks; redistributors should
verify the current upstream licensing/terms.

## Bundled web assets (world-map page)

The MyAAC "World Map" plugin under `deployment/web/plugins/worldmap/` bundles two
third-party assets:

- **Leaflet 1.9.4** — https://leafletjs.com — **BSD-2-Clause**,
  (c) 2010-2023 Volodymyr Agafonkin, (c) 2010-2011 CloudMade.
  Bundled unmodified as `static/leaflet.js` and `static/leaflet.css`. This is the
  repository's first vendored JavaScript dependency.

- **tibia-map-data** (per-floor minimap renders, `static/floors/floor-NN.png`) —
  https://github.com/tibiamaps/tibia-map-data — **MIT**. The page carries a
  visible attribution to the tibia-map-data project.

Not bundled, and deliberately excluded from this repository (see `.gitignore`):
the world-map "Overview" background `map_big.jpg` is **CipSoft artwork** (the
official Tibia world map). It is self-hosted on the private server only and is not redistributed
here.

## Expert PvP

The Expert PvP rules and the first bot integration are by **TinRulera**
(https://github.com/TinRulera/crystalservertin, branches `tinrulera-expert-pvp` and
`lineataTIN`), cherry-picked with their authorship. They build on Crystal Server
pull request 813 by **jprzimba** and pull requests 1076, 1082 and 1094 by **Jattartajjar**.
GPL-3.0, as the server itself.

## Acknowledgements

Some bot routes and ideas were adapted from work shared by community authors,
including **Gesior**'s Thais bot. Thanks to those community authors — see
"Bundled bot data" above.

The World Map page (`deployment/web/plugins/worldmap/`) was designed after
AzerothCore's player map — **DustinsAzerothMap**
(https://github.com/DustinHendrickson/DustinsAzerothMap, Dustin Hendrickson) and
the **azerothcore/playermap** it fixes (https://github.com/azerothcore/playermap,
originally by Dmitry Koterov, later maintained by Helias). No code was copied:
what we took is the approach — query the position columns the core already
persists, and plot them over a static map image. Thanks to those authors.

## Game client & web

The source tree does not bundle a game client or the MyAAC web framework. It
references them; install them from their own upstream projects under their own
licenses (see the setup documentation). No release ships a client or Tibia client assets:
use your own [CrystalOTC](https://github.com/zimbadev/CrystalOTC) copy, under its own license.
