import { createTrackView } from "/monitor-track.js";
import { createLessonImage } from "/monitor-lesson-image.js";

const $ = (id) => document.getElementById(id);
const integer = new Intl.NumberFormat("pt-BR");
const money = new Intl.NumberFormat("pt-BR", {
  style: "currency", currency: "USD", minimumFractionDigits: 2, maximumFractionDigits: 4,
});
const shortTime = new Intl.DateTimeFormat("pt-BR", {
  timeZone: "America/Sao_Paulo", hour: "2-digit", minute: "2-digit",
});
const shortDate = new Intl.DateTimeFormat("pt-BR", {
  timeZone: "America/Sao_Paulo", day: "2-digit", month: "2-digit",
});
const fullTime = new Intl.DateTimeFormat("pt-BR", {
  timeZone: "America/Sao_Paulo", day: "2-digit", month: "2-digit",
  hour: "2-digit", minute: "2-digit", second: "2-digit",
});
const names = {
  overview: ["Visão geral", "Evolução dos bots e atividade do Brain"],
  bots: ["Bots", "Elenco do mundo, telemetria e progresso por personagem"],
  brain: ["Brain", "Uso do modelo, decisões, custos e resultados no jogo"],
  learning: ["Aprendizados", "Resultados no jogo que ajudam o Brain a escolher objetivos"],
  map: ["Mapa e replay", "Trajetórias por coordenadas e gravações disponíveis"],
  casts: ["Casts", "Personagens disponíveis para assistir no OTClient"],
};
const actions = {
  hunt: "Caçada", retreat: "Retirada", resupply: "Reabastecer", target: "Alvo",
  hold: "Esperar", follow: "Seguir", continue: "Continuar", release: "Liberar", other: "Outras",
};
const outcomes = {
  accepted: "Aceito", running: "Em andamento", completed: "Concluído",
  failed: "Falhou", rejected: "Rejeitado", cancelled: "Cancelado",
  expired: "Expirado", proposed: "Proposto", unknown: "Sem resultado",
};
const poses = {
  IDLE: "Parado", HUNTING: "Caçando", TRAVELING: "Em viagem", PARTY: "Em grupo",
  COMBAT: "Em combate", FLEEING: "Recuando", DWELLING: "Em pausa", INACTIVE: "Inativo",
};
const reasons = {
  hibernated: "Hibernação", party_rejoined: "Chegou ao ponto de retorno",
  temple_reached: "Chegada ao templo confirmada",
  return_route_unavailable: "Rota de retorno indisponível", objective_timeout: "Objetivo expirou",
  hunt_progress: "Progresso confirmado na caça", shop_route_unavailable: "Loja inacessível",
  supplies_bought: "Suprimentos comprados", objective_started: "Objetivo iniciado",
  preference_applied: "Preferência aplicada", candidate_no_longer_eligible: "Ação deixou de ser elegível",
  new_objective: "Substituído por outro objetivo",
};
const tracks = createTrackView($("track-view"));
const lessonDialog = $("lesson-dialog");
const state = {
  page: "overview", window: 86400, data: null, selected: "", botPage: 0,
  castPage: 0, casts: null, castsAt: 0, castsBusy: false,
  runs: null, archiveBusy: false, overviewRequest: null, routeRequest: null,
  overviewPending: false, routePending: false, detailRequest: null, detailKey: "",
  learning: null, learningBots: [], learningKey: "", learningRequest: null, learningAt: 0,
  overviewAvailable: null, live: null, livePending: false, liveChecked: false,
};
let lessonRequest, lessonModel, lessonImageUrl, lessonScene;

const fmt = (value) => Number.isFinite(value) ? integer.format(value) : "—";
const cents = (value) => Number.isFinite(value) ? money.format(value / 1e9) : "—";
const when = (value, format = fullTime) => Number.isFinite(value) && value > 0 ? format.format(value * 1000) : "—";
const label = (value, dictionary = actions) => Object.hasOwn(dictionary, value) ? dictionary[value] : value ?? "—";
const actionType = (value) => label(value?.split(":")[0]);
const findBot = (key) => state.data?.bots.find((bot) => bot.key === key);
const featured = () => findBot("brain:65001") ?? state.data?.bots.find((bot) => bot.source === "brain_live");
const normalize = (text) => String(text ?? "").normalize("NFD").replace(/\p{M}/gu, "").toLocaleLowerCase("pt-BR");
const byName = (a, b) => (a.name ?? a.key).localeCompare(b.name ?? b.key, "pt-BR");
const byRecent = (a, b) => (b.last_observation ?? 0) - (a.last_observation ?? 0) || byName(a, b);

function element(tag, text, className) {
  const node = document.createElement(tag);
  if (text != null) node.textContent = text;
  if (className) node.className = className;
  return node;
}

function write(id, value) {
  $(id).textContent = value;
}

function messageRow(text, colspan) {
  const row = element("tr");
  const cell = element("td", text, "empty");
  cell.colSpan = colspan;
  row.append(cell);
  return row;
}

async function api(path, signal) {
  const response = await fetch(path, { cache: "no-store", headers: { Accept: "application/json" }, signal });
  const body = await response.json();
  if (!response.ok) throw new Error(body.error || "Fonte indisponível.");
  return body.data;
}

function statusText(bot) {
  if (bot.fresh) return poses[bot.state] ?? label(bot.state, {});
  return bot.source === "world_map" ? "Mapa salvo" : "Último estado";
}

function botRow(bot) {
  const row = element("tr");
  const name = element("th");
  name.scope = "row";
  const link = element("a", bot.name ?? `Bot ${bot.id ?? ""}`, "text-button");
  link.href = `#bots?${new URLSearchParams({ bot: bot.key })}`;
  name.append(link);
  const stateCell = element("td", null, "status-line");
  stateCell.append(element("span", null, bot.fresh ? "status-dot is-live" : "status-dot"), statusText(bot));
  row.append(name, stateCell, element("td", fmt(bot.level), "mono"),
    element("td", fmt(bot.xp), "mono"), element("td", when(bot.last_observation), "meta"));
  Array.from(row.cells).slice(1).forEach((cell, index) => {
    cell.dataset.label = ["Estado", "Nível", "XP", "Última observação"][index];
  });
  return row;
}

function selectPage(page, params = {}) {
  const query = new URLSearchParams(params).toString();
  location.hash = query ? `${page}?${query}` : page;
}

function useHash(focus = true) {
  const [page, query = ""] = location.hash.slice(1).split("?", 2);
  if (page === "monitor-content") return;
  const params = new URLSearchParams(query);
  const next = Object.hasOwn(names, page) ? page : "overview";
  if (state.page === "map" && next !== "map") {
    state.routeRequest?.abort();
    tracks.stop();
  }
  if (next !== "bots") {
    state.detailRequest?.abort();
    state.detailKey = "";
  }
  if (next !== "learning") {
    state.learningRequest?.abort();
    if (lessonDialog.open) lessonDialog.close();
  }
  state.page = next;
  state.selected = params.get("bot") || (next === "map" ? featured()?.key ?? "" : "");
  for (const link of document.querySelectorAll("[data-page]")) {
    if (link.dataset.page === next) link.setAttribute("aria-current", "page");
    else link.removeAttribute("aria-current");
  }
  document.querySelectorAll(".view").forEach((view) => { view.hidden = view.id !== `view-${next}`; });
  $("periods").hidden = !["overview", "brain", "learning"].includes(next);
  write("page-title", names[next][0]);
  write("page-description", names[next][1]);
  document.title = `${names[next][0]} · Observatório Canary`;
  if (focus) {
    $("page-title").focus({ preventScroll: true });
    window.scrollTo(0, 0);
  }
  if (next === "map") {
    $("track-mode").value = params.has("run") ? "archive" : "live";
    $("track-run-field").hidden = !params.has("run");
    $("track-bot").disabled = params.has("run");
    updateBotOptions();
    renderArchive(params.get("run"));
    if (params.has("run")) loadTrack(params.get("run"));
    else loadTrack();
  } else if (next === "casts") {
    renderCasts();
    loadCasts();
  } else if (next === "learning") {
    loadLearning();
  }
  renderCurrent();
}

