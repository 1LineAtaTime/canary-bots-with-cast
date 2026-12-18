"""Optional, narrow classifier for explicit human /brain orders only."""

from __future__ import annotations

from typing import Any, Literal

from pydantic import BaseModel, ConfigDict, Field

from .gateway import GatewayConfiguration, GatewayProvider
from .intent_routing import confirm_action_reply
from .protocol import Message, Observation
from .provider import DIALOGUE_BYPASS_WORDS, DialogueRoute, Prices, _valid_probability
from .store import BudgetExceeded

ALIAS = "canary-gemini-decision-2"
ACTIONS = {
    "follow": "Seguir o líder atual da party.",
    "hold": "Esperar brevemente no lugar atual.",
    "retreat": "Recuar do combate até o líder ou o templo.",
    "resupply": "Ir comprar poções de saúde ou mana e voltar ao ponto de partida.",
}


class Decision2Config(BaseModel):
    model_config = ConfigDict(extra="forbid", frozen=True)
    mode: Literal["shadow", "active"]
    configuration_sha256: str = Field(pattern=r"^[a-f0-9]{64}$")

    def gateway(self) -> GatewayConfiguration:
        return GatewayConfiguration(
            alias=ALIAS,
            deployment_id=ALIAS,
            effective_model="gemini-decision-2",
            upstream_model="gemini/gemini-decision-2",
            provider="gemini",
            decision_api="decisions",
            version="1.111.0rc1",
            base_url="http://litellm-decisions:4000/v1",
            configuration_sha256=self.configuration_sha256,
            prices=Prices(
                version="google-decision-2-2026-12",
                input_nanousd=100,
                cached_nanousd=100,
                cache_write_nanousd=100,
                output_nanousd=0,
            ),
        )


def eligible(message: Message, snapshot: Observation) -> bool:
    return (
        message.channel == "brain"
        and 0 < len(message.text.strip())
        and len(message.text) <= 300
        and not any(ord(c) < 32 for c in message.text)
        and not any(word in message.text.casefold() for word in DIALOGUE_BYPASS_WORDS)
        and len(offered(snapshot)) >= 2
    )


def offered(snapshot: Observation) -> dict[str, str]:
    return {
        item.id: ACTIONS[item.id]
        for item in snapshot.actions
        if item.id == item.action and item.id in ACTIONS
    }


def proposal(data: dict[str, Any], snapshot: Observation) -> DialogueRoute | None:
    answers = data.get("answers")
    if (
        not isinstance(answers, list)
        or len(answers) != 4
        or not all(isinstance(a, dict) for a in answers)
    ):
        return None
    by_key = {(a.get("type"), a.get("name")): a for a in answers}
    plan, sequence, actionable = (
        _valid_probability(by_key.get(("predicate", key), {}).get("probability"))
        for key in ("plan", "sequence", "actionable")
    )
    choice = by_key.get(("choice", "action"), {})
    action = choice.get("choice")
    confidence = _valid_probability(choice.get("confidence"))
    if (
        plan is None
        or plan > 0.3
        or sequence is None
        or sequence > 0.3
        or actionable is None
        or actionable < 0.7
        or confidence is None
        or confidence < 0.7
        or not isinstance(action, str)
        or action not in offered(snapshot)
    ):
        return None
    probabilities = choice.get("probabilities")
    options = offered(snapshot)
    if not isinstance(probabilities, list) or len(probabilities) != len(options):
        return None
    scores: dict[str, float] = {}
    for item in probabilities:
        if not isinstance(item, dict):
            return None
        key = item.get("value")
        probability = _valid_probability(item.get("probability"))
        if (
            not isinstance(key, str)
            or key not in options
            or key in scores
            or probability is None
        ):
            return None
        scores[key] = probability
    if (
        abs(sum(scores.values()) - 1) > 0.02
        or scores[action] != max(scores.values())
        or scores[action] < 0.7
        or abs(scores[action] - confidence) > 1e-5
    ):
        return None
    return DialogueRoute(
        "act",
        action,
        min(actionable, confidence),
        confirm_action_reply(snapshot.actions, action),
    )


class Decision2(GatewayProvider):
    async def classify(
        self, snapshot: Observation, message: Message
    ) -> DialogueRoute | None:
        if not eligible(message, snapshot):
            return None
        body = {
            "model": ALIAS,
            "input": [
                {
                    "role": "user",
                    "content": [
                        {
                            "type": "input_json",
                            "data": {
                                "message": message.text,
                                "offered": offered(snapshot),
                            },
                        }
                    ],
                }
            ],
            "questions": [
                {
                    "name": "plan",
                    "type": "predicate",
                    "instructions": "A mensagem pede que o companheiro elabore ou recomende um plano agora?",
                },
                {
                    "name": "sequence",
                    "type": "predicate",
                    "instructions": "A mensagem dá uma ordem com duas ou mais ações numa sequência explícita?",
                },
                {
                    "name": "actionable",
                    "type": "predicate",
                    "instructions": "A mensagem pede para iniciar agora uma única ação disponível em offered? Rejeite perguntas, negações, planos, ambiguidades, condições futuras e ações indisponíveis.",
                },
                {
                    "name": "action",
                    "type": "choice",
                    "instructions": "Qual opção em offered corresponde à primeira ação imediata pedida na mensagem?",
                    "choices": [
                        {"value": key, "description": value}
                        for key, value in offered(snapshot).items()
                    ],
                },
            ],
        }
        data = await self._request("decisions", body, 2.0)
        return proposal(data, snapshot)


class OrderRouter:
    def __init__(self, config: Decision2Config, classifier: Decision2) -> None:
        self.mode = config.mode
        self.classifier = classifier

    async def consult(
        self, snapshot: Observation, message: Message, previous: str | None = None
    ) -> DialogueRoute | None:
        if not eligible(message, snapshot):
            return None
        try:
            route = await self.classifier.classify(snapshot, message)
        except BudgetExceeded:
            if self.mode == "shadow":
                print("Decision 2 shadow budget unavailable", flush=True)
                return None
            raise
        except Exception:  # noqa: BLE001 - isolate proxy faults without printing the request
            print(f"Decision 2 {self.mode} unavailable", flush=True)
            return None
        # Limit the first rollout to reversible movement requests.
        action = route.candidate_id if route else None
        if action not in {"follow", "hold"}:
            print(f"Decision 2 {self.mode} deferred", flush=True)
            return None
        if self.mode == "shadow":
            verdict = "agree" if previous == action else "differ"
            print(f"Decision 2 shadow {verdict}", flush=True)
            return None
        print("Decision 2 active proposal", flush=True)
        return route
