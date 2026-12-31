-- Fork only: bot players at the Annual Autumn Vintage (data-otservbr-global/scripts/annual_events/autumn_vintage/).
-- The vat as the bots read it (the engine's calendar block, bot_event.cpp): world KV `autumn_vintage`/`vatbot` =
-- { phase ("fill" | "tread" | "pause"), need ("" | "sugar" | "water" | "pests"), left }, written on every change of
-- the vat (autumn_vintage.lua's AutumnVintage.onVatChange); never read by the event's scripts.

AutumnVintage = AutumnVintage or {}

function AutumnVintage.onVatChange(view)
	kv.scoped("autumn_vintage"):set("vatbot", view)
end