function progressFacts(bot) {
  return [
    ["Último save", bot?.checkpoint_at == null ? "Sem registro" : when(bot.checkpoint_at)],
    ["XP pendente", bot?.pending_xp == null ? "Indisponível" : fmt(bot.pending_xp)],
  ];
}

function renderOverview() {
  const { world, usage, coverage, bots } = state.data;
  const botCount = (value, singular) => `${fmt(value)} ${singular}${value === 1 ? "" : "s"}`;
  write("metric-bots", fmt(world.registered));
  write("metric-bots-note", world.active != null ? `${botCount(world.active, "ativo")} · ${botCount(world.hibernated, "hibernado")}` : "Total global indisponível");
  write("metric-awake", fmt(world.awake));
  write("metric-awake-note", `${fmt(coverage.brain_fresh)} com telemetria recente`);
  const population = [
    ["Online (protocolo 7173)", world.online], ["Bots ativos", world.active],
    ["Bots hibernados", world.hibernated], ["Bots materializados", world.materialized],
    ["Humanos no jogo", world.humans], ["Bots com público real", world.watched_bots],
    ["Espectadores de cast", world.viewers], ["Âncoras de vigília", world.anchors],
  ];
  $("population-counts").replaceChildren(...population.map(([name, value]) => {
    const group = element("div");
    group.append(element("dt", name), element("dd", fmt(value)));
    return group;
  }));
  const source = { 1: "Censo Lua legado (v1)", 2: "Censo nativo do jogo (v2)" }[world.population_version] ?? "Censo";
  const timestamp = world.hibernation_at != null ? ` · ${when(world.hibernation_at)}` : "";
  const observed = world.legacy_tracked != null
    ? ` · Amostra legada de ${botCount(world.legacy_tracked, "bot")} (${botCount(world.legacy_awake, "acordado")}, ${botCount(world.legacy_hibernated, "hibernado")})` : "";
  write("population-source", `${source} · ${sourceStatus[world.population_state] ?? "Indisponível"}${timestamp}${observed}`);
  const usageOK = usage.available !== false;
  write("metric-decisions", usageOK ? fmt(usage.endpoints.find((row) => row.endpoint === "decisions")?.attempts ?? 0) : "—");
  write("metric-decisions-note", usageOK ? `${fmt(usage.totals.attempts)} chamadas no total` : "Sem dados de uso");
  write("metric-cost", usageOK ? cents(usage.totals.spent_nanousd) : "—");
  write("metric-cost-note", usageOK ? "Uso liquidado no período" : "Gasto indisponível");
  renderChart($("overview-chart"), usageOK ? usage.buckets : null);
  const bot = featured();
  const progress = progressFacts(bot);
  write("hero-saved", progress[0][1]);
  write("hero-pending", progress[1][1]);
  $("hero-track").disabled = !bot;
  if (bot) {
    write("hero-name", bot.name ?? `Bot ${bot.id}`);
    write("hero-xp", fmt(bot.xp));
    write("hero-level", fmt(bot.level));
    write("hero-status", statusText(bot));
    write("hero-objective", actionType(bot.objective));
  }
  const observedBots = bots.filter((item) => item.id != null).sort(byRecent).slice(0, 5);
  $("overview-bots").replaceChildren(...(observedBots.length ? observedBots.map(botRow) : [messageRow("Nenhum bot observado pelo Brain.", 5)]));
}

function renderBots() {
  const bot = findBot(state.selected);
  $("bot-detail").hidden = !bot;
  if (bot) {
    write("bot-detail-name", bot.name ?? `Bot ${bot.id}`);
    $("detail-learning").hidden = bot.id == null;
    if (bot.id != null) $("detail-learning").href = `#learning?${new URLSearchParams({ bot: bot.key })}`;
    const facts = [
      ["Nível", fmt(bot.level)], ["XP", fmt(bot.xp)], ["Vida", bot.health == null ? "—" : `${bot.health}%`],
      ...(bot.id === 65001 ? progressFacts(bot) : []),
      ["Abates no objetivo", fmt(bot.defeats)], ["Objetivo", actionType(bot.objective)],
      ["Posição", bot.position?.join(", ") ?? "—"], ["Última observação", when(bot.last_observation)],
      ["Brain", bot.autonomous ? "Autônomo" : bot.id != null ? "Observado" : "Sem telemetria"],
    ];
    $("bot-facts").replaceChildren(...facts.map(([title, value]) => {
      const group = element("div");
      group.append(element("dt", title), element("dd", value));
      return group;
    }));
    write("bot-actions", bot.eligible?.length ? `Ações da última observação · ${bot.eligible.slice(0, 12).map(actionType).join(", ")}` : "");
    if (state.detailKey !== bot.key) loadBotProgress(bot.key);
  }
  const term = normalize($("bot-search").value.trim());
  const filter = $("bot-filter").value;
  const sort = $("bot-sort").value;
  const bots = state.data.bots.filter((item) => {
    if (term && !normalize(`${item.name ?? ""} ${item.id ?? ""}`).includes(term)) return false;
    if (filter === "fresh") return item.fresh;
    if (filter === "observed") return item.id != null;
    if (filter === "world") return item.id == null && item.in_world_map;
    return true;
  });
  bots.sort(sort === "name" ? byName : sort === "recent" ? byRecent : (a, b) => (b[sort] ?? -1) - (a[sort] ?? -1) || byName(a, b));
  const pageSize = 25;
  const last = Math.max(0, Math.ceil(bots.length / pageSize) - 1);
  state.botPage = Math.min(state.botPage, last);
  const page = bots.slice(state.botPage * pageSize, (state.botPage + 1) * pageSize);
  $("full-bots").replaceChildren(...(page.length ? page.map(botRow) : [messageRow("Nenhum bot corresponde ao filtro.", 5)]));
  write("bot-count", `${fmt(bots.length)} de ${fmt(state.data.bots.length)} no elenco consultado`);
  write("bots-page", `Página ${state.botPage + 1} de ${last + 1}`);
  $("bots-prev").disabled = !state.botPage;
  $("bots-next").disabled = state.botPage >= last;
}

function renderList(id, rows, empty = "Sem registros no período.") {
  $(id).replaceChildren(...(rows.length ? rows : [element("li", empty, "empty")]));
}

function listRow(title, value, detail = "") {
  const row = element("li", null, "list-item");
  const cell = element("span");
  cell.append(element("strong", title));
  if (detail) cell.append(element("small", detail, "meta"));
  row.append(cell, element("span", value, "mono"));
  return row;
}

const taskRate = new Intl.NumberFormat("pt-BR", { style: "percent", maximumFractionDigits: 1 });
const taskScore = new Intl.NumberFormat("pt-BR", { maximumFractionDigits: 3 });
const plural = (n, singular, multiple) => `${fmt(n)} ${n === 1 ? singular : multiple}`;
const periodNames = { 3600: "1 hora", 21600: "6 horas", 86400: "24 horas", 604800: "7 dias" };

