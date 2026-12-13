import { mockModel } from "eve/evals";
import { defineTool } from "eve/tools";
import { z } from "zod";
import { type Especialista, fontes, consultarEquipe } from "./consultas.ts";

// Cada delegação do coordenador abre uma sessão nova, com uma única consulta.
export function modeloEspecialista(ferramenta: string) {
  return mockModel(({ lastUserMessage, toolResults }) => {
    // O Eve acrescenta uma apresentação antes da mensagem enviada pelo workflow.
    const pedido = lastUserMessage?.trim().split("\n").at(-1);
    const fonte = fontes.find((f) => pedido === `fonte=${f}`);
    if (!fonte) return "Inconclusivo. Escolha exemplo, arquivo ou agora.";
    const resultado = toolResults.at(-1);
    if (!resultado) return { toolCalls: [{ name: ferramenta, input: { fonte } }] };
    return resultado.name === ferramenta &&
      !resultado.isError &&
      typeof resultado.output === "string"
      ? resultado.output
      : "Inconclusivo. A ferramenta não retornou o parecer.";
  });
}

export function ferramenta(papel: Especialista, description: string) {
  return defineTool({
    description,
    inputSchema: z.strictObject({ fonte: z.enum(fontes) }),
    async execute({ fonte }) {
      return await consultarEquipe(papel, fonte);
    },
  });
}
