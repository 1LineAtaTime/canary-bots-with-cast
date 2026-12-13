import assert from "node:assert/strict";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { consultarFeed } from "../agent/lib/feed.ts";
import { agora } from "../agent/lib/agora.ts";
import digest from "../exemplos/operador-atual.json" with { type: "json" };
import trajetoria from "../exemplos/episodios.json" with { type: "json" };
import ci from "../exemplos/revisao.json" with { type: "json" };

function pasta(t) {
  const raiz = mkdtempSync(join(tmpdir(), "eve-feed-"));
  t.after(() => rmSync(raiz, { recursive: true, force: true }));
  const colocar = (nome, data, collected_at) =>
    writeFileSync(join(raiz, `${nome}.json`), JSON.stringify({ collected_at, data }));
  return { raiz, colocar };
}

test("produção recusa simulação, relógio divergente e reutilização de digest antigo", async (t) => {
  const { raiz, colocar } = pasta(t);
  const tempo = Date.parse(digest.generated_at) / 1000;
  const atual = { ...digest, simulacao: false };
  colocar("digest", digest, tempo);
  assert.match(consultarFeed(raiz, "operador", tempo), /Inconclusivo/);
  colocar("digest", atual, tempo);
  assert.match(consultarFeed(raiz, "operador", tempo + 57), /500 XP a mais/);
  const vencido = consultarFeed(raiz, "operador", tempo + 58);
  assert.match(vencido, /Grizzle · Inconclusivo/);
  assert.match(vencido, /bots ativos/);
  assert.doesNotMatch(vencido, /500 XP a mais/);
  const parcial = consultarFeed(raiz, "operador", tempo + 179);
  assert.match(parcial, /AMBER/);
  assert.match(parcial, /Censo v2 indisponível/);
  for (const agora of [tempo + 181, tempo - 6]) {
    assert.match(consultarFeed(raiz, "operador", agora), /Inconclusivo/);
  }
  colocar("digest", atual, tempo + 300);
  assert.match(consultarFeed(raiz, "operador", tempo + 300), /Inconclusivo/);
  let chamadas = 0;
  const fontes = { comando: () => chamadas++, trajetoria: () => chamadas++ };
  for (const papel of ["operador", "investigador", "revisor"]) {
    assert.match(await agora(papel, { EVE_FEED_DIR: raiz }, fontes), /Inconclusivo/);
  }
  assert.equal(chamadas, 0);
});

test("uma amostra velha do Brain não volta a ser atual ao ser copiada", (t) => {
  const { raiz, colocar } = pasta(t);
  const tempo = trajetoria.data.sampled_at;
  const dados = { ...trajetoria, simulacao: false };
  colocar("episodes", dados, tempo);
  assert.match(consultarFeed(raiz, "investigador", tempo), /rota indisponível/);
  colocar("episodes", dados, tempo + 181);
  assert.match(consultarFeed(raiz, "investigador", tempo + 181), /Inconclusivo/);
});

test("as duas CIs têm validade, origem e candidatas independentes", (t) => {
  const { raiz, colocar } = pasta(t);
  const tempo = Date.parse(ci.updatedAt) / 1000;
  const dados = { ci: { ...ci, simulacao: false }, revision: ci.headSha };
  colocar("canary", dados, tempo);
  colocar("otclient", dados, tempo);
  const texto = consultarFeed(raiz, "revisor", tempo + 300);
  assert.match(texto, /Canary quality.*sucesso/);
  assert.match(texto, /OTClient · Inconclusivo/);
  colocar("otclient", { ci: null, revision: "c".repeat(40) }, tempo + 1080);
  const parcial = consultarFeed(raiz, "revisor", tempo + 1081);
  assert.match(parcial, /Canary · Inconclusivo/);
  assert.match(parcial, /OTClient · main c{40}.*\nInconclusivo/);
  colocar("canary", { ...dados, revision: "b".repeat(40) }, tempo);
  assert.match(consultarFeed(raiz, "revisor", tempo), /outra revisão/);
});