function taskRow(action) {
  const row = element("li", null, "task-row");
  const name = element("div");
  name.append(element("strong", label(action.action)),
    element("small", plural(action.count, "episódio", "episódios")));
  const rate = element("div");
  const score = element("div");
  rate.append(element("small", "Conclusão"));
  score.append(element("small", "Nota média"));
  const absent = (value) => value === null ? "Sem base de cálculo" : "Indisponível";
  if (Number.isFinite(action.completion_rate) && Number.isFinite(action.failed)) {
    rate.append(element("strong", taskRate.format(action.completion_rate), "task-rate"),
      element("small", `${fmt(action.completed)} de ${fmt(action.completed + action.failed)} concluídas`));
    const bar = element("progress");
    bar.value = action.completion_rate;
    bar.setAttribute("aria-label", `Conclusão em ${label(action.action)}`);
    rate.append(bar);
  } else {
    rate.append(element("strong", absent(action.completion_rate), "no-data"));
  }
  if (Number.isFinite(action.mean_reward) && Number.isFinite(action.scored)) {
    score.append(element("strong", taskScore.format(action.mean_reward), "task-score"),
      element("small", `em ${plural(action.scored, "episódio", "episódios")}`));
  } else {
    score.append(element("strong", absent(action.mean_reward), "no-data"));
  }
  row.append(name, rate, score);
  const counts = action.outcomes ? Object.entries(action.outcomes)
    .filter(([, count]) => count > 0)
    .map(([key, count]) => `${label(key, outcomes)}\u00a0(${fmt(count)})`)
    .join("  ·  ") : `${fmt(action.completed)} concluídas · Demais estados indisponíveis`;
  if (counts) row.append(element("small", counts, "task-status"));
  return row;
}

function renderExpenses(usage) {
  const available = usage.available !== false;
  const budget = usage.budget;
  const totals = usage.totals;
  $("expense-status").hidden = available;
  $("expense-values").hidden = $("expense-hint").hidden = !available;
  write("expense-window", `Janela de ${periodNames[state.data.window ?? state.window]}`);
  write("expense-paid", available ? cents(totals.spent_nanousd) : "—");
  write("expense-held", available ? cents(totals.reserved_nanousd) : "—");
  write("expense-prior", available && Number.isFinite(budget.reserved_prior_nanousd)
    ? cents(budget.reserved_prior_nanousd) : "Indisponível");
  write("brain-budget", available ? cents(budget.available) : "—");
  write("brain-budget-note", available
    ? `${cents(budget.spent)} liquidados · ${cents(budget.reserved)} reservados`
    : "Gasto indisponível");
}

function renderBrain() {
  const { usage, episodes, configuration = {} } = state.data;
  const totals = usage.totals;
  const available = usage.available !== false;
  write("brain-attempts", available ? fmt(totals.attempts) : "—");
  write("brain-settled", available ? fmt(totals.settled) : "—");
  write("brain-errors", available ? fmt(totals.recorded_errors) : "—");
  write("brain-errors-note", available ? `${fmt(totals.timeouts)} por timeout` : "Sem dados de uso");
  renderExpenses(usage);
  const model = configuration.effective_model ?? configuration.model ?? configuration.gateway?.effective_model;
  const upstream = configuration.upstream_provider;
  const provider = [upstream === "openai" ? "OpenAI" : upstream, configuration.provider === "litellm" ? "LiteLLM" : null].filter(Boolean).join(" via ");
  const route = configuration.decision_api ?? configuration.gateway?.decision_api;
  write("brain-model", ["Rota atual", ...[model, provider, route && `Decisões por ${route}`].filter(Boolean)].join(" · "));
  write("brain-rollout", configuration.awake_autonomy_percent != null
    ? `Rodízio de ${configuration.awake_autonomy_percent}% · ${fmt(configuration.max_awake_bots)} vagas simultâneas`
    : "");
  renderChart($("brain-chart"), available ? usage.buckets : null);
  renderList("brain-endpoints", (available ? usage.endpoints : []).map((item) => listRow(
    label(item.endpoint, { decisions: "Decisions", responses: "Responses", other: "Outros" }),
    `${fmt(item.attempts)} · ${cents(item.spent_nanousd)}`,
    [
      plural(item.settled, "liquidada", "liquidadas"),
      item.unsettled ? `${fmt(item.unsettled)} sem liquidação` : null,
      item.avg_latency_ms != null ? `${fmt(item.avg_latency_ms)} ms em média` : null,
      item.input_tokens || item.output_tokens ? `${fmt(item.input_tokens)} tokens de entrada · ${fmt(item.output_tokens)} de saída` : null,
    ].filter(Boolean).join(" · "),
  )), available ? "Sem registros no período." : "Gasto indisponível");
  write("task-sample", `${plural(episodes.total, "episódio", "episódios")}${episodes.truncated ? " · histórico parcial" : ""}`);
  $("task-sample").classList.toggle("partial", Boolean(episodes.truncated));
  renderList("brain-actions", episodes.actions.map(taskRow), "Sem tarefas no período.");
  renderList("brain-outcomes", episodes.outcomes.map((item) => listRow(label(item.status, outcomes), fmt(item.count))));
  write("brain-retreats", `${plural(episodes.retreats, "retirada", "retiradas")}${episodes.temple_arrivals != null ? ` · ${fmt(episodes.temple_arrivals)} no templo (${fmt(episodes.protected_arrivals)} em zona de proteção)` : ""} · ${plural(episodes.completed_hunts, "caçada concluída", "caçadas concluídas")}${episodes.truncated ? " · histórico parcial" : ""}`);
  const rows = episodes.recent.map((episode) => {
    const node = element("tr");
    const bot = findBot(`brain:${episode.bot}`);
    const name = element("th");
    name.scope = "row";
    const link = element("a", bot?.name ?? (episode.bot ? `Bot ${episode.bot}` : "—"), "text-button");
    if (bot) link.href = `#bots?${new URLSearchParams({ bot: bot.key })}`;
    name.append(link);
    node.append(name, element("td", when(episode.started), "mono"),
      element("td", label(episode.action)), element("td", [label(episode.status, outcomes), episode.reason && label(episode.reason, reasons)].filter(Boolean).join(" · ")),
      element("td", fmt(episode.xp_delta), "mono"));
    Array.from(node.cells).slice(1).forEach((cell, index) => { cell.dataset.label = ["Horário", "Ação", "Resultado", "XP"][index]; });
    return node;
  });
  $("brain-episodes").replaceChildren(...(rows.length ? rows : [messageRow("Sem episódios registrados no período.", 5)]));
}

function svg(tag, attrs = {}, text) {
  const node = document.createElementNS("http://www.w3.org/2000/svg", tag);
  for (const [key, value] of Object.entries(attrs)) node.setAttribute(key, value);
  if (text != null) node.textContent = text;
  return node;
}

