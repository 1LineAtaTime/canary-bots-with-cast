# OTClient Redemption 4.2

Use [the OTClient fork’s main branch](https://github.com/dandpb/tibia-otclient/tree/main)
for the local 15.25 preset and the OpenAL fallback. Select game protocol `1525`. Install the matching 15.25 assets using the
client's asset setup. A manual installation belongs under `data/things/1525/`
and uses the modern appearance and sprite catalog. The client reports missing
assets before login. Obtain the assets from a source you are entitled to use.

## RSA public key

Canary requires a deployment-specific private key and no longer ships one in
the repository or runtime image. The Docker quickstart writes the matching
public PEM to `docker/secrets/canary-rsa-public.pem`; the WSL setup writes it to
`deployment/wsl/runtime/config/canary-rsa-public.pem`. Configure the OTClient
fork to pin that public key before connecting. Distribute only the public PEM,
keep the private `canary-rsa-key.pem` on the server, and update clients whenever
the deployment key is rotated.

For a dedicated client build, verify the SHA-256 of the DER public key through
a trusted release channel. Run the helper below with the exact server field
used by that installation. Review the generated copy and package it as
`modules/gamelib/game.lua`. Use an unmodified source for each rotation.
Test the client and the server together on a pilot before rolling out either.
The pin applies to one exact endpoint. Keep other profiles on separate builds.

```sh
python3 deployment/client/pin_client.py otclient/modules/gamelib/game.lua public.pem http://127.0.0.1:8080/login.php "$VERIFIED_SPKI_SHA256" game.pinned.lua
```

## HTTP endpoints

| Purpose | Local Compose URL | Account |
| --- | --- | --- |
| Enter the game | `http://127.0.0.1:8088/login` | Regular account |
| Enter the game in the WSL profile | `http://127.0.0.1:8080/login.php` | Regular account |
| Watch a cast | `http://127.0.0.1:8080/login.php` | `@cast` or `@livestream` with an empty password |

For each endpoint, enable **HTTP login**, use the full URL in the server
field and select protocol 1525. For a remote server, replace the loopback address
and make sure the world list advertises an address reachable from the client.
The world connection uses TCP 7172 by default.

To save both entries in `init.lua`:

```lua
Servers_init = {
    ["http://127.0.0.1:8088/login"] = {
        port = 8088, protocol = 1525, httpLogin = true,
    },
    ["http://127.0.0.1:8080/login.php"] = {
        port = 8080, protocol = 1525, httpLogin = true,
    },
}
```

## Watch a cast

Use the [cast-aware MyAAC endpoint](../web/README.md). Select a bot from the
character list to follow it and wake it if it is hibernating. For a human
broadcasting with `!livestream on`, connect as `@livestream`. To use the fork's
separate human `/cast on` command, enable `allowPlayerCast` on the server and
connect as `@cast`. The server controls whether a human cast appears.

## Validate audio and fallback

On the fork, use the tested executable and a separate `--user-dir`. Open
the live map through `@cast` or `@livestream` and play a sound with the
default device. Repeat with OpenAL device selection unavailable in the test
process. The client should open the map and keep running in both cases.
Use [the Windows build and smoke guide](https://github.com/dandpb/tibia-otclient/blob/main/docs/building/windows-%28cmake%29.md).

### Patch for upstream 4.2 on Linux

The [OTClient 4.2 audio patch](otclient-4.2-no-audio-device.patch) prevents
OpenAL errors from interrupting the client when it has no audio device.
It applies to OTClient Redemption tag `4.2` at commit
`4955a3fa22d5f5456ec6c658187fd2901545b750`.

From the directory containing both checkouts, apply the patch to a clean
`otclient` checkout of that tag and rebuild the client using the
[OTClient build guide](https://github.com/opentibiabr/otclient/blob/4955a3fa22d5f5456ec6c658187fd2901545b750/docs/building/ubuntu.md).

```sh
git -C otclient apply --check ../canary-bots-with-cast/deployment/client/otclient-4.2-no-audio-device.patch
git -C otclient apply ../canary-bots-with-cast/deployment/client/otclient-4.2-no-audio-device.patch
```

In Linux QA, a diagnostic build with these audio changes kept a bot cast
connected and moving for 8 minutes and 45 seconds through two bot engine
reloads, with 10 bots loaded and no virtual audio device.
