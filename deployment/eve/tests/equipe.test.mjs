import assert from "node:assert/strict";
import { resolve } from "node:path";
import { test } from "node:test";
import { especialistas, parecer } from "../agent/lib/consultas.ts";
import { relatorio } from "../agent/lib/relatorio.ts";

const env = {
  TIBIA_DIGEST: resolve("exemplos/operador-atual.json"),
  TIBIA_ANTERIOR: resolve("exemplos/operador-anterior.json"),
  TIBIA_EPISODIOS: resolve("exemplos/episodios.json"),
  TIBIA_CI: resolve("exemplos/revisao.json"),
  TIBIA_REVISAO: "b".repeat(40),
};

test("a equipe separa simulações de evidências mesmo com uma CI inconclusiva", () => {
  const simulado = { papel: "operador", texto: parecer("operador", "arquivo", env) };
  const real = { papel: "revisor", texto: "https://github.com/\nInconclusivo. Faltam etapas." };
  const semDados = { papel: "investigador", texto: "Inconclusivo. Faltam episódios." };
  assert.match(relatorio("arquivo", [real, simulado, semDados]), /^Inconclusivo\. Separe/);
  assert.match(relatorio("arquivo", [simulado, semDados]), /Simulação/);
  assert.match(relatorio("arquivo", [semDados, real]), /https:/);
});

test("as três ferramentas aceitam exemplos em arquivo e sinalizam a simulação", () => {
  for (const papel of especialistas) {
    const exemplo = parecer(papel, "exemplo", {});
    assert.match(exemplo, /^Simulação/);
    assert.equal(parecer(papel, "arquivo", env), exemplo);
    assert.match(parecer(papel, "arquivo", {}), /^Inconclusivo/);
  }
});

test("o SHA esperado e o bot vêm do operador, sem misturar os arquivos", () => {
  const outro = { ...env, TIBIA_REVISAO: "a".repeat(40), TIBIA_BOT: "65002" };
  assert.match(parecer("revisor", "arquivo", outro), /conferidas com sucesso/);
  assert.match(parecer("investigador", "arquivo", outro), /^Inconclusivo/);
  assert.match(
    parecer("investigador", "arquivo", { ...env, TIBIA_BOT: "65001.0" }),
    /identificador/,
  );
  assert.match(parecer("operador", "arquivo", outro), /\+1\.500 XP/);
});

test("o erro de leitura fica no especialista sem expor o caminho ou reutilizar uma amostra", () => {
  const falha = { ...env, TIBIA_CI: "arquivo-privado-inexistente.json" };
  const texto = parecer("revisor", "arquivo", falha);
  assert.match(texto, /^Inconclusivo/);
  assert.doesNotMatch(texto, /privado|Simulação/);
  assert.match(parecer("investigador", "arquivo", falha), /rota indisponível/);
});

test("a leitura anterior opcional não oculta o veredito atual", () => {
  for (const caminho of ["anterior-privado-ausente.json", "README.md"]) {
    const texto = parecer("operador", "arquivo", { ...env, TIBIA_ANTERIOR: caminho });
    assert.match(texto, /^Simulação · Operador/);
    assert.match(texto, /AMBER/);
    assert.match(texto, /500 XP a mais/);
    assert.match(texto, /Comparação inconclusiva.*anterior/);
    assert.doesNotMatch(texto, /Variações|privado|README|\+1\.500 XP/);
  }
  const atual = parecer("operador", "arquivo", { TIBIA_DIGEST: env.TIBIA_DIGEST });
  assert.doesNotMatch(atual, /Comparação inconclusiva|Variações/);
  assert.match(
    parecer("operador", "arquivo", { ...env, TIBIA_DIGEST: "README.md" }),
    /^Inconclusivo/,
  );
});
