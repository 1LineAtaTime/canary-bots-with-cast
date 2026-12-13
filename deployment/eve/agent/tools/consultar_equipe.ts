import { defineWorkflowTool } from "eve/tools";
import { z } from "zod";

export default defineWorkflowTool({
  description: "Pede pareceres independentes do Operador, Investigador ou Revisor do Tibia.",
  inputSchema: z.strictObject({
    destino: z.enum(["operador", "investigador", "revisor", "equipe"]),
    fonte: z.enum(["exemplo", "arquivo", "agora"]),
  }),
  async execute({ destino, fonte }, ctx) {
    "use workflow";
    const papeis = destino === "equipe" ? ["operador", "investigador", "revisor"] : [destino];
    const pareceres = await Promise.all(
      papeis.map(async (papel) => {
        const pedido = await ctx.agent(papel).send(`fonte=${fonte}`, { signal: ctx.abortSignal });
        const resposta = await pedido.result();
        const texto =
          resposta.status === "completed" && resposta.reply
            ? resposta.reply
            : "Inconclusivo. A consulta não foi concluída.";
        return `## ${papel.charAt(0).toUpperCase()}${papel.slice(1)}\n${texto}`;
      }),
    );
    if (
      fonte === "arquivo" &&
      pareceres.some((p) => p.includes("\nSimulação")) &&
      pareceres.some((p) => !p.includes("\nSimulação") && !p.includes("\nInconclusivo"))
    ) {
      return "Inconclusivo. Separe os arquivos simulados das evidências reais.";
    }
    return pareceres.join("\n\n");
  },
});
