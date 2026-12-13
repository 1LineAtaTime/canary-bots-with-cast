import { test } from "node:test";
import assert from "node:assert/strict";
import { comparar, explicarDigest, explicarArquivo } from "./agent/lib/progresso.ts";
import { consultar, lerArquivo } from "./agent/lib/casos.ts";

const instante = "2026-01-10T12:00:00Z";
const exemplo = {
  generated_at: instante, compose_project: "canary-bots-wsl", verdict: "RED",
  grizzle_live: { xp: 101, level: 2 }, grizzle_age_seconds: 2,
  grizzle_persisted: { id: 65001, experience: 100, level: 2 },
  findings: ["texto arbitrário do log"],
};

test("o recibo e a queda de 1 XP exigem pareceres diferentes", () => {
  for (const caso of ["entrega", "queda", "ausente", "salvo"]) {
    assert.match(consultar(caso), /^Simulação/);
  }
  assert.match(consultar("entrega"), /preservou.*500 XP a mais/);
  assert.match(consultar("queda"), /100\.999.*abaixo da referência/);
  assert.doesNotMatch(consultar("queda"), /preservou/);
  assert.doesNotMatch(consultar("ausente"), /preservou|coincidem/);
});

test("uma queda de nível não fica escondida atrás de mais XP", () => {
  const antes = { xp: 100, level: 2 };
  const banco = { xp: 110, level: 1 };
  assert.match(comparar({ antes, jogo: antes, banco }), /abaixo da referência/);
  assert.match(comparar({ jogo: banco, banco: antes }), /jogo ficou abaixo/);
});

test("o parecer local não substitui o veredito geral nem reproduz logs", () => {
  const texto = explicarDigest(exemplo);
  assert.match(texto, /2026-01-10T12:00:00Z.*RED/);
  assert.match(texto, /1 XP a mais/);
  assert.doesNotMatch(texto, /texto arbitrário|preservou/);
});

test("o exercício arquivo preserva a indicação de simulação no digest e no recibo", () => {
  for (const nome of ["anterior", "atual"]) {
    const arquivo = new URL(`./exemplos/operador-${nome}.json`, import.meta.url);
    assert.match(lerArquivo(arquivo), /^Simulação\nArquivo de /);
  }
  const recibo = {
    simulacao: true,
    revision: "a".repeat(40),
    deploy: {
      "live-before-window": { observed: [2, 100], result: { level: 2, xp: 99 } },
      "check-live-new": { observation: [2, 102], db: [2, 99] },
    },
  };
  assert.match(explicarArquivo(recibo), /^Simulação\nRecibo.*\n.*abaixo da referência/);
  assert.match(explicarArquivo({ ...recibo, simulacao: false }), /^Recibo/);
  assert.match(explicarArquivo({ ...exemplo, simulacao: "true" }), /^Inconclusivo/);
  assert.match(explicarArquivo(exemplo), /^Arquivo de/);
});

test("dados de outra implantação, personagem ou período não servem como evidência", () => {
  for (const alteracao of [
    { compose_project: "outro" },
    { grizzle_persisted: { ...exemplo.grizzle_persisted, id: 65002 } },
    { grizzle_live: { ...exemplo.grizzle_live, id: 65002 } },
    { grizzle_age_seconds: 61 }, { grizzle_age_seconds: -6 }, { grizzle_age_seconds: undefined },
    { grizzle_live: { ...exemplo.grizzle_live, xp: false } },
    { grizzle_persisted: null },
  ]) assert.match(explicarDigest({ ...exemplo, ...alteracao }), /Inconclusivo/);
});

test("não apresenta um exemplo antigo quando falta o arquivo solicitado", () => {
  assert.match(lerArquivo(undefined), /Inconclusivo.*Selecione/);
  assert.match(lerArquivo("arquivo-que-nao-existe.json"), /Inconclusivo.*ler o JSON/);
  assert.match(explicarArquivo({ ...exemplo, deploy: {} }), /Inconclusivo/);
});

test("o recibo é conferido antes, no salvamento final e depois da troca", () => {
  const caso = (xpSalvo, xpBanco) => explicarArquivo({
    revision: "a".repeat(40),
    deploy: {
      "live-before-window": { observed: [5, 1000], result: { level: 5, xp: xpSalvo } },
      "check-live-new": { observation: [5, 1050], db: [5, xpBanco] },
    },
  });
  assert.match(caso(1000, 1000), /50 XP a mais/);
  assert.match(caso(999, 1000), /parada ficou abaixo/);
  assert.match(caso(1001, 1000), /abaixo do salvamento final/);
});