function renderChart(chart, buckets) {
  if (!buckets?.length) {
    const message = buckets ? "Sem registros no período" : "Dados de uso indisponíveis";
    chart.setAttribute("aria-label", message);
    chart.replaceChildren(svg("text", { x: 320, y: 118, "text-anchor": "middle", class: "task-chart-note" }, message));
    return;
  }
  const left = 54, right = 625, top = 17, bottom = 195;
  const values = ["decisions", "responses"].map((endpoint) => buckets.map((bucket) => bucket.endpoints[endpoint]?.attempts ?? 0));
  const peak = Math.max(1, ...values.flat());
  const scale = peak <= 4 ? 1 : peak <= 20 ? 5 : peak <= 100 ? 20 : Math.ceil(peak / 100) * 20;
  const axisMax = Math.ceil(peak / scale) * scale;
  const x = (index) => left + index * (right - left) / Math.max(1, buckets.length - 1);
  const y = (value) => bottom - (bottom - top) * value / axisMax;
  const title = `Decisions: ${fmt(values[0].reduce((a, b) => a + b, 0))}. Responses: ${fmt(values[1].reduce((a, b) => a + b, 0))}.`;
  chart.setAttribute("aria-label", title);
  const nodes = [svg("title", {}, title)];
  for (let step = 0; step <= axisMax; step += scale) {
    nodes.push(svg("line", { class: "chart-grid", x1: left, x2: right, y1: y(step), y2: y(step) }),
      svg("text", { class: "chart-axis", x: left - 9, y: y(step) + 4, "text-anchor": "end" }, fmt(step)));
  }
  const tickFormat = state.data.window > 86400 ? shortDate : shortTime;
  const divisions = window.matchMedia("(max-width: 700px)").matches ? 3 : 6;
  const ticks = [...new Set(Array.from({ length: divisions + 1 }, (_, index) => Math.round((buckets.length - 1) * index / divisions)))];
  for (const index of ticks) {
    if (!buckets[index]) continue;
    nodes.push(svg("line", { class: "chart-grid", x1: x(index), x2: x(index), y1: top, y2: bottom }),
      svg("text", { class: "chart-axis", x: x(index), y: bottom + 18, "text-anchor": "middle" }, when(buckets[index].at, tickFormat)));
  }
  values.forEach((series, index) => {
    const tone = index ? "responses" : "decisions";
    nodes.push(svg("polyline", {
      class: `chart-line chart-line--${tone}`,
      points: series.map((value, position) => `${x(position)},${y(value)}`).join(" "),
    }));
  });
  if (peak === 1 && values.every((series) => series.every((value) => !value))) {
    nodes.push(svg("text", { class: "chart-empty", x: (left + right) / 2, y: (top + bottom) / 2, "text-anchor": "middle" }, "Sem chamadas no período"));
  }
  chart.replaceChildren(...nodes);
}

function renderCurrent() {
  if (state.page === "learning") {
    if (learningOptions() && state.learning) renderLearning();
    return;
  }
  if (!state.data) return;
  if (state.page === "overview") renderOverview();
  if (state.page === "bots") renderBots();
  if (state.page === "brain") renderBrain();
  if (state.page === "map" && updateBotOptions()) loadTrack();
}

const learningId = () => /^brain:([1-9]\d{0,9})$/.exec(state.selected)?.[1] ?? "";
const learnedBotName = (id) => findBot(`brain:${id}`)?.name ?? `Bot ${id}`;
const learningScore = (value) => Math.round(value * 100);
const learnedAction = ({ action, hunt_name: huntName }) => huntName ?? (
  action === "resupply" ? "Reabastecer" : `Caça #${action.split(":")[1]}`
);

function contextLabel(context) {
  const [, tier, vocation, party, floor, sectorX, sectorY] = context.split(":").map(Number);
  const vocations = ["", "Sorcerer", "Druid", "Paladin", "Knight", "Master Sorcerer", "Elder Druid", "Royal Paladin", "Elite Knight", "Monk", "Exalted Monk"];
  return [
    `Níveis ${Math.max(1, tier * 50)}–${tier * 50 + 49} · ${vocations[vocation] || `Vocação ${vocation}`} · ${party === 1 ? "Solo" : `Grupo de ${party}`}`,
    `Andar ${floor} · setor ${sectorX}, ${sectorY}`,
  ];
}

function learningBotLink(id) {
  const link = element("a", learnedBotName(id), "text-button");
  link.href = `#learning?${new URLSearchParams({ bot: `brain:${id}` })}`;
  return link;
}

function learningOptions() {
  const bot = learningId();
  const ids = new Set(state.learningBots.map((item) => String(item.bot)));
  for (const item of state.data?.bots ?? []) if (item.id != null) ids.add(String(item.id));
  if (bot) ids.add(bot);
  const rows = [...ids].map((id) => [id, learnedBotName(id)]).sort((a, b) => a[1].localeCompare(b[1], "pt-BR"));
  const select = $("learning-bot");
  const options = JSON.stringify(rows);
  const changed = options !== select.dataset.options;
  if (changed) {
    select.dataset.options = options;
    select.replaceChildren(new Option("Todos os bots", ""), ...rows.map(([id, name]) => new Option(name, id)));
  }
  select.value = bot;
  return changed;
}

function renderLearningTrend(trend) {
  const chart = $("learning-chart");
  const intervals = trend.filter((point) => point.count > 0 && Number.isFinite(point.mean));
  $("learning-chart-wrap").hidden = !intervals.length;
  if (!intervals.length) {
    chart.replaceChildren();
    write("learning-chart-note", "Sem episódios pontuados no período selecionado.");
    return;
  }
  const left = 54, right = 613, top = 21, bottom = 195;
  const x = (index) => left + (right - left) * index / Math.max(1, trend.length - 1);
  const y = (mean) => bottom - mean * (bottom - top);
  const nodes = [];
  for (const step of [0, 0.25, 0.5, 0.75, 1]) {
    nodes.push(svg("line", { class: "chart-grid", x1: left, x2: right, y1: y(step), y2: y(step) }),
      svg("text", { class: "chart-axis", x: left - 9, y: y(step) + 4, "text-anchor": "end" }, learningScore(step)));
  }
  const format = state.window > 86400 ? shortDate : shortTime;
  const ticks = new Set(Array.from({ length: 5 }, (_, index) => Math.round((trend.length - 1) * index / 4)));
  for (const index of ticks) {
    nodes.push(svg("text", { class: "chart-axis", x: x(index), y: bottom + 18, "text-anchor": "middle" }, when(trend[index].at, format)));
  }
  let prior = null;
  trend.forEach((point, index) => {
    if (!point.count || !Number.isFinite(point.mean)) { prior = null; return; }
    const cx = x(index), cy = y(point.mean);
    if (prior) nodes.push(svg("line", { class: "learning-score-line", x1: prior[0], y1: prior[1], x2: cx, y2: cy }));
    const dot = svg("circle", { class: "learning-score-point", cx, cy, r: 3.5 });
    dot.append(svg("title", {}, `${when(point.at)} · ${learningScore(point.mean)} de 100 · ${fmt(point.count)} episódios`));
    nodes.push(dot);
    prior = [cx, cy];
  });
  const total = intervals.reduce((sum, point) => sum + point.count, 0);
  const mean = intervals.reduce((sum, point) => sum + point.mean * point.count, 0) / total;
  const caption = `Média de ${learningScore(mean)} de 100 em ${fmt(total)} ${total === 1 ? "episódio" : "episódios"}.`;
  chart.setAttribute("aria-label", caption);
  chart.replaceChildren(...nodes);
  write("learning-chart-note", caption);
}

function learningPolicyRow(entry) {
  const row = element("tr", null, "learning-rank-row");
  const action = element("th");
  action.scope = "row";
  const title = learnedAction(entry);
  const open = element("button", "Diagrama e imagem", "lesson-open text-button");
  open.type = "button";
  open.setAttribute("aria-haspopup", "dialog");
  open.setAttribute("aria-label", `Diagrama e imagem de ${title}, ${learnedBotName(entry.bot)}, ${contextLabel(entry.context).join(", ")}`);
  open.addEventListener("click", () => openLesson(entry));
  action.append(element("span", title), open);
  const bot = element("td");
  bot.append(learningBotLink(entry.bot));
  const context = element("td");
  const [party, region] = contextLabel(entry.context);
  context.append(party, element("small", region, "meta"));
  const score = element("td");
  const meter = element("meter", null, "learning-progress");
  meter.min = 0;
  meter.max = 1;
  meter.value = entry.mean;
  meter.setAttribute("aria-label", `${learnedAction(entry)} em ${region}`);
  meter.setAttribute("aria-valuetext", `${learningScore(entry.mean)} de 100`);
  score.append(meter, element("span", `${learningScore(entry.mean)}/100`, "mono"));
  row.append(action, bot, context, element("td", fmt(entry.count), "mono"), score, element("td", when(entry.updated), "meta"));
  return row;
}

