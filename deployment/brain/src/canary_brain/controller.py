"""One arbiter per companion; slow dialogue cannot block fresh tactical choices."""

import asyncio
import json
import time
import uuid
from collections import deque
from collections.abc import Callable
from dataclasses import dataclass
from functools import partial
from typing import Any, Literal, Protocol

from . import tracing
from .benchmark_stops import Stops
from .decision2 import OrderRouter, eligible
from .intent_routing import format_factual_outcome
from .learning import Policy, episode_reward
from .protocol import (
    Message,
    Observation,
    Outcome,
    Telemetry,
    TelemetryStatus,
    intent_for,
)
from .provider import DialogueRoute, Proposal
from .recording import Recorder, attribution, request_context
from .store import BudgetExceeded, Store
from .supervised_native import SupervisedNative
from .supervision import Supervisor


class Model(Protocol):
    async def decide(
        self, observation: Observation, memory: dict[str, Any] | None = None
    ) -> str: ...
    async def converse(
        self,
        observation: Observation,
        text: str,
        authorized: bool,
        memory: list[dict[str, Any]] | None = None,
        deep: bool = False,
    ) -> Proposal: ...


@dataclass(frozen=True)
class ApplicationResult:
    status: Literal["persisted_for_send", "shadow", "continue", "vetoed"]
    reason: str
    action_id: str | None = None


@dataclass(frozen=True)
class _OutcomeClassification:
    terminal: bool
    confirms_recency: bool
    interrupted: bool


def _classify_outcome(
    outcome: Outcome, episode: dict[str, Any]
) -> _OutcomeClassification | None:
    """Match the native receipt against the durable episode, including after restart."""
    if (
        episode.get("world") != outcome.world
        or episode.get("bot") != outcome.bot_id
        or episode.get("terminal")
    ):
        return None
    return _OutcomeClassification(
        terminal=outcome.status not in {"accepted", "running"},
        confirms_recency=outcome.status in {"accepted", "running", "completed"},
        interrupted=outcome.status in {"cancelled", "expired", "rejected"},
    )


def _training_reward(
    outcome: Outcome, candidate: str, *, terminal: bool, memory_mode: str
) -> float | None:
    """A terminal game result can lack evidence for a policy update."""
    if not terminal or memory_mode == "frozen":
        return None
    if not (candidate.startswith("hunt:") or candidate == "resupply"):
        return None
    return episode_reward(outcome.status, outcome.metrics, candidate)


