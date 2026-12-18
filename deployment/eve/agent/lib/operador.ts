import { z } from "zod";
import anteriorSimulado from "../../exemplos/operador-anterior.json" with { type: "json" };
import atualSimulado from "../../exemplos/operador-atual.json" with { type: "json" };
import { digest, explicarDigest } from "./progresso.ts";

const contagem = z.int().nonnegative();
const cabecalho = digest.pick({ compose_project: true, generated_at: true, verdict: true });

// O censo legado agrupava personagens observados com humanos. Só v2 distingue os dois.
const censo = z.object({
  version: z.literal(2),
  state: z.literal("available"),
  age_seconds: contagem.max(120),
  sampled_at: z.iso.datetime({ offset: true }).optional().catch(undefined),
  counts: z
    .object({
      version: z.literal(2),
      available: z.literal(true),
      active: contagem,
      humans: contagem,
      awake: contagem,
      hibernated: contagem,
      registered: contagem,
      materialized: contagem,
      watched_bots: contagem,
      viewers: contagem,
      anchors: contagem,
    })
    // Mesmas relações de population_census.py, inclusive para quem assiste a um bot.
    .refine(
      (c) =>
        c.awake + c.hibernated === c.active &&
        c.active <= c.registered &&
        c.watched_bots <= Math.min(c.materialized, c.viewers) &&
        c.humans + c.watched_bots <= c.anchors &&
        c.anchors <= c.humans + c.materialized,
    ),
});

// Falta de uma fonte não apaga o veredito registrado nem as demais medições.
const linhas = z.array(z.string()).optional().catch(undefined);
const relogio = z.object({ skew_seconds: z.int() }).optional().catch(undefined);
const servico = z.object({
  service: z.string(),
  state: z.string(),
  health: z.string(),
  restarts: contagem.optional().catch(undefined),
  uptime_seconds: contagem.optional().catch(undefined),
});
const endpoint = z.object({ reachable: z.boolean() }).optional().catch(undefined);
const registro = cabecalho.extend({
  simulacao: z.boolean().optional(),
  deploy: z.never().optional(),
  status: z.object({ players_online: contagem }).optional().catch(undefined),
  window_seconds: contagem.optional().catch(undefined),
  lens_enabled: z.boolean().optional().catch(undefined),
  services: z
    .array(servico.optional().catch(undefined))
    .transform((itens) => itens.filter((s) => s !== undefined))
    .optional()
    .catch(undefined),
  endpoints: z
    .object({
      web: endpoint,
      supervision_panel: endpoint,
      litellm_liveliness: endpoint,
      game_status_port: endpoint,
      metrics_ui: endpoint,
    })
    .optional()
    .catch(undefined),
  logs: z
    .object({
      game: z
        .object({
          census: censo.optional().catch(undefined),
          save_health: z.object({ last_save_count: contagem }).optional().catch(undefined),
          error_lines: contagem.optional().catch(undefined),
          log_clock: relogio,
        })
        .optional()
        .catch(undefined),
      brain: z
        .object({ error_lines: contagem.optional().catch(undefined), log_clock: relogio })
        .optional()
        .catch(undefined),
    })
    .optional()
    .catch(undefined),
  findings: linhas,
  next_actions: linhas,
  warnings: linhas,
});

function amostra(arquivo: unknown, agora?: number) {
  const dados = registro.safeParse(arquivo);
  if (!dados.success) return;
  const r = dados.data;
  const jogo = digest.safeParse(arquivo).data?.grizzle_live;
  const censo = r.logs?.game?.census;
  const recente = (hora: number | undefined, limite: number) =>
    agora === undefined || (hora !== undefined && agora - hora >= -5 && agora - hora <= limite);
  return {
    r,
    jogo: recente(jogo?.last_observation, 60) ? jogo : undefined,
    online: r.status?.players_online,
    bots: recente(Date.parse(censo?.sampled_at ?? "") / 1000, 120) ? censo?.counts : undefined,
    horaCenso: censo?.sampled_at,
  };
}

type Amostra = NonNullable<ReturnType<typeof amostra>>;
const delta = (n: number) => n.toLocaleString("pt-BR", { signDisplay: "exceptZero" });

