import assert from "node:assert/strict";
import { test } from "node:test";
import { analisarRevisao, exemploRevisao } from "../agent/lib/revisor.ts";
import ci from "../exemplos/revisao.json" with { type: "json" };

const candidata = "a".repeat(40);
const sucesso = { status: "completed", conclusion: "success" };
const job = (name, step) => ({ name, ...sucesso, steps: [{ name: step, ...sucesso }] });

test("a simulação rejeita uma CI verde que pertence a outra revisão", () => {
  assert.match(exemploRevisao(), /Simulação.*Canary quality.*outra revisão/s);
  const quaseIgual = `${candidata.slice(0, -1)}b`;
  assert.match(analisarRevisao(ci, quaseIgual), /outra revisão/);
  assert.match(analisarRevisao(ci, candidata.slice(0, 10)), /SHA completo/);
  assert.match(
    analisarRevisao({ ...ci, headSha: candidata.slice(0, 10) }, candidata),
    /Inconclusivo/,
  );
});

test("distingue sucesso das etapas de quantidade de testes executados e aprovação humana", () => {
  const texto = analisarRevisao(ci, candidata.toUpperCase());
  assert.match(texto, /2026-01-02T13:00:00Z/);
  assert.match(texto, /Canary quality.*conferidas com sucesso/);
  assert.match(texto, /não informa a quantidade de casos/);
  assert.match(texto, /decisão.*humana/);
});

test("uma execução incompleta ou sem testes não serve como confirmação", () => {
  for (const [campo, motivo] of [
    [{ jobs: [] }, /Não há jobs/],
    [{ jobs: ci.jobs.slice(0, -1) }, /Canary quality ausente/],
    [{ jobs: [...ci.jobs, ci.jobs.at(-1)] }, /Canary quality duplicado/],
    [{ status: "in_progress", conclusion: null }, /CI pendente/],
    [{ conclusion: "failure" }, /CI falhou/],
    [{ conclusion: "cancelled" }, /sem sucesso confirmado/],
  ]) {
    const parecer = analisarRevisao({ ...ci, ...campo }, candidata);
    assert.match(parecer, motivo);
    assert.doesNotMatch(parecer, /conferidas com sucesso/);
  }
});

test("confere integração e migração do WSL separadamente mesmo com a CI verde", () => {
  for (const nome of [
    "Integration with disposable MariaDB",
    "Verify WSL migrations and recovery on a fresh MariaDB",
  ]) {
    const alterada = structuredClone(ci);
    const nativo = alterada.jobs.find((j) => j.name.startsWith("C++ build"));
    const etapa = nativo.steps.find((e) => e.name === nome);
    etapa.conclusion = "skipped";
    assert.ok(analisarRevisao(alterada, candidata).includes(`${nome} sem execução`));
    etapa.conclusion = "failure";
    assert.ok(analisarRevisao(alterada, candidata).includes(`${nome} falhou`));
    nativo.steps = nativo.steps.filter((e) => e !== etapa);
    const parecer = analisarRevisao(alterada, candidata);
    assert.ok(parecer.includes(`${nome} ausente`));
    assert.doesNotMatch(parecer, /conferidas com sucesso/);
    nativo.status = "queued";
    nativo.conclusion = "";
    assert.match(analisarRevisao(alterada, candidata), /C\+\+ build.*pendente/);
  }
});

test("se a CI e o job Python falham, separa a falha do Brain das três etapas puladas", () => {
  const tentativa = structuredClone(ci);
  tentativa.conclusion = "failure";
  const python = tentativa.jobs[1];
  python.conclusion = "failure";
  for (const etapa of python.steps) {
    etapa.conclusion = etapa.name === "Brain test suite" ? "failure" : "skipped";
  }
  python.steps.push({ name: "TEXTO_ARBITRARIO", status: "completed", conclusion: "failure" });
  const texto = analisarRevisao(tentativa, candidata);
  assert.match(texto, /CI falhou/);
  assert.match(texto, /Python \(brain \+ fixtures, ruff, mypy\) falhou/);
  assert.match(texto, /Brain test suite falhou/);
  assert.match(texto, /Offline release and camera tests sem execução/);
  assert.match(texto, /Fixture test suite \(offline\) sem execução/);
  assert.match(texto, /Verify market arithmetic and negative controls sem execução/);
  assert.doesNotMatch(texto, /TEXTO_ARBITRARIO|ausente|conferidas com sucesso/);
});

test("uma CI parcial mostra o andamento recebido sem declarar etapas ausentes", () => {
  const tentativa = structuredClone(ci);
  tentativa.status = "in_progress";
  tentativa.conclusion = null;
  const python = tentativa.jobs[1];
  python.status = "in_progress";
  python.conclusion = null;
  python.steps = python.steps.slice(0, 2);
  python.steps[1].status = "in_progress";
  python.steps[1].conclusion = "";
  const texto = analisarRevisao(tentativa, candidata);
  assert.match(texto, /Brain test suite passou/);
  assert.match(texto, /Offline release and camera tests pendente/);
  assert.doesNotMatch(texto, /ausente|Fixture test suite|Verify market arithmetic/);
  for (const steps of [undefined, null, []]) {
    python.steps = steps;
    const parcial = analisarRevisao(tentativa, candidata);
    assert.match(parcial, /Python .* pendente/);
    assert.doesNotMatch(parcial, /ausente|Brain test suite|sem execução/);
  }
});