function learningEpisode(entry) {
  const row = element("li", null, "learning-card");
  const headline = element("div");
  const result = element("span", label(entry.status, outcomes), "learning-tag");
  result.dataset.tone = entry.status === "completed" ? "positive" : "negative";
  headline.append(element("strong", learnedAction(entry)), result);
  const detail = element("div", null, "meta");
  const extras = [entry.xp_delta != null && `${fmt(entry.xp_delta)} XP`, entry.defeats_delta != null && `${fmt(entry.defeats_delta)} abates`].filter(Boolean);
  detail.append(learningBotLink(entry.bot), ` · ${when(entry.started)} · ${contextLabel(entry.context)[1]}${extras.length ? ` · ${extras.join(" · ")}` : ""}`);
  row.append(headline, detail, element("strong", `${learningScore(entry.reward)}/100`, "mono"));
  return row;
}

function renderLearning() {
  if (lessonDialog.open) return;
  learningOptions();
  const data = state.learning;
  for (const [id, key] of Object.entries({ bots: "bots", contexts: "contexts", samples: "samples", rewards: "rewarded_episodes", usable: "usable", actions: "actions" })) {
    write(`learning-${id}`, fmt(data?.summary[key]));
  }
  if (!data) {
    $("learning-highlight").hidden = true;
    $("learning-chart-wrap").hidden = true;
    write("learning-chart-note", "");
    write("learning-policy-note", "");
    $("learning-policy").replaceChildren();
    $("learning-episodes").replaceChildren();
    write("learning-episode-note", "Por início do episódio");
    return;
  }
  renderLearningTrend(data.trend);
  const best = data.policy.reduce((top, entry) => entry.count >= 3 && entry.action.startsWith("hunt:") &&
    (!top || entry.mean > top.mean) ? entry : top, null);
  const highlight = $("learning-highlight");
  highlight.hidden = !best;
  if (best) highlight.replaceChildren(element("strong", learnedAction(best)),
    ` · ${learningScore(best.mean)}/100 em ${fmt(best.count)} amostras de ${learnedBotName(best.bot)} · ${contextLabel(best.context)[1]}`);
  write("learning-policy-note", data.truncation.policy_details || data.truncation.policy_source
    ? `Mostrando ${fmt(data.policy.length)} ações por contexto, das mais observadas`
    : "Ações ordenadas pelo número de amostras");
  const policyRows = $("learning-policy");
  if (!policyRows.contains(document.activeElement)) {
    policyRows.replaceChildren(...(data.policy.length
      ? data.policy.map(learningPolicyRow) : [messageRow("Nenhum histórico de aprendizagem para esta seleção.", 6)]));
  }
  write("learning-episode-note", data.truncation.episode_details || data.truncation.episode_source
    ? `Mostrando ${fmt(data.episodes.length)} episódios mais recentes`
    : "Por início do episódio");
  renderList("learning-episodes", data.episodes.map(learningEpisode), "Nenhum episódio pontuado para esta seleção no período.");
}

async function loadLearning(force = false) {
  const query = new URLSearchParams({ window: state.window });
  const bot = learningId();
  if (bot) query.set("bot", bot);
  const key = query.toString();
  const current = key === state.learningKey;
  if (current && (state.learningRequest && !state.learningRequest.signal.aborted || !force && Date.now() - state.learningAt < 30000)) return;
  if (!current) state.learningAt = 0;
  state.learningRequest?.abort();
  const controller = new AbortController();
  state.learningRequest = controller;
  state.learningKey = key;
  const feedback = $("learning-feedback");
  if (!current || !state.learning) {
    state.learning = null;
    renderLearning();
    feedback.hidden = false;
    feedback.dataset.state = "loading";
    feedback.textContent = "Consultando os resultados do Brain…";
  }
  try {
    state.learning = await api(`/api/monitor/learning?${key}`, controller.signal);
    state.learningBots = state.learning.bots;
    feedback.hidden = true;
    renderLearning();
  } catch (error) {
    if (controller.signal.aborted) return;
    feedback.hidden = false;
    feedback.dataset.state = "error";
    feedback.textContent = error.message;
  } finally {
    if (state.learningRequest === controller) {
      state.learningRequest = null;
      if (!controller.signal.aborted) state.learningAt = Date.now();
    }
  }
}

function clearLessonImage() {
  if (lessonImageUrl) URL.revokeObjectURL(lessonImageUrl);
  lessonImageUrl = null;
  $("lesson-image-preview").hidden = true;
  $("lesson-image").removeAttribute("src");
  $("lesson-download").hidden = true;
  $("lesson-download").removeAttribute("href");
  write("lesson-image-status", "");
}

const sceneArt = {
  farmine: ["A celebração em Farmine", "Grizzle sorri e ergue uma lanterna em uma mina iluminada por cristais."],
  hunt: ["Uma pausa na trilha", "Um aventureiro descansa perto de uma fogueira numa clareira iluminada pelo sol."],
  supplies: ["Preparativos para a próxima jornada", "Um aventureiro recebe um frasco em uma loja de poções iluminada por lanternas."],
};

function sceneFromLesson(policy, evidence) {
  const episode = evidence.find((item) => item.status === "completed") ?? evidence[0];
  const supply = policy.action === "resupply";
  const completed = episode?.status === "completed";
  const id = policy.bot === 65001 && policy.action === "hunt:1223" && completed ? "farmine"
    : supply && (!episode || completed) ? "supplies" : "hunt";
  const [title, alt] = sceneArt[id];
  const caption = episode ? [
    "Ilustração inspirada no episódio", supply ? "Reabastecimento" : "Caçada",
    label(episode.status, outcomes), when(episode.started),
    episode.xp_delta != null && `${episode.xp_delta > 0 ? "+" : ""}${fmt(episode.xp_delta)} XP`,
    episode.defeats_delta != null && `${fmt(episode.defeats_delta)} abates`,
  ].filter(Boolean).join(" · ") : "Cena temática deste aprendizado. O histórico disponível tem zero episódios correspondentes.";
  return { id, title, alt, caption, playing: false };
}

function setSceneMotion(playing) {
  if (!lessonScene) return;
  lessonScene.playing = playing;
  $("lesson-scene-art").src = `/monitor-scene-${lessonScene.id}${playing ? "" : "-still"}.webp`;
  write("lesson-scene-motion", playing ? "Parar animação" : "Animar cena");
}

function showLessonScene(visible) {
  const open = visible && Boolean(lessonScene);
  $("lesson-scene").hidden = !open;
  $("lesson-scene-button").setAttribute("aria-expanded", String(open));
  write("lesson-scene-button", open ? "Ocultar cena" : "Ver cena animada");
  const art = $("lesson-scene-art");
  if (!open) {
    art.removeAttribute("src");
    return;
  }
  art.alt = lessonScene.alt;
  write("lesson-scene-title", lessonScene.title);
  write("lesson-scene-evidence", lessonScene.caption);
  $("lesson-scene-download").href = `/monitor-scene-${lessonScene.id}.webp`;
  $("lesson-scene-download").download = `canary-cena-${lessonScene.id}.webp`;
  setSceneMotion(!matchMedia("(prefers-reduced-motion: reduce)").matches);
}

