import test from "node:test";
import assert from "node:assert/strict";
import { agora } from "../agent/lib/agora.ts";
import ci from "../exemplos/revisao.json" with { type: "json" };
import digest from "../exemplos/operador-atual.json" with { type: "json" };
import episodios from "../exemplos/episodios.json" with { type: "json" };

const falha = async () => {
  throw Error("detalhe privado");
};

test("coleta só o digest JSON e lê a trajetória do personagem selecionado", async () => {
  const chamadas = [];
  const fontes = {
    async comando(programa, args) {
      chamadas.push([programa, ...args]);
      return JSON.stringify(digest);
    },
    async trajetoria(bot) {
      chamadas.push(bot);
      return episodios;
    },
  };
  assert.match(await agora("operador", {}, fontes), /102 online/);
  assert.match(await agora("investigador", {}, fontes), /rota indisponível/);
  assert.match(await agora("investigador", { TIBIA_BOT: "x" }, fontes), /Inconclusivo/);
  assert.equal(chamadas.length, 2);
  assert.match(chamadas[0].join(" "), /ops-digest.py --window 45m --json$/);
  assert.doesNotMatch(chamadas[0].join(" "), /--out|monitor-bot|--since/);
  assert.equal(chamadas[1], 65001);
});

test("CI da main exige revisão obtida em separado e a mesma execução", async () => {
  const chamadas = [];
  const fontes = {
    async comando(programa, args) {
      chamadas.push([programa, ...args]);
      if (args[0] === "api") return "b".repeat(40);
      if (args[1] === "list") return "1";
      return JSON.stringify(ci);
    },
    trajetoria: falha,
  };
  assert.match(await agora("revisor", {}, fontes), /outra revisão/);
  assert.equal(chamadas.length, 3);
  assert.match(chamadas[0].join(" "), /gh api .*commits\/main/);
  assert.match(chamadas[1].join(" "), /--commit b{40}/);
  assert.match(chamadas[2].join(" "), /run view 1/);
  assert.match(await agora("revisor", { TIBIA_REPO: "dandpb/tibia-otclient" }, fontes), /diverge/);
  assert.match(await agora("revisor", { TIBIA_REPO: "outro" }, fontes), /Inconclusivo/);
  assert.equal(chamadas.length, 6);
});

test("indisponibilidade não reaproveita um exemplo nem expõe o erro interno", async () => {
  for (const papel of ["operador", "revisor", "investigador"]) {
    const texto = await agora(papel, {}, { comando: falha, trajetoria: falha });
    assert.match(texto, /^Inconclusivo/);
    assert.doesNotMatch(texto, /privado|Simulação/);
  }
});