test("o OTClient pode pular testes conforme o escopo, sem provar que eles passaram", () => {
  const cliente = {
    ...ci,
    url: "https://github.com/dandpb/tibia-otclient/actions/runs/2",
    jobs: [
      job("Detect Build Scope", "Checkout repository"),
      job("OTClient quality", "Verify jobs selected for this revision"),
      job("Fast Checks / run-checks", "Validate required check decisions"),
      job(
        "Lua Syntax and Behavior / Lua syntax and behavior",
        "Compile scripts and verify spectator policy and Wheel points",
      ),
    ],
  };
  assert.match(analisarRevisao(cliente, candidata), /Confira o escopo/);
  cliente.jobs.push(job("Build - Linux / Compile (linux-debug)", "Run CTest"));
  assert.match(analisarRevisao(cliente, candidata), /OTClient quality.*conferidas com sucesso/);
  cliente.jobs[4].conclusion = "skipped";
  assert.match(analisarRevisao(cliente, candidata), /Sem evidência do CTest/);
  cliente.jobs[4].conclusion = "failure";
  cliente.jobs[4].steps[0].conclusion = "skipped";
  assert.match(analisarRevisao(cliente, candidata), /Run CTest \(Linux Debug\) sem execução/);
  cliente.jobs[4].steps[0].conclusion = "failure";
  assert.match(analisarRevisao(cliente, candidata), /Run CTest \(Linux Debug\) falhou/);
  cliente.jobs[4].conclusion = "success";
  cliente.jobs[4].steps.push({ name: "Run CTest", ...sucesso, conclusion: "failure" });
  assert.match(analisarRevisao(cliente, candidata), /Sem evidência do CTest/);
  cliente.jobs[3].conclusion = "skipped";
  assert.match(analisarRevisao(cliente, candidata), /Lua Syntax and Behavior sem execução/);
});

test("rejeita a fonte incorreta e omite dados arbitrários recebidos", () => {
  for (const dados of [
    null,
    { ...ci, workflowName: "Outro workflow" },
    { ...ci, url: ci.url.replace("dandpb", "outro") },
    { ...ci, updatedAt: "ontem" },
  ])
    assert.match(analisarRevisao(dados, candidata), /Inconclusivo/);
  const estranho = { name: "TEXTO_ARBITRARIO", status: "completed", conclusion: "failure" };
  const texto = analisarRevisao({ ...ci, jobs: [...ci.jobs, estranho] }, candidata);
  assert.match(texto, /sem sucesso/);
  assert.doesNotMatch(texto, /TEXTO_ARBITRARIO|conferidas com sucesso/);
});

test("distingue cancelamento de uma falha de asserção", () => {
  const cancelado = {
    name: "Build - macOS / identificador",
    status: "completed",
    conclusion: "cancelled",
  };
  const texto = analisarRevisao({ ...ci, jobs: [...ci.jobs, cancelado] }, candidata);
  assert.match(texto, /macOS cancelado/);
  assert.doesNotMatch(texto, /identificador|conferidas com sucesso/);
});

test("identifica as plataformas com falhas e pendências sem copiar o nome livre da matriz", () => {
  const dados = {
    ...ci,
    url: "https://github.com/dandpb/tibia-otclient/actions/runs/2",
    jobs: [
      { name: "Build - Windows / LIVRE", status: "completed", conclusion: "failure" },
      { name: "Build - Windows / LIVRE2", status: "completed", conclusion: "failure" },
      { name: "Build - Android APK", status: "queued", conclusion: null },
      { name: "Build - macOS / LIVRE", status: "completed", conclusion: "cancelled" },
      { name: "Build - Browser / LIVRE", status: "in_progress", conclusion: "" },
      { name: "Build - Docker / LIVRE", status: "completed", conclusion: "skipped" },
      { name: "Build - Linux / Compile (linux-debug)", status: "completed", conclusion: "failure" },
      { name: "Build - Linux / Compile (linux-release)", status: "queued", conclusion: null },
    ],
  };
  const texto = analisarRevisao(dados, candidata);
  assert.equal(texto.match(/Build de Windows falhou/g)?.length, 1);
  assert.match(texto, /Build de Android APK pendente/);
  assert.match(texto, /Build de macOS cancelado/);
  assert.match(texto, /Build de Browser pendente/);
  assert.match(texto, /Build de Linux falhou/);
  assert.match(texto, /Build de Linux pendente/);
  assert.doesNotMatch(texto, /LIVRE|Build de Docker/);
});
