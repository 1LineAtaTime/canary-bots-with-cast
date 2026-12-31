# Client setup — CrystalOTC (or OTClient Redemption on Linux)

Players (and cast spectators) connect with an OpenTibia client that speaks Crystal Server's
**protocol 15.30**.

## 1. Download

- **CrystalOTC** (Windows): https://github.com/zimbadev/CrystalOTC (its `latest` release ships
  `CrystalOTC-windows.zip`). **CrystalOTC has no Linux build**: on Linux compile it from source
  (its README, *Building: Linux*), run the Windows build under Wine/Proton, or use
  **OTClient Redemption** (https://github.com/opentibiabr/otclient), which has native Linux builds.
- Either client must be set to protocol **1530**; the 15.30 assets go under `data/things/1530/`.

## 2. Game assets (`data/things/1530/`)

Neither client ships Tibia's graphics. CrystalOTC needs `data/things/1530/` (appearances,
sprites, static data) and, for the minimap, `data/things/1530_mapview/`; its README links an
archive with both. Sound effects need the `sounds-<hash>.dat` named by
`data/sounds/catalog-sound.json`, next to it (everything else works without it).

```
<OTClient-Redemption>/data/things/1100/Tibia.dat
<OTClient-Redemption>/data/things/1100/Tibia.spr
```

Where to obtain / how to extract them:
- https://downloads.ots.me/?sort_by=mod&sort_as=asc&dir=data/tibia-clients/dat_and_spr/
- https://github.com/dudantas/tibia-client/releases/tag/15.11.c9d1cf
- https://github.com/opentibiabr/otclient/wiki/Tutorial-Protocol-12.x-assets

> These are CipSoft assets — obtain them from a source you are entitled to; they
> are not redistributed here. (The one-install flow on the `dadsmmolab` branch,
> `guides/tibia/install-tibia.sh`, downloads CrystalOTC's `data/things` for you.)

## 3. Point the client at your server

Edit the client's `init.lua` so it logs in through the web login service (this is
also what enables the `@cast` spectator flow). For a **local** install use
`127.0.0.1`; for a remote server use its address. Put the block right before the
`g_app.setName(` line, so it wins over the client's own `Servers_init`. CrystalOTC
builds the login URL as `<key>:<port>`, so the key carries no port of its own.

```lua
-- updater / services
Services = Services or {}
Services.status        = "http://127.0.0.1/login.php"
Services.websites      = "http://127.0.0.1/?subtopic=accountmanagement"
Services.createAccount = "http://127.0.0.1/clientcreateaccount.php"
Services.getCoinsUrl   = "http://127.0.0.1/?subtopic=shop&step=terms"

Servers_init = {
    ["http://127.0.0.1/login.php"] = {
        ["port"] = 80,
        ["protocol"] = 1530,
        ["httpLogin"] = true,
    }
}
```

`login.php` is the cast-aware MyAAC login service shipped at
`deployment/web/login.php` (it intercepts the `@cast` account and returns the
list of broadcasting characters, including bots). It hands the client the world
of Crystal's `worlds` table row for `worldId` (name, address, game port) and only
that world's characters. Make sure your web server is serving it at the address above.

## 4. Spectate (cast)

To watch a live character, log in with the account name **`@cast`** or
**`@livestream`** (no password) and pick a character from the list. Bots appear
there and wake on click; they are watched through the bot camera. Human
broadcasters use the server's native livestream (`!livestream on`), and a
viewer who picks one lands in that livestream. Until the old human `/cast` is
retired (#163), `/cast on` still works too.

## 5. Event calendar fix

The client's event calendar drops every event that crosses New Year (Christmas, Winterlight
Solstice, New Year) and draws next year's events on this year's pages. Copy
`deployment/otclient_mods/client_calendarfix/` into the client's `mods` folder to fix it (details in
that folder's `README.md`; the portable package includes it).

## 6. Spell words

CrystalOTC saves its options *Show Spells* and *Show Spells of Others*, but does not use them, and it draws
spell words in yellow whatever the server says. This repairs both, with Python 3 and the client closed:

```
python deployment/client/fix_spelltext.py <client>/modules/game_console/console.lua
```

The options then hide the words in the game window (the chat keeps them), and `emoteSpells = true` in
`config.lua` makes them orange (default `false`: yellow).
