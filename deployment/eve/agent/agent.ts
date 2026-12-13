import { defineAgent } from "eve";
import { mockModel } from "eve/evals";
import { casos } from "./lib/casos.ts";
import { especialistas, fontes } from "./lib/consultas.ts";

const ajuda = [
  "Escolha uma consulta. Digite equipe exemplo para ver as três simulações.",
  "Para arquivos selecionados, use operador, investigador, revisor ou equipe.",
  "Para leituras atuais, digite operador agora, investigador agora, revisor agora ou equipe agora.",
  "Para testar o Qwen local, use ? exemplo seguido da pergunta.",
  `Para o Grizzle, use ${casos.join(", ")}.`,
].join("\n");

// Consulte de novo a cada turno, mesmo quando a conversa já contém um relatório.
export default defineAgent({
  defaultTools: false,
  tool: false,
  model: mockModel(({ lastUserMessage, messages, toolResults }) => {
    const mensagem = lastUserMessage?.trim() ?? "";
    const texto = mensagem.toLowerCase();
    const pergunta = /^\?\s+(?:(exemplo|arquivo|agora)\s+)?(.{1,400})$/i.exec(mensagem);
    const caso = casos.find((c) => texto === c);
    const [destino, fonte = "arquivo", extra] = texto.split(/\s+/);
    const equipe =
      [...especialistas, "equipe"].includes(destino) && fontes.some((f) => f === fonte) && !extra;
    if (!caso && !equipe && !pergunta) return ajuda;
    const ultimoPedido = messages.findLastIndex((m) => m.role === "user");
    if (!messages.slice(ultimoPedido + 1).some((m) => m.role === "tool")) {
      if (pergunta)
        return { toolCalls: [{ name: "classificar", input: { pergunta: pergunta[2] } }] };
      return {
        toolCalls: [
          caso
            ? { name: "consultar_grizzle", input: { caso } }
            : { name: "consultar_equipe", input: { destino, fonte } },
        ],
      };
    }
    const resultado = toolResults.at(-1);
    if (pergunta && resultado?.name === "classificar") {
      if (resultado.isError || resultado.output === "indisponivel") {
        return `Qwen local indisponível. ${ajuda}`;
      }
      const papel = especialistas.find((p) => p === resultado.output);
      if (!papel) return `Não identifiquei uma consulta única. ${ajuda}`;
      return {
        toolCalls: [
          {
            name: "consultar_equipe",
            input: { destino: papel, fonte: pergunta[1]?.toLowerCase() ?? "arquivo" },
          },
        ],
      };
    }
    return resultado && !resultado.isError && typeof resultado.output === "string"
      ? resultado.output
      : "Inconclusivo. Falha ao consultar a evidência.";
  }),
});
