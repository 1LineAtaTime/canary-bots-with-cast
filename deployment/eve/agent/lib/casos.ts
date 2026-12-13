import { readFileSync } from "node:fs";
import { comparar, explicarArquivo } from "./progresso.ts";

// Referências sintéticas para os quatro cenários de progresso.
const antes = { xp: 101_000, level: 20 };
const jogo = { xp: 101_500, level: 20 };
export const casos = ["entrega", "queda", "ausente", "salvo", "arquivo"] as const;

export function lerArquivo(caminho: string | undefined) {
  if (!caminho) return "Inconclusivo. Selecione um JSON local em TIBIA_EVIDENCIA antes de iniciar.";
  try {
    return explicarArquivo(JSON.parse(readFileSync(caminho, "utf8").replace(/^\uFEFF/, "")));
  } catch {
    return "Inconclusivo. Não foi possível ler o JSON selecionado.";
  }
}

export function consultar(caso: typeof casos[number]) {
  if (caso === "arquivo") return lerArquivo(process.env.TIBIA_EVIDENCIA);
  const origem = caso === "entrega" ? "Simulação · recibo de entrega · revisão aaaaaaaaa" : "Simulação";
  const banco = {
    entrega: antes,
    queda: { ...antes, xp: antes.xp - 1 },
    ausente: null,
    salvo: jogo,
  }[caso];
  return `${origem}\n${comparar({ antes, jogo, banco })}`;
}