async function openLesson(entry) {
  lessonRequest?.abort();
  const request = new AbortController();
  lessonRequest = request;
  clearLessonImage();
  showLessonScene(false);
  lessonScene = null;
  lessonModel = null;
  $("lesson-content").hidden = true;
  $("lesson-image-button").disabled = false;
  write("lesson-title", learnedAction(entry));
  write("lesson-feedback", "Buscando as evidências desta ação…");
  lessonDialog.showModal();
  const query = new URLSearchParams({ bot: entry.bot, context: entry.context, action: entry.action });
  try {
    const { policy, usable, evidence, recorded_evidence: count } = await api(`/api/monitor/learning/lesson?${query}`, request.signal);
    if (request.signal.aborted) return;
    lessonScene = sceneFromLesson(policy, evidence);
    const effect = policy.action === "resupply"
      ? "O Brain guarda essa pontuação no histórico de reabastecimento deste contexto."
      : usable ? "A pontuação pode pesar na comparação com outras caças elegíveis neste contexto."
        : "A pontuação ainda está em observação. São necessárias 3 amostras neste contexto para ela influenciar a escolha.";
    lessonModel = {
      title: learnedAction(policy), bot: learnedBotName(policy.bot), context: contextLabel(policy.context),
      score: learningScore(policy.mean), samples: `${fmt(policy.count)} ${policy.count === 1 ? "amostra acumulada" : "amostras acumuladas"}`,
      effect, updated: when(policy.updated),
      evidence: evidence.map((outcome) => ({
        label: [label(outcome.status, outcomes), outcome.xp_delta != null && `${fmt(outcome.xp_delta)} XP`,
          outcome.defeats_delta != null && `${fmt(outcome.defeats_delta)} abates`].filter(Boolean).join(" · "),
        score: learningScore(outcome.reward), date: when(outcome.started),
      })),
      evidenceCount: count,
    };
    const { title, bot, context, score, samples, updated } = lessonModel;
    write("lesson-title", title);
    write("lesson-meta", `${bot} · Última atualização da política em ${updated}`);
    write("lesson-context", context.join(" · "));
    write("lesson-result", `${score}/100 na política, com ${samples}.`);
    write("lesson-effect", effect);
    write("lesson-evidence-note", count
      ? `${fmt(lessonModel.evidence.length)} de ${fmt(count)} episódios disponíveis para esta ação e contexto. Horários de início.`
      : "Há 0 episódios disponíveis para esta ação e contexto. A pontuação acumulada permanece na política.");
    $("lesson-evidence").replaceChildren(...lessonModel.evidence.map((outcome) => listRow(outcome.label, `${outcome.score}/100`, outcome.date)));
    $("lesson-content").hidden = false;
    write("lesson-feedback", "");
  } catch (error) {
    if (!request.signal.aborted) write("lesson-feedback", error.message);
  }
}

async function generateLessonImage() {
  if (!lessonModel) return;
  const model = lessonModel;
  const button = $("lesson-image-button");
  button.disabled = true;
  clearLessonImage();
  write("lesson-image-status", "Gerando a ficha visual…");
  try {
    const png = await createLessonImage(model);
    if (lessonModel !== model || !lessonDialog.open) return;
    lessonImageUrl = URL.createObjectURL(png);
    $("lesson-image").src = lessonImageUrl;
    $("lesson-image-preview").hidden = false;
    const filename = normalize(model.title).replace(/[^a-z0-9]+/g, "-").replace(/^-|-$/g, "");
    $("lesson-download").download = `aprendizado-canary-${filename || "bot"}.png`;
    $("lesson-download").href = lessonImageUrl;
    $("lesson-download").hidden = false;
    write("lesson-image-status", "Imagem pronta para baixar.");
  } catch {
    if (lessonModel === model) write("lesson-image-status", "A imagem não pôde ser gerada neste navegador.");
  } finally {
    if (lessonModel === model) button.disabled = false;
  }
}

function updateBotOptions() {
  if (!state.data) return false;
  const select = $("track-bot");
  const options = [...state.data.bots].sort((a, b) => Number(b.fresh) - Number(a.fresh) || byName(a, b));
  const key = state.selected || select.value || featured()?.key || options[0]?.key || "";
  const previous = select.value;
  const fingerprint = options.map((bot) => `${bot.key}=${bot.name}`).join("\n");
  if (select.dataset.options !== fingerprint) {
    select.dataset.options = fingerprint;
    select.replaceChildren(...options.map((bot) => new Option(bot.name ?? bot.key, bot.key)));
    if (!options.length) select.add(new Option("Nenhum bot disponível", ""));
  }
  select.value = options.some((item) => item.key === key) ? key : options[0]?.key ?? "";
  return previous !== select.value && $("track-mode").value === "live";
}

const replayTitle = (run) => {
  const bot = findBot(`brain:${run.manifest?.bot_id}`);
  return bot?.name ?? run.manifest?.bot_name ?? `Bot ${run.manifest?.bot_id ?? "—"}`;
};
const archiveHref = (id) => `/replay#${new URLSearchParams({ run: id })}`;
const archiveStatus = (run) => {
  if (run.incomplete) return "Registro parcial";
  return run.status === "running" ? "Sem encerramento registrado" : label(run.status, outcomes);
};

async function renderArchive(selected) {
  if (state.archiveBusy) return;
  if (!state.runs) {
    state.archiveBusy = true;
    try { state.runs = await api("/api/replays?limit=24"); }
    catch (error) {
      renderList("replay-library", [], error.message);
      return;
    } finally { state.archiveBusy = false; }
  }
  const select = $("track-run");
  const value = selected || select.value;
  select.replaceChildren(new Option("Selecione uma gravação", ""), ...state.runs.map((run) => (
    new Option(`${replayTitle(run)} · ${when(run.started)}${run.incomplete ? " · Parcial" : ""}`, run.id)
  )));
  select.value = value;
  $("replay-viewer").hidden = !state.runs.length;
  renderList("replay-library", state.runs.map((run) => {
    const row = listRow(replayTitle(run), "", [when(run.started), archiveStatus(run)].join(" · "));
    const links = element("span", null, "list-actions");
    const track = element("button", "Ver no mapa", "text-button");
    track.type = "button";
    track.addEventListener("click", () => selectPage("map", { run: run.id }));
    const replay = element("a", "Abrir replay ↗", "text-button");
    replay.href = archiveHref(run.id);
    links.append(track, replay);
    row.lastChild.replaceWith(links);
    return row;
  }), "Nenhuma gravação neste arquivo.");
}

