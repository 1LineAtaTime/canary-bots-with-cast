import { z } from "zod";
import exemplo from "../../exemplos/episodios.json" with { type: "json" };

// O Observatório publica até 40 detalhes, selecionados pelo início nas últimas 24 h.
// Fonte: canary_brain/analytics.py, Analytics.trajectory e _episodes.
const id = z.int().positive().max(0xffff_ffff);
const instante = z.number().nonnegative().max(253_402_300_799);
const acoes = {
  hunt: "caça",
  resupply: "reposição",
  retreat: "recuo",
  follow: "seguir",
  target: "seleção de alvo",
  hold: "espera",
  continue: "continuação",
  other: "outra ação",
};
const estados = {
  completed: "concluído",
  failed: "falhou",
  rejected: "rejeitado",
  cancelled: "cancelado",
  expired: "expirado",
  proposed: "proposto",
  accepted: "aceito",
  running: "em andamento",
};
const episodio = z.object({
  bot: id,
  started: instante,
  action: z.enum(Object.keys(acoes) as (keyof typeof acoes)[]),
  status: z.enum(Object.keys(estados) as (keyof typeof estados)[]),
  terminal: z.boolean().optional(),
  reason: z.string().max(120).nullish(),
  xp_delta: z.int().nullish(),
  defeats_delta: z.int().nonnegative().nullish(),
});
const trajetoria = z.object({
  simulacao: z.boolean().optional(),
  data: z.object({
    bot: z.string(),
    sampled_at: instante,
    episodes: z.object({
      total: z.int().nonnegative(),
      truncated: z.boolean(),
      recent: z.array(episodio).max(40),
    }),
  }),
});

// Traduz apenas os códigos conhecidos. Nomes, coordenadas e texto livre ficam fora da resposta.
const motivosFalha = new Map([
  ["objective_timeout", "prazo do objetivo esgotado"],
  ["hunt_removed", "roteiro de caça removido"],
  ["route_unavailable", "rota indisponível"],
  ["return_route_unavailable", "rota de volta indisponível"],
  ["floor_route_unavailable", "rota entre andares indisponível"],
  ["shop_route_unavailable", "rota até a loja indisponível"],
  ["potion_shop_unavailable", "loja de poções indisponível"],
  ["purchase_incomplete_or_insufficient_funds", "compra incompleta ou saldo insuficiente"],
  ["no_confirmed_combat_progress", "ausência de progresso confirmado em combate"],
  ["party_death", "morte no grupo"],
  ["death", "morte do personagem"],
]);
const iso = (valor: number) => new Date(valor * 1000).toISOString();
const semDesfecho = (e: z.infer<typeof episodio>) =>
  ["proposed", "accepted", "running"].includes(e.status);

