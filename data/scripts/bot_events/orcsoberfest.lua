-- Fork only: bot players at the Orcsoberfest (data-otservbr-global/scripts/annual_events/orcsoberfest/).
-- King Chuck's feast as the bots read it (the engine's odFeast, bot_event.cpp): world KV `orcsoberfest`/`feastbot` =
-- { on, seq, stage, kind, wish (the item the cook wants, 0 none), pileX/Y/Z (its heap), hits (the participants'
-- elemental + angry-king hits so far: the engine's hitsPerFeast telemetry) }, written on every change of the feast
-- (orcsoberfest_feast.lua's O.onFeastChange); never read by the event's scripts.

Orcsoberfest = Orcsoberfest or {}

function Orcsoberfest.onFeastChange(view)
	kv.scoped("orcsoberfest"):set("feastbot", view)
end