async function loadTrack(explicitRun) {
  const run = explicitRun || $("track-run").value;
  const archive = $("track-mode").value === "archive";
  const key = $("track-bot").value;
  state.routeRequest?.abort();
  if ((archive && !run) || (!archive && !key)) {
    state.routePending = false;
    tracks.setTrack({ points: [], source: "" });
    tracks.setEvents([]);
    write("track-feedback", archive ? "Selecione uma gravação." : "Selecione um bot.");
    return;
  }
  const controller = new AbortController();
  state.routeRequest = controller;
  state.routePending = true;
  const identity = archive ? `archive:${run}` : key;
  if (state.trackKey !== identity) write("track-feedback", "Carregando posições…");
  state.trackKey = identity;
  try {
    if (archive) {
      const query = new URLSearchParams({ run });
      const [meta, samples] = await Promise.all([
        api(`/api/replay?${query}`, controller.signal),
        api(`/api/replay/track?${query}`, controller.signal),
      ]);
      const at = Number(meta.started) || 0;
      const points = samples.map((sample) => ({ at: at + sample.t_ms / 1000, ...sample.data.bot }));
      tracks.setTrack({ key: `archive:${run}`, points, source: "archive" });
      tracks.setEvents([]);
      write("track-feedback", `${fmt(points.length)} amostras · ${archiveStatus(meta)}. O comparador abre os eventos gravados.`);
      const events = await api(`/api/replay/timeline?${query}&at=${meta.duration_ms}`, controller.signal);
      tracks.setEvents(events.map((event) => ({
        at: at + event.t_ms / 1000,
        title: label(event.kind, { outcome: "Resultado", decision: "Decisão", intent: "Objetivo", request: "Chamada ao modelo", lifecycle: "Ciclo do bot", proposal: "Proposta" }),
        detail: [event.data.candidate_id || event.data.candidate, event.data.status && label(event.data.status, outcomes), event.data.reason && label(event.data.reason, reasons)].filter((value) => typeof value === "string").join(" · "),
      })));
    } else {
      const data = await api(`/api/monitor/track?${new URLSearchParams({ bot: key })}`, controller.signal);
      tracks.setTrack({
        key, points: data.points,
        source: data.source,
      });
      tracks.setEvents((data.episodes?.recent ?? []).map((item) => ({
        at: item.started, title: label(item.action),
        detail: [label(item.status, outcomes), item.reason && label(item.reason, reasons)].filter(Boolean).join(" · "),
      })));
      write("track-feedback", data.points.length ? [
        `${fmt(data.points.length)} ${data.points.length === 1 ? "amostra" : "amostras"} de posição`,
        data.storage === "monitor_history" ? "Histórico do monitor" : null,
      ].filter(Boolean).join(" · ") : "Nenhuma posição disponível para este bot.");
    }
  } catch (error) {
    if (controller.signal.aborted) return;
    tracks.setTrack({ points: [], source: "" });
    tracks.setEvents([]);
    write("track-feedback", error.message);
  } finally {
    if (state.routeRequest === controller) state.routePending = false;
  }
}

async function loadBotProgress(key) {
  state.detailRequest?.abort();
  const controller = new AbortController();
  state.detailRequest = controller;
  if (state.detailKey !== key) {
    state.detailKey = key;
    $("bot-progress-wrap").hidden = true;
    $("bot-episode-panel").hidden = true;
    write("bot-history-note", "Carregando evolução…");
  }
  try {
    const data = await api(`/api/monitor/track?${new URLSearchParams({ bot: key })}`, controller.signal);
    const episodes = data.episodes;
    $("bot-episode-panel").hidden = !episodes?.total;
    if (episodes?.total) {
      write("bot-episode-summary", `${fmt(episodes.total)} em 24 h · ${fmt(episodes.completed_hunts)} caçadas concluídas${episodes.truncated ? " · histórico parcial" : ""}`);
      renderList("bot-episode-list", episodes.recent.slice(0, 6).map((episode) => listRow(
        label(episode.action), when(episode.started),
        [label(episode.status, outcomes), episode.reason && label(episode.reason, reasons),
          episode.xp_delta != null && `${fmt(episode.xp_delta)} XP`].filter(Boolean).join(" · "),
      )));
    }
    const points = data.points.filter((point) => Number.isFinite(point.xp));
    if (points.length < 2) {
      write("bot-history-note", "A evolução do XP aparece conforme o monitor recebe novas observações do Brain.");
      return;
    }
    const first = points[0], last = points.at(-1);
    const min = Math.min(...points.map((point) => point.xp));
    const max = Math.max(...points.map((point) => point.xp));
    const x = (point) => 72 + (point.at - first.at) * 540 / Math.max(1, last.at - first.at);
    const y = (point) => max === min ? 98 : 188 - (point.xp - min) * 166 / (max - min);
    const graph = $("bot-progress");
    const chunks = [];
    for (const point of points) {
      if (!chunks.length || point.break_before) chunks.push([]);
      chunks.at(-1).push(`${x(point)},${y(point)}`);
    }
    graph.replaceChildren(
      svg("line", { class: "chart-grid", x1: 72, x2: 612, y1: 188, y2: 188 }),
      svg("text", { class: "chart-axis", x: 65, y: 192, "text-anchor": "end" }, fmt(min)),
      svg("text", { class: "chart-axis", x: 65, y: 27, "text-anchor": "end" }, fmt(max)),
      svg("text", { class: "chart-axis", x: 72, y: 211 }, when(first.at, shortTime)),
      svg("text", { class: "chart-axis", x: 612, y: 211, "text-anchor": "end" }, when(last.at, shortTime)),
      ...chunks.map((part) => svg("polyline", { class: "chart-line chart-line--responses", points: part.join(" ") })),
    );
    const delta = last.xp - first.xp;
    graph.setAttribute("aria-label", `XP de ${fmt(first.xp)} a ${fmt(last.xp)}`);
    $("bot-progress-wrap").hidden = false;
    write("bot-history-note", `${delta > 0 ? "+" : ""}${fmt(delta)} XP entre as amostras de ${when(first.at)} e ${when(last.at)}.`);
  } catch (error) {
    if (!controller.signal.aborted) write("bot-history-note", error.message);
  }
}

async function loadCasts(force = false) {
  if (state.castsBusy || !force && Date.now() - state.castsAt < 5000) return;
  state.castsBusy = true;
  $("cast-refresh").disabled = true;
  write("cast-feedback", "Consultando casts…");
  try {
    state.casts = await api("/api/monitor/casts");
    write("cast-feedback", "");
    renderCasts();
  } catch (error) {
    state.casts = null;
    state.castPage = 0;
    $("cast-list").replaceChildren();
    write("cast-count", "");
    write("cast-page", "");
    $("cast-prev").disabled = $("cast-next").disabled = true;
    write("cast-feedback", error.message);
  } finally {
    $("cast-refresh").disabled = false;
    state.castsAt = Date.now();
    state.castsBusy = false;
  }
}

function renderCasts() {
  if (!state.casts) return;
  const query = normalize($("cast-search").value.trim());
  const rows = state.casts.characters.filter((item) => normalize(item.name).includes(query));
  const perPage = 25;
  const last = Math.max(0, Math.ceil(rows.length / perPage) - 1);
  state.castPage = Math.min(state.castPage, last);
  const items = rows.slice(state.castPage * perPage, (state.castPage + 1) * perPage);
  const vocations = { 1: "Sorcerer", 2: "Druid", 3: "Paladin", 4: "Knight", 5: "Master Sorcerer", 6: "Elder Druid", 7: "Royal Paladin", 8: "Elite Knight", 9: "Monk" };
  renderList("cast-list", items.map((cast) => {
    const item = listRow(cast.name, "", [cast.level && `Nível ${cast.level}`, typeof cast.vocation === "number" ? vocations[cast.vocation] : cast.vocation].filter(Boolean).join(" · "));
    const copy = element("button", "Copiar nome", "text-button");
    copy.type = "button";
    copy.addEventListener("click", () => copyText(cast.name));
    item.lastChild.replaceWith(copy);
    return item;
  }), query ? "Nenhum cast corresponde à busca." : "Nenhuma transmissão disponível agora.");
  write("cast-count", [`${fmt(rows.length)} ${rows.length === 1 ? "personagem" : "personagens"}`, state.casts.world].filter(Boolean).join(" · "));
  write("cast-page", `Página ${state.castPage + 1} de ${last + 1}`);
  $("cast-prev").disabled = !state.castPage;
  $("cast-next").disabled = state.castPage >= last;
}

async function copyText(text) {
  try {
    await navigator.clipboard.writeText(text);
    write("cast-feedback", `Copiado · ${text}`);
  } catch { write("cast-feedback", `Selecione e copie · ${text}`); }
}

