import assert from "node:assert/strict";
import { test } from "node:test";
import { analisarEpisodios, exemploInvestigacao } from "../agent/lib/investigador.ts";
import exemplo from "../exemplos/episodios.json" with { type: "json" };

function amostra(...episodios) {
  return {
    data: {
      bot: "brain:65001",
      sampled_at: 1768042800,
      episodes: {
        total: episodios.length,
        truncated: false,
        recent: episodios.map((e, i) => ({
          bot: 65001,
          started: 1768042750 + i,
          action: "hunt",
          status: "failed",
          ...e,
        })),
      },
    },
  };
}

test("a simulação distingue falha na rota de uma caça que ainda não terminou", () => {
  const texto = exemploInvestigacao();
  assert.match(texto, /Simulação/);
  assert.match(texto, /Grizzle \(65001\)/);
  assert.match(texto, /concluídos 1 · falhas 1 · .*sem desfecho 1/);
  assert.match(
    texto,
    /reposição.*confirmada[\s\S]*caça.*rota indisponível[\s\S]*caça.*em andamento/,
  );
  assert.match(texto, /Hipótese.*replay/);
  assert.equal(texto, analisarEpisodios(exemplo));
});

test("meta, pontuação e texto de log não confirmam sucesso nem vazam para o parecer", () => {
  const entrada = amostra(
    { status: "proposed", terminal: true, candidate: "hunt:privado" },
    { status: "accepted", reason: "supplies_bought", action: "resupply" },
    { status: "running" },
    { status: "failed", reward: 0.9, reason: "texto privado", xp_delta: -25 },
    { status: "rejected" },
    { status: "cancelled" },
    { status: "expired" },
  );
  entrada.data.plan_history = [{ phase: "completed" }];
  const texto = analisarEpisodios(entrada);
  assert.match(texto, /concluídos 0 · falhas 1 · interrompidos ou rejeitados 3 · sem desfecho 3/);
  assert.match(texto, /XP inconclusivo.*métrica negativa/);
  assert.doesNotMatch(texto, /privado|confirmada|Hipótese|-25/);
});

test("zero após a morte pode ocultar uma perda ou um jogador ausente", () => {
  const texto = analisarEpisodios(amostra({ reason: "death", xp_delta: 0 }));
  assert.match(texto, /morte do personagem · ganho de XP registrado 0/);
  assert.match(texto, /zero.*perda de XP.*jogador está ausente/);
  assert.match(texto, /compare o XP antes e depois/);
  assert.doesNotMatch(texto, /variação|saldo inalterado|sem perda|perdeu XP/);
});

test("mostra o ganho informado sem transformar uma medição ausente em zero", () => {
  const texto = analisarEpisodios(
    amostra({ status: "completed", xp_delta: 85 }, { reason: "party_death", xp_delta: null }),
  );
  assert.match(texto, /ganho de XP registrado 85/);
  assert.match(texto, /morte no grupo/);
  assert.doesNotMatch(texto, /variação|registrado 0|registra zero/);
});

test("separa prazo esgotado e roteiro removido mesmo fora da cronologia curta", () => {
  const texto = analisarEpisodios(
    amostra(
      { reason: "objective_timeout" },
      { reason: "hunt_removed" },
      { reason: "objective_timeout" },
      ...Array.from({ length: 6 }, () => ({ status: "completed" })),
    ),
  );
  assert.match(texto, /2 × caça com prazo do objetivo esgotado/);
  assert.match(texto, /1 × caça com roteiro de caça removido/);
  assert.doesNotMatch(texto, /motivo não reconhecido|sem motivo reconhecido/);
});

test("ausência de motivo e códigos desconhecidos não indicam uma causa comum", () => {
  const texto = analisarEpisodios(
    amostra(
      { reason: "privado_1" },
      { reason: "privado_2" },
      { reason: "privado_1" },
      { reason: null },
      { reason: "floor_route_unavailable" },
    ),
  );
  assert.match(texto, /Falhas sem motivo reconhecido · 4.*cada uma em separado/);
  assert.match(texto, /1 × caça com rota entre andares indisponível/);
  assert.doesNotMatch(texto, /privado|[234] ×|Hipótese/);
});

test("recusa episódios sem evidência, fora da janela, contraditórios ou de outro bot", () => {
  for (const valor of [
    null,
    {},
    amostra(),
    amostra({ status: "qualquer" }),
    amostra({ bot: 65002 }),
    amostra({ started: 1768042801 }),
    amostra({ started: 1768042800 - 86401 }),
    amostra({ status: "completed", terminal: false }),
    amostra({ status: "accepted", terminal: true }),
    amostra({ started: 1768042751 }, {}),
    amostra({ xp_delta: true }),
  ]) {
    assert.match(analisarEpisodios(valor), /^Inconclusivo/);
  }
  const outro = amostra({ bot: 65002 });
  outro.data.bot = "brain:65002";
  assert.match(analisarEpisodios(outro), /^Inconclusivo/);
  assert.match(analisarEpisodios(outro, 65002), /Bot 65002/);
});

test("separa detalhes de agregados e mostra no máximo seis ações", () => {
  const entrada = amostra(...Array.from({ length: 40 }, () => ({ status: "completed" })));
  entrada.data.episodes.total = 99;
  const texto = analisarEpisodios(entrada);
  assert.match(texto, /Histórico parcial.*99/);
  assert.match(texto, /concluídos 40/);
  assert.equal(texto.match(/· caça ·/g).length, 6);
  entrada.data.episodes.total = 39;
  assert.match(analisarEpisodios(entrada), /^Inconclusivo/);
  entrada.data.episodes.total = 40;
  entrada.data.episodes.truncated = true;
  assert.match(analisarEpisodios(entrada), /Histórico parcial/);
});

test("agrupa recuos sem rota fora das seis últimas ações e separa rejeições de falhas", () => {
  const dados = amostra(
    { action: "retreat", reason: "return_route_unavailable" },
    { action: "retreat", reason: "return_route_unavailable" },
    { action: "target", status: "rejected", reason: "candidate_no_longer_eligible" },
    ...Array.from({ length: 6 }, () => ({ action: "target", status: "completed" })),
  );
  const texto = analisarEpisodios(dados);
  assert.match(texto, /2 × recuo com rota de volta indisponível/);
  assert.match(texto, /perda de elegibilidade da opção · 1/);
  assert.match(texto, /não identifica o obstáculo/);
});
