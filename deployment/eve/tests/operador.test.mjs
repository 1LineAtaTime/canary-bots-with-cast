import assert from "node:assert/strict";
import { test } from "node:test";
import { analisarOperacao, exemploOperacao } from "../agent/lib/operador.ts";
import anterior from "../exemplos/operador-anterior.json" with { type: "json" };
import atual from "../exemplos/operador-atual.json" with { type: "json" };

test("Operador separa diferença para o banco e variação entre coletas", () => {
  const texto = exemploOperacao();
  assert.match(texto, /^Simulação.*Operador/);
  assert.equal(texto.match(/Simulação/g)?.length, 1);
  assert.match(texto, /2026-01-10T11:00.*AMBER/);
  assert.match(texto, /500 XP a mais.*próximo salvamento/);
  assert.match(texto, /102 online/);
  assert.match(texto, /100 bots ativos.*2 humanos/);
  assert.match(texto, /2026-01-10T10:00.*GREEN.*\+1\.500 XP.*\+2 online.*\+2 humanos/);
  assert.doesNotMatch(texto, /perdeu|preservou/);
});

test("Operador rejeita datas empatadas, invertidas e relatórios de outra implantação", () => {
  for (const invalido of [
    null,
    atual,
    { ...anterior, generated_at: "2026-01-10T08:01:00-03:00" },
    { ...anterior, compose_project: "outro" },
    { ...anterior, generated_at: "ontem" },
  ]) {
    const texto = analisarOperacao(atual, invalido);
    assert.match(texto, /Comparação inconclusiva/);
    assert.doesNotMatch(texto, /Variações/);
  }
  for (const invalido of [null, { ...atual, verdict: "OK" }, { ...atual, deploy: {} }]) {
    assert.match(analisarOperacao(invalido), /^Inconclusivo/);
  }
});

test("Operador conserva o veredito se faltar o banco, o bot correto ou uma observação recente", () => {
  for (const incompleto of [
    { grizzle_persisted: null },
    { grizzle_persisted: { ...atual.grizzle_persisted, id: 65002 } },
    { grizzle_age_seconds: -6 },
    { grizzle_age_seconds: 61 },
    { grizzle_age_seconds: undefined },
  ]) {
    const texto = analisarOperacao({ ...atual, ...incompleto, verdict: "RED" }, anterior);
    assert.match(texto, /RED\.[\r\n]+Grizzle · Inconclusivo/);
    assert.match(texto, /sem comparação de progresso.*\+2 online/);
    assert.doesNotMatch(texto, /XP a mais|1\.500 XP/);
  }
});

test("Operador distingue nível e XP e não usa o delta do monitor no lugar do par recebido", () => {
  const texto = analisarOperacao(
    {
      ...atual,
      grizzle_live: { ...atual.grizzle_live, xp: 100001, level: 19 },
      grizzle_persisted: { id: 65001, experience: 100000, level: 20 },
      since_last_record: { xp: -10000, level: -2 },
    },
    anterior,
  );
  assert.match(texto, /jogo ficou abaixo/);
  assert.match(texto, /\+1 XP, nível 20 → 19/);
  assert.doesNotMatch(texto, /-10\.000|XP a mais/);
});

test("a ordem dos relatórios não garante a ordem das observações do Grizzle", () => {
  const instante = anterior.grizzle_live.last_observation;
  for (const last_observation of [instante, instante - 1, undefined, null, "ontem", false]) {
    const texto = analisarOperacao(
      { ...atual, grizzle_live: { ...atual.grizzle_live, last_observation } },
      anterior,
    );
    assert.match(texto, /500 XP a mais/);
    assert.match(texto, /sem comparação de progresso.*observações.*\+2 online.*\+2 humanos/);
    assert.doesNotMatch(texto, /\+1\.500 XP|nível 20 →/);
  }
  const semHoraAnterior = analisarOperacao(atual, {
    ...anterior,
    grizzle_live: { ...anterior.grizzle_live, last_observation: undefined },
  });
  assert.match(semHoraAnterior, /sem comparação de progresso.*\+2 online/);
});

test("o censo jamais é reconstruído pela diferença entre bots e status", () => {
  const { census } = atual.logs.game;
  for (const alteracao of [
    { state: "stale" },
    { age_seconds: 121 },
    { version: 1 },
    { counts: { ...census.counts, available: false } },
    { counts: { ...census.counts, available: undefined } },
    { counts: { ...census.counts, version: 1 } },
    { counts: { ...census.counts, version: undefined } },
    { counts: { ...census.counts, awake: 0 } },
    { counts: { ...census.counts, watched_bots: 1, anchors: 3 } },
    { counts: { ...census.counts, watched_bots: 1, viewers: 1, materialized: 0 } },
    { counts: { ...census.counts, anchors: 0 } },
    { counts: { ...census.counts, anchors: 8 } },
  ]) {
    const texto = analisarOperacao(
      { ...atual, logs: { game: { census: { ...census, ...alteracao } } } },
      anterior,
    );
    assert.match(texto, /102 online/);
    assert.match(texto, /Censo v2 indisponível/);
    assert.doesNotMatch(texto, /humanos|bots ativos/);
  }
  const semStatus = analisarOperacao({ ...atual, status: null, population: { online: 999 } });
  assert.match(semStatus, /Status nativo indisponível/);
  assert.match(semStatus, /2 humanos/);
  assert.doesNotMatch(semStatus, /999|102 online/);
});