const liveSourceNames = { brain: "Leitura do Brain", game: "Servidor do jogo", world_map: "World Map", population: "Censo de bots" };
const sourceStatus = { current: "Atual", stale: "Atrasada", unavailable: "Indisponível" };

function showConnection() {
  let text = "Conectando";
  let mode = "loading";
  if (state.overviewAvailable === false || state.liveChecked && !state.live) {
    text = "Sem conexão";
    mode = "offline";
  } else if (state.live && state.overviewAvailable) {
    const current = state.live.sources.filter((source) => source.state === "current").length;
    if (current && current === state.live.sources.length) {
      text = "Ao vivo";
      mode = "current";
    } else {
      text = current ? "Fontes parciais" : "Dados indisponíveis";
      mode = "partial";
    }
  }
  for (const id of ["sidebar-connection", "live-state"]) {
    $(id).dataset.state = mode;
    $(id).replaceChildren(element("span", null, mode === "current" ? "status-dot is-live" : "status-dot"), text);
  }
}

function renderLiveSources() {
  if (!state.live) {
    $("live-sources").replaceChildren();
    write("live-readout", "A atualização automática vai tentar consultar as fontes novamente.");
    return;
  }
  const { at, sources } = state.live;
  $("live-sources").replaceChildren(...sources.map((source) => {
    const group = element("div");
    group.dataset.state = source.state;
    const details = element("dd");
    details.append(element("span", null, source.state === "current" ? "status-dot is-live" : "status-dot"),
      sourceStatus[source.state] ?? sourceStatus.unavailable);
    if (source.last_at != null) details.append(element("small", when(source.last_at), "meta"));
    group.append(element("dt", liveSourceNames[source.id] ?? source.id), details);
    return group;
  }));
  const latestObservation = (state.data?.bots ?? []).reduce((latest, bot) =>
    bot.id == null ? latest : Math.max(latest, bot.last_observation ?? 0), 0);
  const telemetry = latestObservation ? ` · Última telemetria de bot em ${when(latestObservation)}` : "";
  write("live-readout", `Verificado em ${when(at)}${telemetry} · consulta automática a cada 12 s com o painel visível`);
}

async function refreshLive(manual = false) {
  if (state.livePending) return;
  state.livePending = true;
  $("live-refresh").disabled = true;
  if (manual) write("live-feedback", "Verificando as fontes…");
  try {
    state.live = await api("/api/monitor/live");
    if (manual) write("live-feedback", `${fmt(state.live.sources.filter((source) => source.state === "current").length)} de ${fmt(state.live.sources.length)} fontes atuais.`);
  } catch {
    state.live = null;
    if (manual) write("live-feedback", "Não foi possível consultar as fontes agora.");
  } finally {
    state.liveChecked = true;
    state.livePending = false;
    $("live-refresh").disabled = false;
    showConnection();
    renderLiveSources();
  }
}

async function refreshOverview() {
  state.overviewRequest?.abort();
  const controller = new AbortController();
  state.overviewRequest = controller;
  state.overviewPending = true;
  try {
    const selectedWindow = state.window;
    const response = await api(`/api/monitor?window=${selectedWindow}`, controller.signal);
    if (controller.signal.aborted) return;
    state.data = { ...response, window: selectedWindow };
    state.overviewAvailable = true;
    showConnection();
    if (state.live && !$("live-panel").hidden) renderLiveSources();
    $("global-error").hidden = true;
    const href = state.data.links?.supervision;
    const supervision = $("supervision-link");
    supervision.hidden = !(href === "/" || /^http:\/\/(127\.0\.0\.1|localhost):\d+\/$/.test(href ?? ""));
    if (!supervision.hidden) supervision.href = href;
    write("last-update", `Atualizado em ${when(state.data.at)} · horário de Brasília`);
    renderCurrent();
  } catch (error) {
    if (controller.signal.aborted) return;
    state.overviewAvailable = false;
    showConnection();
    $("global-error").hidden = false;
    write("global-error", error.message);
  } finally {
    if (state.overviewRequest === controller) state.overviewPending = false;
  }
}

function refreshDashboard(force = false) {
  if (!state.overviewPending) refreshOverview();
  refreshLive(force);
  if (state.page === "map" && $("track-mode").value === "live" && !state.routePending) loadTrack();
  if (state.page === "bots" && findBot(state.selected)) loadBotProgress(state.selected);
  if (state.page === "casts") loadCasts(force);
  if (state.page === "learning") loadLearning(force);
}

$("live-check").addEventListener("click", () => {
  const panel = $("live-panel");
  panel.hidden = !panel.hidden;
  $("live-check").setAttribute("aria-expanded", String(!panel.hidden));
  if (!panel.hidden) refreshDashboard(true);
});
$("live-refresh").addEventListener("click", () => refreshDashboard(true));
$("lesson-image-button").addEventListener("click", generateLessonImage);
$("lesson-scene-button").addEventListener("click", () => showLessonScene($("lesson-scene").hidden));
$("lesson-scene-motion").addEventListener("click", () => setSceneMotion(!lessonScene?.playing));
lessonDialog.addEventListener("close", () => {
  if (lessonDialog.open) return;
  lessonRequest?.abort();
  lessonModel = null;
  showLessonScene(false);
  lessonScene = null;
  clearLessonImage();
});
document.querySelectorAll("[data-window]").forEach((button) => button.addEventListener("click", () => {
  state.window = Number(button.dataset.window);
  document.querySelectorAll("[data-window]").forEach((part) => part.setAttribute("aria-pressed", String(part === button)));
  refreshOverview();
  if (state.page === "learning") loadLearning();
}));
for (const id of ["bot-search", "bot-filter", "bot-sort"]) $(id).addEventListener(id === "bot-search" ? "input" : "change", () => {
  state.botPage = 0;
  if (state.data) renderBots();
});
$("bots-prev").addEventListener("click", () => { state.botPage--; renderBots(); });
$("bots-next").addEventListener("click", () => { state.botPage++; renderBots(); });
$("hero-track").addEventListener("click", () => selectPage("map", { bot: featured().key }));
$("detail-track").addEventListener("click", () => selectPage("map", { bot: state.selected }));
$("learning-bot").addEventListener("change", () => {
  const bot = $("learning-bot").value;
  selectPage("learning", bot ? { bot: `brain:${bot}` } : {});
});
$("track-bot").addEventListener("change", () => {
  if ($("track-mode").value === "live") selectPage("map", { bot: $("track-bot").value });
});
$("track-mode").addEventListener("change", () => {
  const archive = $("track-mode").value === "archive";
  $("track-run-field").hidden = !archive;
  $("track-bot").disabled = archive;
  if (!archive && new URLSearchParams(location.hash.split("?")[1]).has("run")) {
    selectPage("map", { bot: $("track-bot").value });
    return;
  }
  loadTrack();
});
$("track-run").addEventListener("change", () => {
  const run = $("track-run").value;
  if (run) selectPage("map", { run });
  else loadTrack();
});
$("copy-cast").addEventListener("click", () => copyText("@cast"));
$("cast-refresh").addEventListener("click", () => loadCasts(true));
$("cast-search").addEventListener("input", () => { state.castPage = 0; renderCasts(); });
$("cast-prev").addEventListener("click", () => { state.castPage--; renderCasts(); });
$("cast-next").addEventListener("click", () => { state.castPage++; renderCasts(); });
window.addEventListener("hashchange", () => useHash());
useHash(false);
refreshDashboard();
setInterval(() => {
  if (!document.hidden) refreshDashboard();
}, 12000);
document.addEventListener("visibilitychange", () => {
  if (!document.hidden) refreshDashboard();
});