function mudancas(atual: Amostra, anterior: unknown) {
  const antes = amostra(anterior);
  if (
    !antes ||
    !!antes.r.simulacao !== !!atual.r.simulacao ||
    Date.parse(antes.r.generated_at) >= Date.parse(atual.r.generated_at)
  ) {
    return "Comparação inconclusiva. Selecione um relatório anterior da mesma implantação.";
  }
  // A data de geração é do coletor. Duas coletas podem ler o mesmo registro do Brain.
  const inicio = antes.jogo?.last_observation;
  const fim = atual.jogo?.last_observation;
  const diferencas = [];
  if (!antes.jogo || !atual.jogo) {
    diferencas.push("sem comparação de progresso");
  } else if (inicio === undefined || fim === undefined || fim <= inicio) {
    diferencas.push("sem comparação de progresso (confira a ordem e o horário das observações)");
  } else {
    diferencas.push(
      `${delta(atual.jogo.xp - antes.jogo.xp)} XP, nível ${antes.jogo.level} → ${atual.jogo.level}`,
    );
  }
  if (antes.online !== undefined && atual.online !== undefined) {
    diferencas.push(`${delta(atual.online - antes.online)} online`);
  }
  if (antes.bots && atual.bots) {
    if (
      !antes.horaCenso ||
      !atual.horaCenso ||
      Date.parse(antes.horaCenso) >= Date.parse(atual.horaCenso)
    ) {
      diferencas.push("sem comparação do censo (confira a ordem e o horário das amostras)");
    } else {
      diferencas.push(
        atual.bots.active === antes.bots.active
          ? "mesmo total de bots ativos"
          : `${delta(atual.bots.active - antes.bots.active)} bots ativos`,
        `${delta(atual.bots.humans - antes.bots.humans)} humanos`,
      );
    }
  }
  return `Variações desde ${antes.r.generated_at} (${antes.r.verdict}) · ${diferencas.join(", ")}.`;
}

const opcionais = ["lens", "clickhouse"];
const conhecidos = [
  "game",
  "brain",
  "database",
  "web",
  "monitor",
  "monitor-snapshot",
  "eve",
  "litellm",
  "litellm-redis",
  "litellm-decisions",
  "litellm-db",
  ...opcionais,
];

function alertasDeServicos(r: Amostra["r"]) {
  const avisos = [];
  if (r.lens_enabled && r.services) {
    for (const nome of opcionais) {
      if (!r.services.some((s) => s.service === nome)) {
        avisos.push(`Falta ${nome} no inventário. Confira a configuração da telemetria ativa.`);
      }
    }
  }
  for (const s of r.services ?? []) {
    if (!r.lens_enabled && opcionais.includes(s.service)) continue;
    const nome = conhecidos.includes(s.service) ? s.service : "outro serviço";
    if (s.state !== "running") {
      avisos.push(
        `O serviço ${nome} não constava em execução. Confira o estado e eventuais paradas programadas.`,
      );
    } else if (s.health === "unhealthy") {
      avisos.push(`Falhou a verificação de saúde de ${nome}. Confira o diagnóstico do serviço.`);
    } else if (s.health === "starting") {
      avisos.push(`${nome} ainda estava iniciando. Acompanhe a próxima verificação de saúde.`);
    }
    // O contador é cumulativo. A janela qualifica o último início, não todos os reinícios.
    if (
      s.restarts &&
      (s.uptime_seconds === undefined ||
        r.window_seconds === undefined ||
        s.uptime_seconds <= r.window_seconds)
    ) {
      avisos.push(
        `Reinícios de ${nome} · ${s.restarts} no total. Confira a causa do último reinício.`,
      );
    }
  }
  return avisos;
}

const verificacoes = {
  web: "a resposta HTTP do site",
  supervision_panel: "o acesso ao painel de supervisão",
  litellm_liveliness: "a saúde do gateway LiteLLM",
  game_status_port: "a conectividade com a porta de status do jogo",
  metrics_ui: "a disponibilidade do painel de métricas",
} as const;

