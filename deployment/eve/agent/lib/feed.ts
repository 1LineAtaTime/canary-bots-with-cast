import { readFileSync } from "node:fs";
import { join } from "node:path";
import { z } from "zod";
import { analisarEpisodios } from "./investigador.ts";
import { analisarOperacao } from "./operador.ts";
import { analisarRevisao } from "./revisor.ts";

const registro = z.object({
  collected_at: z.number().positive(),
  data: z.looseObject({ simulacao: z.literal(false).optional() }),
});
const execucao = z.object({
  revision: z.string().regex(/^[a-f0-9]{40}$/),
  ci: z.looseObject({ url: z.string(), simulacao: z.literal(false).optional() }).nullable(),
});

function conferirTempo(instante: number, agora: number, maximo: number) {
  if (!Number.isFinite(instante) || instante > agora + 5 || instante < agora - maximo) {
    throw Error("Leitura vencida ou sem horário válido.");
  }
}

function relatorio(
  raiz: string,
  nome: "digest" | "episodes" | "canary" | "otclient",
  agora: number,
) {
  const origem = { digest: "Operação", episodes: "Brain", canary: "Canary", otclient: "OTClient" }[
    nome
  ];
  try {
    const json = JSON.parse(readFileSync(join(raiz, `${nome}.json`), "utf8"));
    const { collected_at, data } = registro.parse(json);
    const revisao = nome === "canary" || nome === "otclient";
    conferirTempo(collected_at, agora, revisao ? 1080 : 180);
    if (nome === "digest") {
      const hora = z.iso.datetime({ offset: true }).parse(data.generated_at);
      conferirTempo(Date.parse(hora) / 1000, agora, 180);
      return analisarOperacao(data, undefined, agora);
    }
    if (nome === "episodes") {
      const fonte = z.object({ data: z.object({ sampled_at: z.number() }) }).parse(data);
      conferirTempo(fonte.data.sampled_at, agora, 180);
      return analisarEpisodios(data, 65001);
    }
    const { revision, ci } = execucao.parse(data);
    const cabecalho = `${origem} · main ${revision} · consulta em ${new Date(collected_at * 1000).toISOString()}`;
    if (!ci) return `${cabecalho}\nInconclusivo. Nenhuma CI de push encontrada para essa revisão.`;
    const repo = nome === "canary" ? "canary-bots-with-cast" : "tibia-otclient";
    if (!ci.url.startsWith(`https://github.com/dandpb/${repo}/actions/runs/`))
      throw Error("origem");
    return `${cabecalho}\n${analisarRevisao(ci, revision)}`;
  } catch {
    return `${origem} · Inconclusivo. Fonte indisponível, vencida ou inconsistente. Confira o coletor do Eve.`;
  }
}

export function consultarFeed(
  raiz: string,
  papel: "operador" | "investigador" | "revisor",
  agora = Date.now() / 1000,
) {
  if (papel === "operador") return relatorio(raiz, "digest", agora);
  if (papel === "investigador") return relatorio(raiz, "episodes", agora);
  return [relatorio(raiz, "canary", agora), relatorio(raiz, "otclient", agora)].join("\n\n");
}