export function analisarEpisodios(dados: unknown, bot = 65001): string {
  const resultado = trajetoria.safeParse(dados);
  if (!resultado.success || !id.safeParse(bot).success) {
    return "Inconclusivo. Confira o JSON de trajetória do Brain e o identificador do bot.";
  }
  const { data } = resultado.data;
  const { recent, total, truncated } = data.episodes;
  if (data.bot !== `brain:${bot}` || recent.some((e) => e.bot !== bot)) {
    return "Inconclusivo. A trajetória e os episódios precisam pertencer ao bot selecionado.";
  }
  if (
    recent.length !== Math.min(total, 40) ||
    recent.some((e) => e.started > data.sampled_at || e.started < data.sampled_at - 86400)
  ) {
    return "Inconclusivo. A contagem ou o período dos episódios diverge da coleta.";
  }
  if (!recent.length) return "Inconclusivo. A amostra não traz episódios do bot.";
  if (
    recent.some(
      (e) => e.terminal !== undefined && e.status !== "proposed" && e.terminal === semDesfecho(e),
    )
  ) {
    return "Inconclusivo. O estado de um episódio contradiz a indicação de encerramento.";
  }
  if (new Set(recent.map((e) => e.started)).size !== recent.length) {
    return "Inconclusivo. Episódios com o mesmo início impedem confirmar a ordem.";
  }

  const personagem = bot === 65001 ? "Grizzle (65001)" : `Bot ${bot}`;
  const lista = recent.toSorted((a, b) => a.started - b.started);
  const concluidos = lista.filter((e) => e.status === "completed").length;
  const falhas = lista.filter((e) => e.status === "failed");
  const pendentes = lista.filter(semDesfecho).length;
  const outros = lista.length - concluidos - falhas.length - pendentes;
  const linhas = [
    `${personagem} · Observatório · coleta em ${iso(data.sampled_at)}`,
    `Fatos · episódios detalhados ${lista.length} · concluídos ${concluidos} · falhas ${falhas.length} · interrompidos ou rejeitados ${outros} · sem desfecho ${pendentes}`,
  ];
  if (resultado.data.simulacao) linhas.unshift("Simulação · episódios sintéticos");
  if (truncated || total > lista.length) {
    linhas.push(
      `Histórico parcial. O relatório contabiliza ${total.toLocaleString("pt-BR")} episódios retidos na janela de 24 h.`,
    );
  }
  // A cronologia curta pode conter apenas sucessos posteriores a uma sequência de falhas.
  const grupos = new Map<string, number>();
  let semMotivoReconhecido = 0;
  for (const e of falhas) {
    const motivo = motivosFalha.get(e.reason ?? "");
    if (!motivo) {
      semMotivoReconhecido++;
      continue;
    }
    const nome = `${acoes[e.action]} com ${motivo}`;
    grupos.set(nome, (grupos.get(nome) ?? 0) + 1);
  }
  if (grupos.size) {
    const motivos = [...grupos].sort((a, b) => b[1] - a[1]).map(([nome, n]) => `${n} × ${nome}`);
    linhas.push(`Falhas por motivo · ${motivos.join(" · ")}.`);
  }
  if (semMotivoReconhecido) {
    linhas.push(
      `Falhas sem motivo reconhecido · ${semMotivoReconhecido}. Verifique cada uma em separado.`,
    );
  }
  const rejeitados = lista.filter(
    (e) => e.status === "rejected" && e.reason === "candidate_no_longer_eligible",
  ).length;
  if (rejeitados) linhas.push(`Rejeições por perda de elegibilidade da opção · ${rejeitados}.`);
  linhas.push("Inícios em ordem cronológica, até os seis mais recentes");
  const recentes = lista.slice(-6);
  for (const e of recentes) {
    const linha = [iso(e.started), acoes[e.action], estados[e.status]];
    if (e.status === "failed") {
      linha.push(motivosFalha.get(e.reason ?? "") ?? "motivo não reconhecido");
    }
    if (
      e.status === "completed" &&
      e.action === "resupply" &&
      ["supplies_bought", "supplies_bought_and_party_rejoined"].includes(e.reason ?? "")
    ) {
      linha.push("compra de suprimentos confirmada");
    }
    if (e.status === "cancelled" && e.reason === "worker_unavailable") {
      linha.push("worker indisponível");
    }
    // BotEngine::finishBrain limita xp_delta a ganhos e usa zero sem jogador.
    if (e.xp_delta != null) {
      linha.push(
        e.xp_delta < 0
          ? "XP inconclusivo (métrica negativa incompatível com o Canary)"
          : `ganho de XP registrado ${e.xp_delta}`,
      );
    }
    if (e.defeats_delta != null) linha.push(`inimigos derrotados ${e.defeats_delta}`);
    linhas.push(linha.join(" · "));
  }
  if (recentes.some((e) => e.xp_delta === 0)) {
    linhas.push(
      "O servidor também registra zero quando há perda de XP ou o jogador está ausente no encerramento. Para verificar o saldo, compare o XP antes e depois do episódio.",
    );
  }
  const falha = falhas.at(-1);
  if (falha?.reason === "route_unavailable" && falha.action === "hunt") {
    linhas.push(
      `Hipótese para a caça iniciada em ${iso(falha.started)}. Um trecho pode ter ficado inacessível. Confira no replay a última posição e o próximo ponto da rota.`,
    );
  } else if (falha?.reason === "return_route_unavailable") {
    linhas.push(
      `No replay de ${iso(falha.started)}, confira o andar, a posição de partida e o destino de retorno. O registro não identifica o obstáculo.`,
    );
  } else if (falha) {
    linhas.push(
      `Causa ainda incerta. Confira o replay da ação iniciada em ${iso(falha.started)} antes de atribuir a falha a uma causa.`,
    );
  }
  return linhas.join("\n");
}

export function exemploInvestigacao(): string {
  return analisarEpisodios(exemplo);
}