class Controller:
    def __init__(
        self,
        store: Store,
        model: Model,
        send: Callable[[dict[str, Any]], None],
        mode: str = "shadow",
        roster: set[int] | None = None,
        learning: bool = False,
        exploration: float = 0.15,
        recorder: Recorder | None = None,
        memory_mode: str = "existing",
        observe_only: bool = False,
        require_benchmark_bridge: bool = False,
        benchmark_stops: Stops | None = None,
        require_telemetry_delivery: bool = False,
        native_source_revision: str | None = None,
        dynamic_human_party: bool = False,
        max_active_bots: int = 3,
        max_awake_bots: int = 0,
        awake_model_interval_seconds: int = 15,
        orders: OrderRouter | None = None,
    ) -> None:
        self.orders = orders
        if mode not in {"shadow", "active"}:
            raise ValueError("controller mode must be shadow or active")
        self.store, self.model, self.send, self.mode = store, model, send, mode
        self.roster = roster
        self.dynamic_human_party = dynamic_human_party
        self.max_active_bots = max(3, max_active_bots)
        self.max_awake_bots = max_awake_bots
        self.awake_model_interval_seconds = awake_model_interval_seconds
        self.next_awake_model_at = 0.0
        self.awake_bots: set[int] = set()
        self.policy = Policy(store, epsilon=exploration)
        self.learning = learning
        self.recorder, self.memory_mode, self.observe_only = (
            recorder,
            memory_mode,
            observe_only,
        )
        self.require_benchmark_bridge = require_benchmark_bridge
        self.require_telemetry_delivery = require_telemetry_delivery
        self.bridge_ready = not (require_benchmark_bridge or require_telemetry_delivery)
        self.benchmark_stops = benchmark_stops
        self.latest: dict[int, Observation] = {}
        self.last_seen_monotonic: dict[int, float] = {}
        self.pending: dict[tuple[int, str], asyncio.Task[None]] = {}
        self.seen: deque[str] = deque(maxlen=512)
        self.last_decision: dict[int, tuple[float, str]] = {}
        self.leader_message: dict[int, str] = {}
        self.world = ""
        self.game_clock_offset_ms: float | None = None
        self.supervisor = Supervisor(self)
        self.admission_ended = False
        self.model_admission_closed = False
        self.operator_tasks: dict[int, asyncio.Task[Any]] = {}
        self.native_run = (
            SupervisedNative(self, native_source_revision)
            if native_source_revision
            else None
        )

    def record(
        self, bot: int, kind: str, data: dict[str, Any], key: str | None = None
    ) -> None:
        if self.recorder:
            self.recorder.emit(bot, kind, data, key)
        if self.benchmark_stops and kind == "decision":
            self.benchmark_stops.decision(data, time.monotonic())

    @staticmethod
    def authority(snapshot: Observation) -> int:
        return snapshot.party.leader_id if snapshot.party else 0

    @staticmethod
    def authorized(snapshot: Observation, player: int) -> bool:
        return (
            snapshot.party.leader_id == player
            if snapshot.party
            else snapshot.autonomous
        )

    def _spawn(self, bot: int, kind: str, work: Callable[[], Any]) -> None:
        key = (bot, kind)
        if self.model_admission_closed or key in self.pending:
            return

        async def guarded() -> None:
            try:
                with attribution(bot), tracing.decision(bot, kind) as trace:
                    await work()
                    trace.output({"task": kind, "status": "completed"})
            except Exception as error:  # noqa: BLE001 - isolate provider faults and redact their messages
                self.record(
                    bot,
                    "lifecycle",
                    {"phase": "native_fallback", "reason": type(error).__name__},
                )
                if isinstance(error, BudgetExceeded):
                    self.store.put("budget_stop", str(bot), {"at": time.time()})
                self.store.put(
                    "status",
                    str(bot),
                    {"fallback": type(error).__name__, "at": time.time()},
                )
            finally:
                if self.pending.get(key) is asyncio.current_task():
                    self.pending.pop(key, None)

        self.pending[key] = asyncio.create_task(guarded())

    async def handle(self, packet: dict[str, Any]) -> None:
        if self.native_run:
            await self.native_run.handle(packet)
        else:
            await self._handle(packet)

    def _forget_bot(self, bot: int) -> None:
        self.latest.pop(bot, None)
        self.last_seen_monotonic.pop(bot, None)
        self.last_decision.pop(bot, None)
        self.leader_message.pop(bot, None)
        if bot in self.awake_bots:
            self.awake_bots.remove(bot)
            self.supervisor.received.pop(bot, None)
            self.supervisor.progress.pop(bot, None)
            self.supervisor.samples.pop(bot, None)
            self.supervisor.settings.pop(bot, None)
            self.supervisor.revision.pop(bot, None)

    async def _handle(self, packet: dict[str, Any]) -> None:
        if packet.get("type") == "telemetry_status":
            if self.recorder is None:
                return
            bot = packet.get("bot_id")
            if type(bot) is int and (
                bot not in self.recorder.manifests
                or (self.roster is not None and bot not in self.roster)
            ):
                return
            try:
                status = TelemetryStatus.model_validate(packet)
            except ValueError:
                affected = [bot] if type(bot) is int else self.recorder.manifests
                for identifier in affected:
                    self.recorder.native_delivery_error(identifier, "schema")
                return
            self.recorder.native_delivery(status)
            return
        if packet.get("type") == "telemetry":
            telemetry = Telemetry.model_validate(packet)
            if (
                telemetry.phase != "alive"
                and telemetry.world == self.world
                and telemetry.bot_id in self.awake_bots
            ):
                self._forget_bot(telemetry.bot_id)
            if (
                self.benchmark_stops
                and (self.roster is None or telemetry.bot_id in self.roster)
                and not (
                    self.native_run
                    and self.native_run.horizon
                    and telemetry.captured_ms > self.native_run.horizon.captured_ms
                )
            ):
                self.benchmark_stops.observe(telemetry.model_dump(), time.monotonic())
            if self.recorder and (
                self.roster is None or telemetry.bot_id in self.roster
            ):
                self.recorder.native_event(
                    telemetry.bot_id,
                    telemetry.world,
                    telemetry.sequence,
                    telemetry.model_dump(
                        exclude={"version", "type", "world", "sequence", "bot_id"}
                    ),
                )
            return
        if packet.get("type") == "hello":
            world = packet.get("world")
            if (
                packet.get("version") == 1
                and isinstance(world, str)
                and 0 < len(world) <= 80
            ):
                if self.require_benchmark_bridge or self.require_telemetry_delivery:
                    capabilities = packet.get("capabilities", {})
                    self.bridge_ready = (
                        not self.require_benchmark_bridge
                        or (
                            capabilities.get("lifecycle_telemetry") == 1
                            and capabilities.get("keep_awake") is True
                        )
                    ) and (
                        not self.require_telemetry_delivery
                        or capabilities.get("telemetry_delivery") == 1
                    )
                    self.store.put("bridge", "benchmark", {"ready": self.bridge_ready})
                self._world(world)
            return
        if packet.get("type") == "outcome":
            outcome = Outcome.model_validate(packet)
            self.record(
                outcome.bot_id,
                "outcome",
                outcome.model_dump(),
                f"outcome:{outcome.world}:{outcome.action_id}:{outcome.status}",
            )
            if not self.model_admission_closed:
                self._outcome(outcome)
            return
        snapshot = Observation.model_validate(packet)
        if not self.bridge_ready:
            return
        bot = snapshot.bot.id
        in_static = self.roster is None or bot in self.roster
        in_human_party = (
            self.dynamic_human_party
            and snapshot.party is not None
            and snapshot.party.leader_id > 0
        )
        awake_pilot = (
            self.max_awake_bots > 0
            and not in_static
            and snapshot.autonomous
            and snapshot.party is None
            and snapshot.bot.alive
        )
        if not in_static and not in_human_party and not awake_pilot:
            self._forget_bot(bot)
            return
        self._world(snapshot.world)
        previous_observation = self.latest.get(bot)
        if (
            previous_observation
            and previous_observation.world == snapshot.world
            and snapshot.captured_ms < previous_observation.captured_ms
        ):
            return
        if (
            self.benchmark_stops
            and previous_observation
            and previous_observation.world == snapshot.world
            and snapshot.sequence <= previous_observation.sequence
        ):
            return
        now_mono = time.monotonic()
        if (
            self.dynamic_human_party
            and len(self.latest) >= self.max_active_bots
            and bot not in self.latest
        ):
            static_roster = self.roster or set()
            stale = [
                key
                for key, obs in self.latest.items()
                if key not in static_roster
                and (
                    (obs.party is None and key not in self.awake_bots)
                    or now_mono - self.last_seen_monotonic.get(key, 0.0) > 10.0
                )
            ]
            for key in stale:
                self._forget_bot(key)
        if len(self.latest) >= self.max_active_bots and bot not in self.latest:
            return
        if awake_pilot:
            if (
                bot not in self.awake_bots
                and len(self.awake_bots) >= self.max_awake_bots
            ):
                return
            self.awake_bots.add(bot)
        elif bot in self.awake_bots:
            self._forget_bot(bot)
        self.latest[bot] = snapshot
        self.last_seen_monotonic[bot] = now_mono
        # A delayed or duplicate datagram must never rewind the game's clock.
        offset = snapshot.captured_ms - now_mono * 1000
        if self.game_clock_offset_ms is None or offset > self.game_clock_offset_ms:
            self.game_clock_offset_ms = offset
        if self.benchmark_stops:
            self.benchmark_stops.observe(snapshot.model_dump(), time.monotonic())
        if self.store.get("run_clock", "start") is None:
            self.store.put(
                "run_clock",
                "start",
                {"monotonic": time.monotonic(), "wall": time.time()},
            )
        if self.recorder:
            self.recorder.observe(snapshot)
        self.store.put(
            "status",
            str(bot),
            {
                "mode": self.mode,
                "name": snapshot.bot.name,
                "level": snapshot.bot.level,
                "state": snapshot.bot.state,
                "objective": snapshot.bot.objective,
                "last_observation": time.time(),
                "sequence": snapshot.sequence,
                "position": snapshot.bot.position,
                "potions": snapshot.bot.potions,
                "xp": snapshot.bot.xp,
                "objective_defeats": snapshot.bot.objective_defeats,
                "nearby": snapshot.nearby,
                "health": snapshot.bot.health,
                "leader": self.authority(snapshot) if snapshot.party else None,
                "party": snapshot.party.model_dump() if snapshot.party else None,
                "autonomous": snapshot.autonomous,
                "learning": self.learning or snapshot.autonomous,
                "eligible": [item.id for item in snapshot.actions],
            },
        )
        if self.observe_only:
            return
        self.supervisor.observe(snapshot)
        if (
            self.supervisor.managed(bot)
            and snapshot.autonomous
            and snapshot.party is None
        ):
            return
        for message in snapshot.messages:
            if self.authorized(snapshot, message.player_id):
                self.leader_message[bot] = message.id
            if message.id in self.seen or (bot, "dialogue") in self.pending:
                continue
            self.seen.append(message.id)
            self._spawn(bot, "dialogue", partial(self._dialogue, snapshot, message))
        if (
            snapshot.party is None and not snapshot.autonomous
        ) or not snapshot.bot.alive:
            return
        if (
            not awake_pilot
            and snapshot.autonomous
            and snapshot.party is None
            and not snapshot.bot.objective_running
            and self.memory_mode != "frozen"
        ):
            offered = self.supervisor.offers(snapshot)
            actionable = sorted(
                item.id
                for item in offered.actions
                if item.action not in {"continue", "hold"}
            )
            if len(actionable) >= 2:
                latest_terminal = next(
                    (
                        key
                        for key, row in self.store.records("episode", 20)
                        if row.get("bot") == bot and row.get("terminal")
                    ),
                    None,
                )
                strategy_key = json.dumps(
                    [snapshot.world, actionable, latest_terminal],
                    separators=(",", ":"),
                )
                profile = self.store.get("profile", str(bot)) or {}
                elapsed = time.time() - profile.get("last_autonomous_plan", 0)
                same_context = (
                    profile.get("last_autonomous_strategy_key") == strategy_key
                )
                cooldown = 3600 if same_context else 600
                if elapsed >= cooldown:
                    profile["last_autonomous_plan"] = time.time()
                    profile["last_autonomous_strategy_key"] = strategy_key
                    self.store.put("profile", str(bot), profile)
                    self._spawn(
                        bot, "strategy", partial(self._autonomous_strategy, snapshot)
                    )
        plan = self.store.get("plan", str(bot))
        if (
            plan
            and plan.get("phase") == "planning"
            and (bot, "replan") not in self.pending
        ):
            self.archive_plan(bot, plan, "paused", "replan_interrupted")
            plan = None
        if (
            plan
            and plan.get("phase") == "ready"
            and (bot, "dialogue") not in self.pending
        ):
            if (
                plan["world"] != snapshot.world
                or plan["leader"] != self.authority(snapshot)
                or time.time() - plan["started"] > 7200
            ):
                self.archive_plan(bot, plan, "paused", "plan_context_expired")
            else:
                self._spawn(bot, "replan", partial(self._replan, snapshot, plan))
        fingerprint = json.dumps(
            [
                snapshot.world,
                self.authority(snapshot),
                snapshot.objective_generation,
                snapshot.bot.health // 25,
                snapshot.bot.potions < 10,
                [entity.get("id") for entity in snapshot.nearby],
                [item.id for item in snapshot.actions],
                snapshot.bot.objective_running,
                snapshot.lease if awake_pilot else "",
            ]
        )
        previous_time, previous = self.last_decision.get(bot, (0, ""))
        interval = 0.5 if fingerprint != previous else 60.0
        if (
            time.monotonic() - previous_time >= interval
            and (bot, "decision") not in self.pending
        ):
            self.last_decision[bot] = (time.monotonic(), fingerprint)
            self._spawn(
                bot, "decision", lambda: self._decide(snapshot, awake_pilot=awake_pilot)
            )

    @staticmethod
    def context(snapshot: Observation) -> str:
        size = len(snapshot.party.members) if snapshot.party else 1
        x, y, floor = snapshot.bot.position
        return f"v1:{snapshot.bot.level // 50}:{snapshot.bot.vocation}:{size}:{floor}:{x // 128}:{y // 128}"

    def _world(self, world: str) -> None:
        if world == self.world:
            return
        for task in self.pending.values():
            task.cancel()
        self.pending.clear()
        for bot in tuple(self.awake_bots):
            self._forget_bot(bot)
        self.latest.clear()
        self.last_seen_monotonic.clear()
        self.seen.clear()
        self.last_decision.clear()
        self.leader_message.clear()
        self.world = world
        self.game_clock_offset_ms = None
        self.send({"version": 1, "type": "heartbeat", "world": world})
        for action_id, pending in self.store.records("pending", 1000):
            intent = pending["intent"]
            if intent["world"] != world:
                self._outcome(
                    Outcome(
                        version=1,
                        type="outcome",
                        world=intent["world"],
                        action_id=action_id,
                        bot_id=intent["bot_id"],
                        status="cancelled",
                        reason="engine_changed",
                        metrics={},
                    )
                )

    def _game_time_ms(self, latest: Observation) -> float:
        now = time.monotonic()
        if self.game_clock_offset_ms is not None:
            return max(latest.captured_ms, now * 1000 + self.game_clock_offset_ms)
        received = self.last_seen_monotonic.get(latest.bot.id, now)
        return latest.captured_ms + max(0.0, now - received) * 1000

    def _admission_reason(
        self,
        snapshot: Observation,
        latest: Observation | None,
        candidate: str,
        operator: bool,
        retry_retreat: bool,
        awake_pilot: bool | None,
    ) -> str | None:
        if self.model_admission_closed:
            return "admission_closed"
        if latest is None:
            return "observation_unavailable"
        if (latest.world, latest.lease, latest.objective_generation) != (
            snapshot.world,
            snapshot.lease,
            snapshot.objective_generation,
        ):
            return "obsolete_generation"
        if self.authority(snapshot) != self.authority(latest) or (
            latest.party is None and not (snapshot.autonomous and latest.autonomous)
        ):
            return "authority_changed"
        if not latest.bot.alive:
            return "bot_unavailable"
        if latest.bot.position[2] != snapshot.bot.position[2]:
            return "floor_changed"
        offer = next((item for item in snapshot.actions if item.id == candidate), None)
        if offer is None:
            return "unknown_candidate"
        current = next((item for item in latest.actions if item.id == candidate), None)
        if current is None:
            return "candidate_no_longer_eligible"
        # Project elapsed time onto the game's monotonic clock, including the
        # interval since the most recent observation arrived at this worker.
        if self._game_time_ms(latest) > min(
            snapshot.captured_ms + offer.ttl_ms, latest.captured_ms + current.ttl_ms
        ):
            return "expired"
        if latest.autonomous and latest.party is None:
            if not operator and self.supervisor.managed(latest.bot.id):
                return "blocked_by_supervision"
            if candidate not in {
                item.id
                for item in self.supervisor.offers(
                    latest, retry_retreat=retry_retreat
                ).actions
            }:
                return "blocked_by_supervision"
        if awake_pilot is not None:
            automatic = self._automatic_offers(latest, awake_pilot=awake_pilot)
            if automatic is None or candidate not in {
                item.id for item in automatic.actions
            }:
                return "candidate_no_longer_eligible"
        return None

    def _apply(
        self,
        snapshot: Observation,
        candidate: str,
        selection: dict[str, Any] | None = None,
        tool_call: dict[str, Any] | None = None,
        *,
        operator: bool = False,
        retry_retreat: bool = False,
        source: str = "controller",
        veto: str | None = None,
        awake_pilot: bool | None = None,
    ) -> ApplicationResult:
        latest = self.latest.get(snapshot.bot.id)
        decision_id = request_context.get()[1] or uuid.uuid4().hex
        self.record(
            snapshot.bot.id,
            "proposal",
            {
                "decision_id": decision_id,
                "candidate": candidate,
                "source": source,
                "selection": selection,
                "observation_sequence": snapshot.sequence,
                "world": snapshot.world,
            },
        )

        def finish(result: ApplicationResult) -> ApplicationResult:
            self.record(
                snapshot.bot.id,
                "decision",
                {
                    "phase": "admission",
                    "decision_id": decision_id,
                    "candidate": candidate,
                    "source": source,
                    "world": snapshot.world,
                    "observation_sequence": snapshot.sequence,
                    "latest_sequence": latest.sequence if latest is not None else None,
                    "status": result.status,
                    "reason": result.reason,
                    **({"action_id": result.action_id} if result.action_id else {}),
                },
            )
            return result

        reason = veto or self._admission_reason(
            snapshot, latest, candidate, operator, retry_retreat, awake_pilot
        )
        if reason:
            return finish(ApplicationResult("vetoed", reason))
        if candidate == "continue":
            return finish(ApplicationResult("continue", "no_new_command"))
        active = (
            self.mode == snapshot.mode == "active"
            and latest is not None
            and latest.mode == "active"
        )
        pending_limit = max(24, self.max_active_bots * 4)
        if active:
            pending = self.store.records("pending", pending_limit + 1)
            if len(pending) >= pending_limit:
                return finish(ApplicationResult("vetoed", "pending_limit"))
            if awake_pilot is not None and any(
                row["intent"]["bot_id"] == snapshot.bot.id
                and row["intent"]["lease"] == snapshot.lease
                and row["intent"]["objective_generation"]
                == snapshot.objective_generation
                and row["intent"]["candidate_id"] == candidate
                for _, row in pending
            ):
                return finish(ApplicationResult("vetoed", "already_pending"))
        intent = intent_for(snapshot, candidate, uuid.uuid4().hex)
        if latest is not None:
            current = next(item for item in latest.actions if item.id == candidate)
            intent = intent.model_copy(
                update={
                    "expires_ms": min(
                        intent.expires_ms, latest.captured_ms + current.ttl_ms
                    )
                }
            )
        packet = intent.model_dump()
        episode = {
            "bot": snapshot.bot.id,
            "world": snapshot.world,
            "context": self.context(snapshot),
            "candidate": candidate,
            "selection": selection,
            "started": time.time(),
            "operator": operator,
            "status": "proposed",
            "terminal": not active,
            "policy_recency_pending": bool(
                active
                and selection
                and selection.get("version")
                and candidate.startswith("hunt:")
                and self.memory_mode != "frozen"
            ),
            "tool_call": tool_call,
        }
        with self.store.atomic():
            self.store.put("episode", intent.action_id, episode)
            if active:
                assert latest is not None
                self.store.put(
                    "pending",
                    intent.action_id,
                    {
                        "intent": packet,
                        "attempts": 1,
                        "status": "proposed",
                        "at": time.monotonic(),
                        "local_expires_at": time.monotonic()
                        + (intent.expires_ms - self._game_time_ms(latest)) / 1000,
                    },
                )
                if source in {
                    "model",
                    "single_candidate_rule",
                    "local_policy",
                    "policy",
                }:
                    self.store.put(
                        "activity_recent",
                        str(snapshot.bot.id),
                        {
                            "candidate": candidate,
                            "at": time.time(),
                            "action_id": intent.action_id,
                        },
                    )
        result = finish(
            ApplicationResult(
                "persisted_for_send" if active else "shadow",
                "queued" if active else "shadow_mode",
                intent.action_id,
            )
        )
        self.record(
            snapshot.bot.id,
            "intent",
            {
                **packet,
                "decision_id": decision_id,
                "mode": "active" if active else "shadow",
                "operator": operator,
            },
            "intent:" + intent.action_id,
        )
        if active:
            tracing.begin_action(packet)
            self._send_pending(packet)
        return result

    def _send_pending(self, packet: dict[str, Any]) -> None:
        try:
            self.send(packet)
        except OSError:
            self.record(
                packet["bot_id"],
                "lifecycle",
                {
                    "phase": "send_failed",
                    "action_id": packet["action_id"],
                    "packet_type": packet["type"],
                },
            )

    def reconcile(self) -> None:
        """Recover lost datagrams using one stable identity, including after worker restart."""
        if self.model_admission_closed:
            return
        now = time.monotonic()
        for bot in tuple(self.awake_bots):
            if now - self.last_seen_monotonic[bot] > 4:
                self._forget_bot(bot)
        for action_id, pending in self.store.records("pending", 1000):
            intent = pending["intent"]
            if intent["world"] != self.world:
                continue
            interval = 0.5 if pending["status"] == "proposed" else 5.0
            if 0 <= now - pending["at"] < interval:
                continue
            if (
                pending["status"] == "proposed"
                and pending["attempts"] < 3
                and now < pending.get("local_expires_at", intent["expires_ms"] / 1000)
            ):
                self._send_pending(intent)
                pending["attempts"] += 1
            else:
                self._send_pending(
                    {
                        "version": 1,
                        "type": "query",
                        "world": self.world,
                        "action_id": action_id,
                        "bot_id": intent["bot_id"],
                    }
                )
                pending["status"] = "querying"
            pending["at"] = now
            self.store.put("pending", action_id, pending)

    def _automatic_offers(
        self, snapshot: Observation, *, awake_pilot: bool
    ) -> Observation | None:
        if awake_pilot and snapshot.bot.objective_running:
            return None
        snapshot = self.supervisor.offers(snapshot)
        # A repeated retreat resets the native floor planner. Let it finish;
        # explicit human requests can still supersede it through dialogue.
        if snapshot.bot.objective_running and snapshot.bot.objective == "retreat":
            return None
        # Holding is useful only when requested; autonomous idle loops earn no work.
        snapshot = snapshot.model_copy(
            update={
                "actions": [item for item in snapshot.actions if item.action != "hold"]
            }
        )
        has_work = any(item.action in {"hunt", "resupply"} for item in snapshot.actions)
        if (
            snapshot.autonomous
            and snapshot.party is None
            and not snapshot.bot.objective_running
            and (has_work or any(item.action == "retreat" for item in snapshot.actions))
        ):
            snapshot = snapshot.model_copy(
                update={
                    "actions": [
                        item
                        for item in snapshot.actions
                        if item.action != "continue"
                        and not (
                            item.action == "retreat"
                            and has_work
                            and snapshot.bot.health >= 80
                            and not snapshot.nearby
                        )
                    ]
                }
            )
        if snapshot.bot.objective_running:
            actions = [
                item
                for item in snapshot.actions
                if item.action in {"continue", "target", "retreat"}
            ]
            snapshot = snapshot.model_copy(update={"actions": actions})
            if not snapshot.nearby and snapshot.bot.health >= 50:
                return None
        now_mono = time.monotonic()
        guides = [
            item.bot.id
            for item in self.latest.values()
            if item.party
            and snapshot.party
            and item.party.leader_id == self.authority(snapshot)
            and (
                not self.dynamic_human_party
                or (self.roster is not None and item.bot.id in self.roster)
                or now_mono - self.last_seen_monotonic.get(item.bot.id, 0.0) <= 10.0
            )
        ]
        if guides and snapshot.bot.id != min(guides):
            snapshot = snapshot.model_copy(
                update={
                    "actions": [
                        item for item in snapshot.actions if item.action != "hunt"
                    ]
                }
            )
        if awake_pilot and not any(
            item.action in {"hunt", "resupply", "retreat"} for item in snapshot.actions
        ):
            return None
        return snapshot if snapshot.actions else None

    async def _decide(
        self, observation: Observation, *, awake_pilot: bool = False
    ) -> None:
        snapshot = self._automatic_offers(observation, awake_pilot=awake_pilot)
        if snapshot is None:
            return
        now_mono = time.monotonic()
        context = self.context(snapshot)
        statistics = self.policy.statistics(snapshot.bot.id, context)
        eligible = {item.id for item in snapshot.actions}
        memory = {
            "operator_advice": self.supervisor.advice(snapshot.bot.id),
            "actions": {
                key: value for key, value in statistics.items() if key in eligible
            },
            "strategy_hypothesis": self.store.get(
                "autonomous_strategy", str(snapshot.bot.id)
            )
            if snapshot.autonomous
            else None,
        }
        self.record(
            snapshot.bot.id,
            "decision",
            {
                "decision_id": request_context.get()[1],
                "phase": "requested",
                "observation": snapshot.model_dump(exclude={"lease", "messages"}),
                "memory": memory,
            },
        )
        source = "single_candidate_rule" if len(snapshot.actions) == 1 else "model"
        if awake_pilot:
            selected = None
            if len(snapshot.actions) == 1:
                selected = snapshot.actions[0].id
            elif now_mono >= self.next_awake_model_at:
                self.next_awake_model_at = now_mono + self.awake_model_interval_seconds
                try:
                    selected = await self.model.decide(snapshot, memory)
                except Exception as error:  # noqa: BLE001 - the local policy still has a valid offer
                    self.record(
                        snapshot.bot.id,
                        "lifecycle",
                        {
                            "phase": "local_policy_fallback",
                            "reason": type(error).__name__,
                        },
                    )
            if selected is None:
                source = "local_policy"
                priorities = (
                    ("resupply", "hunt", "retreat")
                    if snapshot.bot.potions < 20
                    else ("hunt", "resupply", "retreat")
                )
                selected = next(
                    item.id
                    for action in priorities
                    for item in snapshot.actions
                    if item.action == action
                )
        else:
            selected = await self.model.decide(snapshot, memory)
        proposed = selected
        self.record(
            snapshot.bot.id,
            "decision",
            {
                "decision_id": request_context.get()[1],
                "phase": "model_proposed",
                "candidate": proposed,
                "source": source,
            },
        )
        # Raw observations may still contain options removed from this request.
        if selected not in {item.id for item in snapshot.actions}:
            self._apply(snapshot, selected, source=source, veto="unknown_candidate")
            return
        activity = self.store.get("activity_recent", str(snapshot.bot.id)) or {}
        if (
            selected in {"follow", "resupply"}
            and activity.get("candidate") == selected
            and time.time() - activity.get("at", 0) < 120
        ):
            self._apply(snapshot, selected, source=source, veto="recent_activity")
            return
        if any(
            (snapshot.bot.id, kind) in self.pending for kind in ("dialogue", "replan")
        ) and selected not in {
            item.id
            for item in snapshot.actions
            if item.action in {"target", "retreat", "continue"}
        }:
            self._apply(snapshot, selected, source=source, veto="player_order_pending")
            return
        selection = None
        if (
            self.memory_mode != "frozen"
            and (self.learning or snapshot.autonomous)
            and selected.startswith("hunt:")
        ):
            alternatives = [
                item.id for item in snapshot.actions if item.action == "hunt"
            ]
            chosen = self.policy.choose(
                snapshot.bot.id,
                context,
                alternatives,
                None if source == "local_policy" else selected,
            )
            selected = chosen.candidate_id
            selection = {
                "probability": chosen.probability,
                "exploring": chosen.exploring,
                "version": chosen.policy_version,
                "offered": alternatives,
            }
        self.record(
            snapshot.bot.id,
            "decision",
            {
                "decision_id": request_context.get()[1],
                "phase": "selected",
                "proposed": proposed,
                "selected": selected,
                "selection": selection,
                "source": "policy" if proposed != selected else source,
            },
        )
        # The original tactical deadline remains authoritative despite newer observations.
        self._apply(
            snapshot,
            selected,
            selection,
            source="policy" if selected != proposed else source,
            awake_pilot=awake_pilot,
        )

    async def _autonomous_strategy(self, snapshot: Observation) -> None:
        snapshot = self.supervisor.offers(snapshot)
        facts = [
            {
                "candidate": value["candidate"],
                "status": value["status"],
                "reason": value.get("reason", ""),
                "factual_summary": format_factual_outcome(
                    str(value["candidate"]),
                    str(value["status"]),
                    str(value.get("reason") or ""),
                    value.get("metrics"),
                ),
                "metrics": value.get("metrics", {}),
            }
            for _, value in self.store.records("episode", 40)
            if value.get("bot") == snapshot.bot.id and value.get("terminal")
        ][:6]
        proposal = await self.model.converse(
            snapshot,
            "You are exploring alone. Propose a prudent varied objective from the offered candidates. "
            "Learn from observed outcomes; avoid repeating failed or monotonous activities. "
            "Restock when necessary, preserve your life and respect level limits. This is a strategy hypothesis, not execution.",
            True,
            facts + self.supervisor.advice(snapshot.bot.id),
            False,
        )
        latest = self.latest.get(snapshot.bot.id)
        if (
            latest is not None
            and latest.world == snapshot.world
            and latest.autonomous
            and latest.party is None
        ):
            self.store.put(
                "autonomous_strategy",
                str(snapshot.bot.id),
                {
                    "kind": "model_hypothesis",
                    "candidate": proposal.candidate_id,
                    "text": proposal.reply[:600],
                    "at": time.time(),
                },
            )

    def _stale_order(
        self, snapshot: Observation, message: Message, candidate: str | None = None
    ) -> bool:
        if message.channel != "brain" or not self.authorized(
            snapshot, message.player_id
        ):
            return False
        bot = snapshot.bot.id
        latest = self.latest.get(bot)
        if (
            not latest
            or self.model_admission_closed
            or latest.world != snapshot.world
            or latest.lease != snapshot.lease
            or latest.objective_generation != snapshot.objective_generation
            or not latest.bot.alive
            or latest.bot.position[2] != snapshot.bot.position[2]
            or self.authority(latest) != self.authority(snapshot)
            or not self.authorized(latest, message.player_id)
            or self.leader_message.get(bot) != message.id
            or not any(m.id == message.id for m in latest.messages)
        ):
            return True
        if candidate is None or candidate == "continue":
            return False
        return (
            self._admission_reason(snapshot, latest, candidate, False, False, None)
            is not None
        )

    def _send_dialogue_unavailable(
        self, snapshot: Observation, message: Message
    ) -> None:
        if self.mode == "active" and snapshot.mode == "active":
            self.send(
                {
                    "version": 1,
                    "type": "reply",
                    "world": snapshot.world,
                    "bot_id": snapshot.bot.id,
                    "message_id": message.id,
                    "text": ""
                    if self._stale_order(snapshot, message)
                    else "Minha conversa está indisponível agora. Continuo com o comportamento nativo.",
                }
            )

    async def _dialogue(self, snapshot: Observation, message: Message) -> None:
        snapshot = self.supervisor.offers(snapshot)
        bot = snapshot.bot.id
        authorized = self.authorized(snapshot, message.player_id)
        memory_key = f"{bot}:{message.player_id}"
        memory = self.store.get("memory", memory_key) or {}
        history = (
            memory.get("entries", [])[-6:]
            if time.time() - memory.get("at", 0) < 86400
            else []
        )
        profile = self.store.get("profile", str(bot)) or {}
        deep = authorized and any(
            word in message.text.lower()
            for word in (
                "estratég",
                "estrateg",
                "planej",
                "pense com calma",
                "effort max",
            )
        )
        deep = deep and time.time() - profile.get("last_max", 0) > 600
        if deep:
            profile["last_max"] = time.time()
            self.store.put("profile", str(bot), profile)

        route: DialogueRoute | None = None
        router = getattr(self.model, "route_dialogue", None)
        orders = (
            self.orders
            if authorized and not deep and eligible(message, snapshot)
            else None
        )
        via_google = False
        if orders and orders.mode == "active":
            try:
                route = await orders.consult(snapshot, message)
            except BudgetExceeded:
                self._send_dialogue_unavailable(snapshot, message)
                raise
            via_google = route is not None
        if route is None and router is not None and authorized and not deep:
            try:
                route = await router(snapshot, message.text, authorized, history)
            except BudgetExceeded:
                self._send_dialogue_unavailable(snapshot, message)
                raise
            except Exception:  # noqa: BLE001 - transient pre-router errors fall back to converse
                route = None

        candidate_id: str | None
        selection: dict[str, Any] | None = None
        tool_call: dict[str, Any] | None = None
        allow_plan = False
        if route is not None and route.decision in {"act", "clarify"}:
            reply_text = route.reply
            candidate_id = route.candidate_id if route.decision == "act" else None
            if route.decision == "act":
                selection = {
                    "source": "gemini_decision_2"
                    if via_google
                    else "dialogue_decisions",
                    "probability": route.probability,
                }
        else:
            facts = [
                {
                    "kind": "observed_episode",
                    "source": key,
                    "candidate": data["candidate"],
                    "status": data["status"],
                    "reason": data.get("reason", ""),
                    "factual_summary": format_factual_outcome(
                        str(data["candidate"]),
                        str(data["status"]),
                        str(data.get("reason") or ""),
                        data.get("metrics"),
                    ),
                    "metrics": data.get("metrics", {}),
                }
                for key, data in self.store.records("episode", 50)
                if data.get("bot") == bot and data.get("terminal")
            ][:3]
            hypotheses = [
                {
                    "kind": "model_hypothesis",
                    "source": key,
                    "text": data["text"][:600],
                }
                for key, data in self.store.records("reflection", 20)
                if data.get("bot") == bot
            ][:2]
            try:
                proposal = await self.model.converse(
                    snapshot,
                    message.text,
                    authorized,
                    history + facts + hypotheses + self.supervisor.advice(bot),
                    deep,
                )
            except Exception:
                self._send_dialogue_unavailable(snapshot, message)
                raise
            candidate_id = proposal.candidate_id
            reply_text = proposal.reply
            tool_call = proposal.tool_call
            allow_plan = True

        latest = self.latest.get(bot)
        if latest is None or latest.world != snapshot.world:
            if candidate_id is not None and authorized:
                self._apply(
                    snapshot,
                    candidate_id,
                    source="dialogue",
                    veto="obsolete_generation",
                )
            return
        stale = self._stale_order(snapshot, message, candidate_id)
        if self.mode == "active" and latest.mode == "active":
            # An empty acknowledgement removes the queued message without a private reply.
            self.send(
                {
                    "version": 1,
                    "type": "reply",
                    "world": latest.world,
                    "bot_id": bot,
                    "message_id": message.id,
                    "text": "" if stale else reply_text,
                }
            )
        if stale:
            return
        self.store.put(
            "memory",
            memory_key,
            {
                "at": time.time(),
                "entries": (
                    history
                    + [
                        {"speaker": "human", "text": message.text},
                        {"speaker": "bot", "text": reply_text},
                    ]
                )[-8:],
            },
        )
        if (
            orders
            and orders.mode == "shadow"
            and self.authorized(latest, message.player_id)
            and self.leader_message.get(bot) == message.id
        ):
            self._spawn(
                bot,
                "decision2_shadow",
                partial(orders.consult, snapshot, message, candidate_id),
            )
        if candidate_id is None:
            return
        veto = None
        if not authorized or not self.authorized(latest, message.player_id):
            veto = "authority_changed"
        elif self.leader_message.get(bot) != message.id:
            veto = "order_superseded"
        result = self._apply(
            snapshot,
            candidate_id,
            selection=selection,
            tool_call=tool_call,
            source="dialogue",
            veto=veto,
        )
        if result.status != "persisted_for_send":
            return
        previous = self.store.get("plan", str(bot))
        if previous:
            self.archive_plan(bot, previous, "paused", "order_superseded")
        if allow_plan and any(
            word in message.text.lower()
            for word in ("depois", "antes", "planej", "em seguida")
        ):
            self.store.put(
                "plan",
                str(bot),
                {
                    "id": message.id,
                    "world": snapshot.world,
                    "leader": self.authority(snapshot),
                    "text": message.text,
                    "started": time.time(),
                    "remaining": 2,
                    "failures": 0,
                    "phase": "waiting",
                    "action_id": result.action_id,
                    "outcomes": [],
                },
            )

    def archive_plan(
        self, bot: int, plan: dict[str, Any], phase: str, reason: str
    ) -> None:
        with self.store.atomic():
            self.store.put(
                "plan_history", plan["id"], {**plan, "phase": phase, "reason": reason}
            )
            self.store.delete("plan", str(bot))

    def _outcome(self, outcome: Outcome) -> None:
        with self.store.atomic():
            self._record_outcome(outcome)

    def _record_outcome(self, outcome: Outcome) -> None:
        episode = self.store.get("episode", outcome.action_id)
        if episode is None:
            return
        result = _classify_outcome(outcome, episode)
        if result is None:
            return
        tracing.action_receipt(outcome.model_dump())
        episode.update(
            status=outcome.status,
            terminal=result.terminal,
            reason=outcome.reason,
            metrics=outcome.metrics,
        )
        if episode.get("policy_recency_pending") and result.confirms_recency:
            if self.memory_mode != "frozen":
                self.policy.confirm(outcome.bot_id, episode["candidate"])
            episode["policy_recency_pending"] = False
        reward = _training_reward(
            outcome,
            episode["candidate"],
            terminal=result.terminal,
            memory_mode=self.memory_mode,
        )
        if reward is not None:
            self.policy.learn(
                outcome.bot_id, episode["context"], episode["candidate"], reward
            )
            episode["reward"] = reward
        self.store.put("episode", outcome.action_id, episode)
        self.supervisor.outcome(outcome)
        if result.terminal:
            if result.interrupted:
                recent = self.store.get("activity_recent", str(outcome.bot_id)) or {}
                if recent.get("action_id") == outcome.action_id:
                    self.store.delete("activity_recent", str(outcome.bot_id))
            self.store.delete("pending", outcome.action_id)
            plan = self.store.get("plan", str(outcome.bot_id))
            if plan and plan["action_id"] == outcome.action_id:
                plan["outcomes"].append(outcome.model_dump())
                if outcome.status == "completed":
                    plan["last_confirmed_step"] = outcome.model_dump()
                if result.interrupted:
                    self.archive_plan(outcome.bot_id, plan, "paused", outcome.reason)
                elif plan["remaining"] <= 0:
                    self.archive_plan(outcome.bot_id, plan, "step_limit", "step_limit")
                else:
                    plan["failures"] += int(outcome.status == "failed")
                    if plan["failures"] >= 2:
                        self.archive_plan(
                            outcome.bot_id, plan, "paused", "repeated_failure"
                        )
                    else:
                        plan["phase"] = "ready"
                        self.store.put("plan", str(outcome.bot_id), plan)
            if (
                self.memory_mode != "frozen"
                and episode.get("tool_call")
                and hasattr(self.model, "reflect")
            ):
                self._spawn(
                    outcome.bot_id,
                    "reflection",
                    partial(self._reflect, outcome, episode),
                )
        else:
            pending = self.store.get("pending", outcome.action_id)
            if pending:
                pending.update(status=outcome.status, at=time.monotonic())
                self.store.put("pending", outcome.action_id, pending)

    async def _reflect(self, outcome: Outcome, episode: dict[str, Any]) -> None:
        reflect = getattr(self.model, "reflect", None)
        if reflect is None:
            return
        text = await reflect(episode["tool_call"], outcome.model_dump())
        self.store.put(
            "reflection",
            outcome.action_id,
            {
                "kind": "model_hypothesis",
                "bot": outcome.bot_id,
                "source": outcome.action_id,
                "text": text,
                "at": time.time(),
            },
        )

    async def _replan(self, snapshot: Observation, plan: dict[str, Any]) -> None:
        snapshot = self.supervisor.offers(snapshot)
        # Reserve this plan round durably before a billable call. A stale answer or
        # provider failure must not leave a ready plan that is retried every tick.
        plan["phase"] = "planning"
        plan["attempts"] = plan.get("attempts", 0) + 1
        self.store.put("plan", str(snapshot.bot.id), plan)
        if plan["attempts"] > 3:
            self.archive_plan(snapshot.bot.id, plan, "step_limit", "attempt_limit")
            return
        try:
            proposal = await self.model.converse(
                snapshot,
                "Continue this bounded leader plan only if its next step is currently offered. "
                "Choose continue if finished or clarification/resources are needed. Never repeat a failed purchase without changed resources. "
                + json.dumps(
                    {
                        "leader_request": plan["text"],
                        "authoritative_outcomes": plan["outcomes"],
                    },
                    ensure_ascii=False,
                ),
                True,
                [],
                False,
            )
        except (Exception, asyncio.CancelledError) as error:
            current = self.store.get("plan", str(snapshot.bot.id))
            if (
                current
                and current["id"] == plan["id"]
                and current["phase"] == "planning"
            ):
                reason = (
                    "interrupted"
                    if isinstance(error, asyncio.CancelledError)
                    else "provider_unavailable"
                )
                self.archive_plan(snapshot.bot.id, current, "paused", reason)
            raise
        latest = self.latest.get(snapshot.bot.id)
        current = self.store.get("plan", str(snapshot.bot.id))
        if current is None or current["id"] != plan["id"]:
            self._apply(
                snapshot,
                proposal.candidate_id,
                source="replan",
                veto="order_superseded",
            )
            return
        veto = None
        if self.leader_message.get(snapshot.bot.id) not in {None, plan["id"]}:
            veto = "order_superseded"
        elif (
            latest is None
            or latest.world != plan["world"]
            or self.authority(latest) != plan["leader"]
        ):
            veto = "plan_context_changed"
        result = self._apply(
            snapshot,
            proposal.candidate_id,
            tool_call=proposal.tool_call,
            source="replan",
            veto=veto,
        )
        if result.status == "persisted_for_send":
            plan.update(
                action_id=result.action_id,
                remaining=plan["remaining"] - 1,
                phase="waiting",
            )
            self.store.put("plan", str(snapshot.bot.id), plan)
        elif result.status == "vetoed":
            self.archive_plan(snapshot.bot.id, plan, "vetoed", result.reason)
        elif result.status == "continue":
            self.archive_plan(
                snapshot.bot.id, plan, "needs_clarification", "no_next_step"
            )
        else:
            self.archive_plan(snapshot.bot.id, plan, "paused", result.reason)

    async def drain(self) -> None:
        while self.pending:
            await asyncio.gather(*list(self.pending.values()), return_exceptions=True)

    def require_model_admission(self) -> None:
        if self.admission_ended or self.model_admission_closed:
            raise ValueError("A conversa foi encerrada para esta execução.")

    def close_admission(self) -> None:
        self.admission_ended = True
        self.model_admission_closed = True
        self.observe_only = True
        for task in [*self.pending.values(), *self.operator_tasks.values()]:
            task.cancel()

    async def close(self) -> None:
        self.close_admission()
        tasks: set[asyncio.Task[Any]] = {
            *self.pending.values(),
            *self.operator_tasks.values(),
        }
        if tasks:
            _, waiting = await asyncio.wait(tasks, timeout=0.5)
            if waiting and self.native_run:
                self.native_run.abort("model_shutdown_timeout")
        for key, task in list(self.pending.items()):
            if task.done():
                self.pending.pop(key, None)
        for bot, chat in list(self.operator_tasks.items()):
            if chat.done():
                self.operator_tasks.pop(bot, None)
