import { z } from "zod";
import exemplo from "../../exemplos/revisao.json" with { type: "json" };

// gh run view ID --json headSha,workflowName,status,conclusion,url,updatedAt,jobs
const sha = z
  .string()
  .regex(/^[a-fA-F0-9]{40}$/)
  .transform((s) => s.toLowerCase());
const resultado = z.object({
  status: z.enum(["completed", "in_progress", "queued", "pending", "requested", "waiting"]),
  conclusion: z.string().nullable(),
});
const etapa = resultado.extend({ name: z.string().min(1) });
const execucao = resultado.extend({
  simulacao: z.boolean().optional(),
  headSha: sha,
  workflowName: z.literal("CI"),
  url: z
    .string()
    .regex(
      /^https:\/\/github\.com\/dandpb\/(canary-bots-with-cast|tibia-otclient)\/actions\/runs\/[1-9]\d*$/,
    ),
  updatedAt: z.iso.datetime({ offset: true }),
  jobs: z.array(etapa.extend({ steps: z.array(etapa).nullish() })),
});

// Os nomes vêm dos workflows ci.yml e dos workflows reutilizáveis do cliente.
const canary = [
  ["Canary quality", "Require all test jobs for this revision"],
  ["Lua standalone (Lua 5.1 + LuaJIT)", "Run standalone regression tests"],
  [
    "Python (brain + fixtures, ruff, mypy)",
    "Brain test suite",
    "Offline release and camera tests",
    "Fixture test suite (offline)",
    "Verify market arithmetic and negative controls",
  ],
  [
    "C++ build + unit tests (Linux x64, GCC 13)",
    "Unit, property, protocol and invariant checks",
    "Integration with disposable MariaDB",
    "Verify WSL migrations and recovery on a fresh MariaDB",
  ],
];
const cliente = [
  ["OTClient quality", "Verify jobs selected for this revision"],
  ["Detect Build Scope", "Checkout repository"],
  ["Fast Checks", "Validate required check decisions"],
  ["Lua Syntax and Behavior", "Compile scripts and verify spectator policy and Wheel points"],
];
const linuxDebug = "Build - Linux / Compile (linux-debug)";

function problema(item: z.infer<typeof resultado>) {
  if (item.status !== "completed") return "pendente";
  if (item.conclusion === "skipped") return "sem execução";
  if (item.conclusion === "failure") return "falhou";
  if (item.conclusion !== "success") return "sem sucesso confirmado";
}

export function analisarRevisao(dados: unknown, revisao: string): string {
  const esperado = sha.safeParse(revisao);
  if (!esperado.success)
    return "Inconclusivo. Informe o SHA completo da candidata com 40 dígitos hexadecimais.";
  const leitura = execucao.safeParse(dados);
  if (!leitura.success)
    return "Inconclusivo. Confira o JSON da CI do Canary ou do OTClient e inclua os jobs.";
  const ci = leitura.data;
  const servidor = ci.url.includes("/canary-bots-with-cast/");
  const requisitos = servidor ? canary : cliente;
  const origem = ci.simulacao ? `Simulação · CI do ${servidor ? "Canary" : "OTClient"}` : ci.url;
  const fonte = `${origem} · ${ci.updatedAt}\nSHA da CI ${ci.headSha}.`;
  if (ci.headSha !== esperado.data) {
    return `${fonte}\nO arquivo de ${requisitos[0][0]} é de outra revisão. Busque a CI da candidata ${esperado.data}.`;
  }
  if (!ci.jobs.length) return `${fonte}\nInconclusivo. Não há jobs para conferir.`;

  const lacunas = [];
  const estado = problema(ci);
  if (estado) lacunas.push(`CI ${estado}.`);
  for (const [nome, ...etapas] of requisitos) {
    const reutilizavel = nome === "Fast Checks" || nome === "Lua Syntax and Behavior";
    const jobs = ci.jobs.filter(
      (j) => j.name === nome || (reutilizavel && j.name.startsWith(`${nome} / `)),
    );
    if (jobs.length !== 1) {
      lacunas.push(`${nome} ${jobs.length ? "duplicado" : "ausente"}.`);
      continue;
    }
    const job = jobs[0];
    const erro = problema(job);
    if (erro) lacunas.push(`${nome} ${erro}.`);
    if (!job.steps) {
      if (!erro) lacunas.push(`${nome} sem detalhes das etapas.`);
      continue;
    }
    for (const etapa of etapas) {
      const itens = job.steps.filter((s) => s.name === etapa);
      // O GitHub pode fornecer só parte das etapas quando o job não terminou com sucesso.
      if (!itens.length && erro) continue;
      const falha =
        itens.length === 1 ? problema(itens[0]) : itens.length ? "duplicada" : "ausente";
      if (falha) lacunas.push(`${etapa} ${falha}.`);
      else if (erro) lacunas.push(`${etapa} passou.`);
    }
  }

  // A CI do OTClient seleciona os builds pelas mudanças. Um job pulado não comprova testes.
  if (!servidor) {
    const debug = ci.jobs.filter((j) => j.name === linuxDebug);
    const testes = debug[0]?.steps?.filter((s) => s.name === "Run CTest") ?? [];
    if (debug.length !== 1 || testes.length !== 1 || problema(debug[0]) === "sem execução") {
      lacunas.push("Sem evidência do CTest Linux Debug. Confira o escopo selecionado.");
    } else {
      const falha = problema(testes[0]);
      if (falha) lacunas.push(`Run CTest (Linux Debug) ${falha}.`);
      else if (problema(debug[0])) lacunas.push("Run CTest (Linux Debug) passou.");
    }
  }

  const plataformas = ["Linux", "Windows", "macOS", "Android APK", "Docker", "Browser"];
  const avisos = new Set<string>();
  let problemas = 0;
  for (const job of ci.jobs) {
    const erro = problema(job);
    if (!erro || erro === "sem execução") continue;
    problemas++;
    const plataforma = plataformas.find(
      (p) => job.name === `Build - ${p}` || job.name.startsWith(`Build - ${p} / `),
    );
    if (!plataforma) continue;
    const cancelado = job.status === "completed" && job.conclusion === "cancelled";
    const detalhe = cancelado ? "cancelado. Confira o motivo no GitHub" : erro;
    avisos.add(`Build de ${plataforma} ${detalhe}.`);
  }
  lacunas.push(...avisos);
  if (problemas) lacunas.push(`Jobs pendentes ou sem sucesso na CI inteira — ${problemas}.`);
  const resumo = lacunas.length
    ? lacunas.join(" ")
    : `${requisitos[0][0]} e etapas de teste conferidas com sucesso.`;
  return `${fonte}\n${resumo}\nEste JSON não informa a quantidade de casos. Confira as contagens nos relatórios de teste. A decisão de integrar ou publicar continua humana.`;
}

export function exemploRevisao(): string {
  return analisarRevisao(exemplo, "b".repeat(40));
}
