import { readFileSync } from "node:fs";
import { analisarOperacao, exemploOperacao } from "./operador.ts";
import { analisarEpisodios, exemploInvestigacao } from "./investigador.ts";
import { analisarRevisao, exemploRevisao } from "./revisor.ts";
import { agora } from "./agora.ts";

export const especialistas = ["operador", "investigador", "revisor"] as const;
export type Especialista = (typeof especialistas)[number];
export const fontes = ["exemplo", "arquivo", "agora"] as const;
export type Fonte = (typeof fontes)[number];

function json(caminho: string): unknown {
  return JSON.parse(readFileSync(caminho, "utf8").replace(/^\uFEFF/, ""));
}

// O modelo só escolhe o papel e o modo. O operador controla as entradas do processo.
export function parecer(
  papel: Especialista,
  fonte: Exclude<Fonte, "agora">,
  env: NodeJS.ProcessEnv = process.env,
): string {
  if (fonte === "exemplo") {
    return {
      operador: exemploOperacao,
      investigador: exemploInvestigacao,
      revisor: exemploRevisao,
    }[papel]();
  }
  try {
    switch (papel) {
      case "operador": {
        if (!env.TIBIA_DIGEST) return "Inconclusivo. Falta TIBIA_DIGEST.";
        const atual = json(env.TIBIA_DIGEST);
        if (!env.TIBIA_ANTERIOR) return analisarOperacao(atual);
        let anterior: unknown;
        try {
          anterior = json(env.TIBIA_ANTERIOR);
        } catch {
          // Um arquivo anterior ilegível invalida somente a comparação.
          anterior = null;
        }
        return analisarOperacao(atual, anterior);
      }
      case "investigador": {
        if (!env.TIBIA_EPISODIOS) return "Inconclusivo. Falta TIBIA_EPISODIOS.";
        const id = env.TIBIA_BOT ?? "65001";
        if (!/^[1-9]\d{0,9}$/.test(id) || Number(id) > 4294967295) {
          return "Inconclusivo. Confira o identificador em TIBIA_BOT.";
        }
        return analisarEpisodios(json(env.TIBIA_EPISODIOS), Number(id));
      }
      case "revisor": {
        if (!env.TIBIA_CI || !env.TIBIA_REVISAO) {
          return "Inconclusivo. Informe TIBIA_CI e TIBIA_REVISAO de fontes independentes.";
        }
        return analisarRevisao(json(env.TIBIA_CI), env.TIBIA_REVISAO);
      }
    }
  } catch {
    return "Inconclusivo. Confira a leitura e o formato dos arquivos selecionados.";
  }
}

export function consultarEquipe(papel: Especialista, fonte: Fonte) {
  return fonte === "agora" ? agora(papel) : parecer(papel, fonte);
}
