#pragma once

namespace botpvp {
	// Assist: a guild ally called to a fight. It may also take on a skulled attacker that never hit it.
	enum class Intent { Defence, Vigilante, Focus, Raid, Assist };
	enum class Action { Hold, Green, White, Yellow, Fist, Red };

	// Only intentional raids take the risk of offensive wall and body contact.
	// An ordinary PK order grants the fist permission to a single selected target.
	// hitSelf / hitAlly: the target attacked the bot / its party or guild, whatever skull it has.
	constexpr Action decide(Intent intent, bool friendly, bool whiteSkull, bool hitSelf,
	                       bool hitAlly, bool marked, bool blackSkull, bool warEnemy = false) {
		if (friendly) return Action::Hold;
		const bool defending = intent == Intent::Defence || intent == Intent::Assist;
		// A war attack leaves no attack mark and no skull, so no hand allows hitting back at one.
		if (defending && warEnemy) return Action::Fist;
		// A PK or raid keeps its own hand against an unskulled victim that fights back.
		if (hitSelf && (whiteSkull || defending || intent == Intent::Vigilante)) return Action::Green;
		if (hitAlly && (whiteSkull || defending)) return Action::White;
		if (intent == Intent::Defence) return Action::Hold;
		if (marked) return Action::Yellow;
		if (intent == Intent::Vigilante || intent == Intent::Assist || blackSkull) return Action::Hold;
		return intent == Intent::Raid ? Action::Red : Action::Fist;
	}
}
