# Client setup

Players (and cast spectators) need a client for the server's protocol.

## 1. Which client

| Server | Client |
|---|---|
| **beta** (protocol 15.32) | The official 15.32 client: [tibia-client 15.32.fc9100](https://github.com/dudantas/tibia-client/releases/tag/15.32.fc9100) |
| **latest release** (protocol 15.00) | [OTClient Redemption](https://github.com/opentibiabr/otclient) or an official 15.00 client |

**OTClient and 15.32:** OTClient Redemption 4.2 (November 2026) knows protocols up to 15.25. Adding 15.32 to its version list
is not enough: creatures carry new fields since 15.30, so it gets into the game and then misreads what it sees. It also cannot
read the `staticdata` file of 15.32. Use it with beta once a version supports 15.32.

**Older clients:** upstream Canary also accepts 11.00 and 8.60 clients on their own ports (`allowOldProtocol`, see
[multiprotocol.md](../../docs/systems/multiprotocol.md)). We have not tested those with bots or cast.

## 2. Game assets for OTClient

OTClient does not ship Tibia's graphics. From protocol 12.81 on it reads the `assets` folder of the official client of the same
version (`catalog-content.json`, `appearances-*.dat`, the sprite files). Copy the content of that folder to:

```
<OTClient>/data/things/<version>/        e.g. data/things/1500/
```

How to: https://github.com/opentibiabr/otclient/wiki/Tutorial-Protocol-12.x-assets

> These are CipSoft assets — obtain them from a source you are entitled to; they
> are not redistributed here. (The Docker / one-install flow on the `dadsmmolab`
> branch can fetch and place them automatically from a `CLIENT_ASSETS_URL` you set.)

## 3. Point the client at your server

**OTClient:** edit the client's `init.lua` so it logs in through the web login service (this is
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
        ["protocol"] = 1500, -- the protocol of your server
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