export function analisarOperacao(atual: unknown, anterior?: unknown, agora?: number): string {
  const dados = amostra(atual, agora);
  if (!dados) return "Inconclusivo. Confira o projeto, a data e o veredito do relatório do Canary.";
  const { r, jogo, online, bots } = dados;
  const resumo = [
    jogo
      ? explicarDigest(atual, "Simulação · Operador")
      : `Arquivo de ${r.generated_at} · estado geral registrado ${r.verdict}.\nGrizzle · Inconclusivo. Confira a identidade, a idade da observação e o progresso nas duas fontes.`,
  ];
  if (r.simulacao && !jogo) resumo.unshift("Simulação · Operador");
  resumo.push(
    online === undefined
      ? "Status nativo indisponível. Confira se a porta de status aceita conexões."
      : `Status nativo · ${online} online.`,
  );
  resumo.push(
    bots
      ? `Censo · ${bots.active === 1 ? "1 bot ativo" : `${bots.active} bots ativos`} (${bots.awake} ${bots.awake === 1 ? "acordado" : "acordados"}, ${bots.hibernated} ${bots.hibernated === 1 ? "hibernado" : "hibernados"}) e ${bots.humans} ${bots.humans === 1 ? "humano" : "humanos"}.`
      : "Censo v2 indisponível, vencido ou inconsistente. Confira a amostra de população.",
  );
  if (anterior !== undefined) resumo.push(mudancas(dados, anterior));

  resumo.push(...alertasDeServicos(r));
  for (const nome of Object.keys(verificacoes) as (keyof typeof verificacoes)[]) {
    const teste = r.endpoints?.[nome];
    if (
      teste?.reachable === false ||
      (!teste && r.findings?.includes(`${nome} is not reachable`))
    ) {
      resumo.push(`${nome} indisponível. Confira ${verificacoes[nome]}.`);
    }
  }

  const salvos = r.logs?.game?.save_health?.last_save_count;
  if (salvos === 0)
    resumo.push("O último salvamento gravou zero personagens. Investigue a gravação.");
  else if (salvos !== undefined)
    resumo.push(`Personagens no último salvamento concluído · ${salvos}.`);
  for (const servico of ["game", "brain"] as const) {
    const erros = r.logs?.[servico]?.error_lines;
    if (erros)
      resumo.push(
        `Linhas de erro em ${servico} · ${erros}. Confira as ocorrências na janela da coleta.`,
      );
    const desvio = r.logs?.[servico]?.log_clock?.skew_seconds;
    if (desvio !== undefined && Math.abs(desvio) > 300) {
      resumo.push(
        `Os registros de ${servico} diferem do horário da máquina em ${Math.abs(desvio)} s. Confira o relógio e a data do evento mais recente.`,
      );
    }
  }
  if (r.warnings?.length) {
    resumo.push("Há avisos de coleta. Verifique as fontes incompletas.");
    if (r.warnings.some((aviso) => aviso.startsWith("cannot list Compose services:"))) {
      resumo.push("Confira se o coletor conseguiu listar os serviços do projeto Compose.");
    }
    for (const nome of ["game", "brain"]) {
      if (r.warnings.some((aviso) => aviso.startsWith(`${nome} log scan failed:`))) {
        resumo.push(
          `A leitura dos registros de ${nome} falhou. Confira o período e os horários disponíveis.`,
        );
      }
    }
  }
  for (const achado of r.findings ?? []) {
    if (achado === "brain worker pulse missing or stale")
      resumo.push("Falta um pulso recente do Brain. Confira o ciclo do worker e os logs do Docker.");
    if (achado === "progress pending after a recent confirmed save")
      resumo.push("O último salvamento confere com o banco. O progresso posterior aguarda gravação.");
    if (achado === "progress pending without a recent matching save")
      resumo.push("Falta um salvamento recente que confira com o banco. Verifique a próxima gravação.");
    const limite = /^the party cap refused (\d{1,12}) group admissions since game start$/.exec(
      achado,
    );
    if (limite)
      resumo.push(`Entradas em grupo recusadas pelo limite desde o início do jogo · ${limite[1]}.`);
    if (bots?.active === 0 && achado === "the native census reports zero active bots")
      resumo.push("O censo não encontrou bots ativos. Confira o carregamento da população.");
    if (bots && achado === `only ${bots.active} bots are active in the native census`)
      resumo.push("O total de bots está abaixo do mínimo do coletor. Confira o carregamento.");
    if (!bots && online !== undefined && achado === `only ${online} players are online`)
      resumo.push("Há poucos personagens online. Confira a coleta do censo de população.");
    if (
      !bots &&
      online === 0 &&
      achado ===
        "the public status reports zero online characters and the active bot count is unknown"
    )
      resumo.push("Confira a visibilidade dos personagens hibernados no status público.");
    if (
      achado === "no live Grizzle observation" ||
      /^the Grizzle observation is stale \(\d+s old\)$/.test(achado)
    )
      resumo.push("Falta uma leitura recente do Grizzle. Confira se o Brain recebe os eventos.");
    if (achado === "the live observation timestamp is unavailable or in the future")
      resumo.push("A data da observação é inválida. Confira o relógio do Brain.");
    if (achado === "persisted player progress is unavailable; durability is unverified")
      resumo.push("Falta o registro persistido. Confira a leitura do personagem no banco.");
  }
  if (!r.findings || !r.next_actions) resumo.push("Lista de achados ou de recomendações ausente.");
  else
    resumo.push(
      `Achados · ${r.findings.length}. Recomendações do coletor · ${r.next_actions.length}.`,
    );
  if (r.verdict !== "GREEN" || r.next_actions?.length)
    resumo.push("A equipe decide a triagem com base no relatório original.");
  return resumo.join("\n");
}

export function exemploOperacao(): string {
  return analisarOperacao(atualSimulado, anteriorSimulado);
}