test("censos sobrepostos, repetidos ou sem data preservam os totais sem sugerir tendência", () => {
  const inicio = anterior.logs.game.census.sampled_at;
  for (const instante of [inicio, "2026-01-10T09:59:40Z", undefined, "sem data"]) {
    const coleta = structuredClone(atual);
    coleta.logs.game.census.sampled_at = instante;
    const texto = analisarOperacao(coleta, anterior);
    assert.match(texto, /100 bots ativos.*2 humanos/);
    assert.match(texto, /\+1\.500 XP.*\+2 online.*sem comparação do censo/);
    assert.doesNotMatch(texto, /\+2 humanos|mesmo total de bots/);
  }
});

test("o Operador identifica o serviço afetado entre dependências do gateway", () => {
  for (const service of ["litellm-redis", "litellm-decisions", "litellm-db"]) {
    const texto = analisarOperacao({
      ...atual,
      verdict: "RED",
      services: [{ service, state: "running", health: "unhealthy" }],
    });
    assert.ok(texto.includes(`saúde de ${service}.`));
  }
});

test("Operador explica o AMBER de cada endpoint sem repetir texto do relatório", () => {
  for (const endpoint of [
    "web",
    "supervision_panel",
    "litellm_liveliness",
    "game_status_port",
    "metrics_ui",
  ]) {
    const texto = analisarOperacao({
      ...anterior,
      verdict: "AMBER",
      endpoints: {
        [endpoint]: { reachable: false, url: "PRIVADO", note: "PRIVADO" },
        PRIVADO: { reachable: false },
      },
      findings: [`${endpoint} is not reachable`, "PRIVADO"],
      next_actions: [`verify ${endpoint} before relying on it`, "PRIVADO"],
    });
    assert.match(texto, /AMBER/);
    assert.ok(texto.includes(endpoint));
    assert.match(texto, /indisponível.*Confira/);
    assert.doesNotMatch(texto, /PRIVADO|is not reachable|verify /);
  }
});

test("Operador separa sinal estruturado, achado conhecido e avisos do coletor", () => {
  const texto = analisarOperacao({
    ...anterior,
    verdict: "AMBER",
    endpoints: { web: { reachable: false }, game_status_port: { reachable: true } },
    findings: [
      "supervision_panel is not reachable",
      "game_status_port is not reachable",
      "litellm_liveliness is not reachable PRIVADO",
      "the Grizzle observation is stale (93s old)",
    ],
    grizzle_age_seconds: undefined,
    warnings: ["game log scan failed: PRIVADO", "cannot list Compose services: PRIVADO"],
  });
  assert.match(texto, /web indisponível.*site/);
  assert.match(texto, /supervision_panel indisponível.*supervisão/);
  assert.match(texto, /registros de game falhou/);
  assert.match(texto, /serviços do projeto Compose/);
  assert.match(texto, /Falta uma leitura recente.*Brain/);
  assert.equal(texto.match(/Simulação/g)?.length, 1);
  assert.doesNotMatch(texto, /game_status_port|PRIVADO|litellm/);
});

test("Operador indica inicialização e reinícios respeitando a janela e a telemetria", () => {
  const servico = { service: "game", state: "running", health: "starting", restarts: 3 };
  for (const uptime_seconds of [null, undefined, 1800]) {
    const texto = analisarOperacao({
      ...atual,
      services: [
        { ...servico, uptime_seconds },
        { ...servico, service: "brain", uptime_seconds: 1801, health: "healthy" },
        { ...servico, service: "lens" },
        { ...servico, service: "PRIVADO" },
      ],
    });
    assert.match(texto, /game.*iniciando.*saúde/);
    assert.match(texto, /game.*3.*reinício/);
    assert.doesNotMatch(texto, /brain|lens|PRIVADO/);
  }
});

test("Operador mostra a lacuna da telemetria ativa e a defasagem de relógio", () => {
  const texto = analisarOperacao({
    ...atual,
    lens_enabled: true,
    services: [{ service: "lens", state: "running", health: "healthy" }],
    logs: {
      game: { log_clock: { skew_seconds: -301, newest_entry: "PRIVADO" } },
      brain: { log_clock: { skew_seconds: 300 } },
    },
  });
  assert.match(texto, /clickhouse.*telemetria/);
  assert.match(texto, /game.*301.*relógio/);
  assert.doesNotMatch(texto, /PRIVADO|brain|--since/);
});

test("alerta de salvamento, erro e serviço omite texto livre e ignora telemetria opcional", () => {
  const texto = analisarOperacao({
    ...anterior,
    verdict: "RED",
    services: [
      { service: "lens", state: "exited", health: "none" },
      { service: "brain", state: "running", health: "unhealthy" },
      { service: "TEXTO_NAO_CONFIAVEL", state: "exited", health: "none" },
    ],
    logs: { game: { error_lines: 2, save_health: { last_save_count: 0, last_capture_count: 99 } } },
    warnings: ["TEXTO_NAO_CONFIAVEL"],
    findings: ["TEXTO_NAO_CONFIAVEL"],
    next_actions: ["TEXTO_NAO_CONFIAVEL"],
  });
  assert.match(texto, /RED/);
  assert.match(texto, /XP e nível coincidem/);
  assert.match(texto, /saúde de brain/);
  assert.match(texto, /gravou zero personagens/);
  assert.match(texto, /Linhas de erro em game · 2/);
  assert.match(texto, /Recomendações do coletor · 1/);
  assert.doesNotMatch(texto, /TEXTO_NAO_CONFIAVEL|lens|99/);
});

test("Operador distingue pulso ausente de progresso ainda pendente", () => {
  for (const [achado, aviso] of [
    ["brain worker pulse missing or stale", /Falta um pulso recente do Brain/],
    ["progress pending after a recent confirmed save", /progresso posterior aguarda gravação/],
    ["progress pending without a recent matching save", /Falta um salvamento recente/],
  ]) {
    const texto = analisarOperacao({ ...atual, findings: [achado, "oculto"] });
    assert.match(texto, aviso);
    assert.doesNotMatch(texto, /oculto/);
  }
});
