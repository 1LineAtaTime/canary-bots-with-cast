#!/usr/bin/env python3
"""Repair how CrystalOTC shows the words of a spell in the game window (modules/game_console/console.lua).

1. The options "Show Spells" and "Show Spells of Others" work. The client saved both ticks, but nothing read them:
   the magic words stayed over every caster. The console keeps the words either way, as the text of the options says.
2. The words are orange when the server asks for it: emoteSpells in config.lua, extended opcode 121 at the login.

Each part that is already there is left as it is.

    python fix_spelltext.py <client>/modules/game_console/console.lua
"""
import sys

OPTIONS = ("showSpellsOfOthers", [("""	if showStaticText and creaturePos then
		local staticText = StaticText.create()
""", """	-- "Show Spells" and "Show Spells of Others" are about the game window: the console keeps the words
	if mode == MessageModes.Spell then
		local isOwnSpell = localPlayer and name == localPlayer:getName()

		showStaticText = modules.client_options.getOption(isOwnSpell and "showSpells" or "showSpellsOfOthers")
	end

	if showStaticText and creaturePos then
		local staticText = StaticText.create()
""")])

ORANGE = ("orangeSpellWords", [("""function init()
	connect(g_game, {
		onTalk = onTalk,
""", """-- The server asks for orange spell words at the login (emoteSpells in its config.lua)
local ORANGE_SPELL_WORDS_OPCODE = 121
local orangeSpellWords = false

function init()
	ProtocolGame.registerExtendedOpcode(ORANGE_SPELL_WORDS_OPCODE, function(protocol, opcode, buffer)
		orangeSpellWords = buffer == "1"
	end)
	connect(g_game, {
		onTalk = onTalk,
"""), ("""function terminate()
	save()
""", """function terminate()
	save()
	ProtocolGame.unregisterExtendedOpcode(ORANGE_SPELL_WORDS_OPCODE)
"""), ("""function offline()
""", """function offline()
	orangeSpellWords = false
"""), ("mode == MessageModes.Spell and MessageModes.Say or", "mode == MessageModes.Spell and not orangeSpellWords and MessageModes.Say or")])

path = sys.argv[1]
raw = open(path, encoding="utf-8", newline="").read()
s = raw.replace("\r\n", "\n")
done = 0
for marker, changes in (OPTIONS, ORANGE):
    if marker in s:
        continue
    for old, new in changes:
        if s.count(old) != 1:
            sys.exit("spell text: this is another version of console.lua, nothing changed")
        s = s.replace(old, new)
    done += 1
if not done:
    print("spell text: already repaired")
    sys.exit(0)
if "\r\n" in raw:
    s = s.replace("\n", "\r\n")
open(path, "w", encoding="utf-8", newline="").write(s)
print("spell text: repaired")
