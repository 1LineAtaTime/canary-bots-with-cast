# Client setup — OTClient Redemption

Players (and cast spectators) connect with an OpenTibia client. We use
**OTClient Redemption**.

## 1. Download

- OTClient Redemption: https://github.com/opentibiabr/otclient
  (use a release build, or build from source per its README).
- The server speaks **protocol 15.32** (`CLIENT_VERSION 1532`). Use an OTClient build that supports it;
  builds from before 4.1 also lack the tactics payload (`GameTacticsWithoutFightMode`), so the server
  misreads their fight/chase/secure modes. The 15.32 assets go under `data/things/1532/`.

## 2. Game assets (`Tibia.dat` / `Tibia.spr`)

OTClient does not ship Tibia's graphics. The server is **Canary protocol 15.x**;
OTClient Redemption stores the matching `Tibia.dat` / `Tibia.spr` under its
`data/things/1100/` folder. Obtain those two files and place them there:

```
<OTClient-Redemption>/data/things/1100/Tibia.dat
<OTClient-Redemption>/data/things/1100/Tibia.spr
```

Where to obtain / how to extract them:
- https://downloads.ots.me/?sort_by=mod&sort_as=asc&dir=data/tibia-clients/dat_and_spr/
- https://github.com/dudantas/tibia-client/releases/tag/15.11.c9d1cf
- https://github.com/opentibiabr/otclient/wiki/Tutorial-Protocol-12.x-assets

> These are CipSoft assets — obtain them from a source you are entitled to; they
> are not redistributed here. (The Docker / one-install flow on the `dadsmmolab`
> branch can fetch and place them automatically from a `CLIENT_ASSETS_URL` you set.)

## 3. Point the client at your server

Edit the client's `init.lua` so it logs in through the web login service (this is
also what enables the `@cast` spectator flow). For a **local** install use
`127.0.0.1`; for a remote server use its address.

```lua
-- updater / services
Services = {
    --updater = "http://127.0.0.1/api/updater.php",
    status = "http://127.0.0.1/login.php",
    websites = "http://127.0.0.1/?subtopic=accountmanagement",
    createAccount = "http://127.0.0.1/clientcreateaccount.php",
    getCoinsUrl = "http://127.0.0.1/?subtopic=shop&step=terms",
}

Servers_init = {
    ["http://127.0.0.1/login.php"] = {
        ["port"] = 80,
        ["protocol"] = 1532,
        ["httpLogin"] = true,
    }
}
```

`login.php` is the cast-aware MyAAC login service shipped at
`deployment/web/login.php` (it intercepts the `@cast` account and returns the
list of broadcasting characters, including bots). Make sure your web server is
serving it at the address above.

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
that folder's `README.md`).

## 6. Spell words in CrystalOTC

Only for players who use [CrystalOTC](https://github.com/zimbadev/CrystalOTC). It saves its options
*Show Spells* and *Show Spells of Others*, but does not use them, and it draws spell words in yellow
whatever the server says. This repairs both, with Python 3 and the client closed:

```
python deployment/client/fix_spelltext.py <client>/modules/game_console/console.lua
```

The options then hide the words in the game window (the chat keeps them), and `emoteSpells = true` in
`config.lua` makes them orange (default `false`: yellow).
