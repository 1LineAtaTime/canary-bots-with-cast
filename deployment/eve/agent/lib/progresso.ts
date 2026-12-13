import { z } from "zod";

const progresso = z.object({ xp: z.int().nonnegative(), level: z.int().positive() });
const leitura = z.object({
  jogo: progresso,
  banco: progresso,
  antes: progresso.optional(),
});

const numero = (n: number) => n.toLocaleString("pt-BR");
const inconclusivo = "Inconclusivo. Confira a identidade, a data, o nível e o XP nas duas fontes.";

export function comparar(valor: unknown): string {
  const dados = leitura.safeParse(valor);
  if (!dados.success) return inconclusivo;
  const { jogo, banco, antes } = dados.data;
  const resumo = [
    `Grizzle (65001) · jogo ${numero(jogo.xp)} XP, nível ${jogo.level} · banco ${numero(banco.xp)} XP, nível ${banco.level}.`,
  ];
  if (antes) {
    resumo.push(`Antes da parada havia ${numero(antes.xp)} XP no nível ${antes.level}.`);
    if (banco.xp < antes.xp || banco.level < antes.level) {
      return [...resumo, "O banco ficou abaixo da referência. Investigue o salvamento final."].join(" ");
    }
    resumo.push("O banco preservou a referência anterior.");
  }
  if (jogo.xp < banco.xp || jogo.level < banco.level) {
    resumo.push("O jogo ficou abaixo do banco em XP ou nível. Verifique a ordem das amostras e os eventos do personagem.");
  } else if (jogo.xp > banco.xp || jogo.level > banco.level) {
    const niveis = jogo.level - banco.level;
    const diferenca = jogo.xp > banco.xp
      ? `${numero(jogo.xp - banco.xp)} XP`
      : niveis === 1 ? "1 nível" : `${niveis} níveis`;
    resumo.push(`O jogo mostra ${diferenca} a mais que o banco. Confira o próximo salvamento para confirmar a gravação.`);
  } else {
    resumo.push("XP e nível coincidem nesta leitura.");
  }
  return resumo.join(" ");
}

// Projeção dos campos de ops-digest.py. Nenhum texto livre de logs entra no parecer.
export const digest = z.object({
  simulacao: z.boolean().optional(),
  compose_project: z.literal("canary-bots-wsl"),
  generated_at: z.iso.datetime({ offset: true }),
  verdict: z.enum(["GREEN", "AMBER", "RED"]),
  grizzle_live: progresso.extend({
    id: z.literal(65001).optional(),
    last_observation: z.number().positive().optional().catch(undefined),
  }),
  // O próprio coletor calcula a idade no fim da coleta e omite o campo se a leitura venceu.
  grizzle_age_seconds: z.int().min(-5).max(60),
  grizzle_persisted: z.object({
    id: z.literal(65001), experience: z.int().nonnegative(), level: z.int().positive(),
  }),
});

export function explicarDigest(arquivo: unknown, rotuloSimulacao = "Simulação"): string {
  const dados = digest.safeParse(arquivo);
  if (!dados.success) return inconclusivo;
  const { generated_at, verdict, grizzle_live, grizzle_persisted } = dados.data;
  const origem = dados.data.simulacao ? `${rotuloSimulacao}\n` : "";
  const titulo = `${origem}Arquivo de ${generated_at} · estado geral registrado ${verdict}.\n`;
  return titulo + comparar({
    jogo: grizzle_live,
    banco: { xp: grizzle_persisted.experience, level: grizzle_persisted.level },
  });
}

// Formato do operator-receipt.json. As tuplas guardam [nível, XP].
const par = z.tuple([z.int().positive(), z.int().nonnegative()])
  .transform(([level, xp]) => ({ level, xp }));
const recibo = z.object({
  simulacao: z.boolean().optional(),
  revision: z.string().regex(/^[0-9a-f]{40}$/),
  deploy: z.object({
    "live-before-window": z.object({ observed: par, result: progresso }),
    "check-live-new": z.object({ observation: par, db: par }),
  }),
});

export function explicarArquivo(arquivo: unknown): string {
  const dados = recibo.safeParse(arquivo);
  if (!dados.success) {
    if (arquivo && typeof arquivo === "object" && "deploy" in arquivo) return inconclusivo;
    return explicarDigest(arquivo);
  }
  const { revision, deploy } = dados.data;
  const { observed: antes, result: salvo } = deploy["live-before-window"];
  const { observation: jogo, db: banco } = deploy["check-live-new"];
  const origem = dados.data.simulacao ? "Simulação\n" : "";
  const titulo = `${origem}Recibo de entrega · revisão ${revision.slice(0, 9)}\n`;
  if (salvo.xp < antes.xp || salvo.level < antes.level) {
    return titulo + `Grizzle (65001) · salvamento de ${numero(salvo.xp)} XP no nível ${salvo.level}. `
      + `A gravação na parada ficou abaixo da referência de ${numero(antes.xp)} XP no nível ${antes.level}. Confira o registro da parada.`;
  }
  // Um ganho confirmado no encerramento também faz parte do progresso a preservar.
  if (salvo.xp > banco.xp || salvo.level > banco.level) {
    return titulo + `Grizzle (65001) · banco com ${numero(banco.xp)} XP no nível ${banco.level}. `
      + `O progresso ficou abaixo do salvamento final de ${numero(salvo.xp)} XP no nível ${salvo.level}. Confira a restauração.`;
  }
  return titulo + comparar({ antes, jogo, banco });
}
