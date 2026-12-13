import { defineTool } from "eve/tools";
import { z } from "zod";
import { casos, consultar } from "../lib/casos.ts";

export default defineTool({
  description: "Compara o progresso no arquivo selecionado pelo operador ou em uma simulação.",
  inputSchema: z.strictObject({ caso: z.enum(casos) }),
  execute({ caso }) {
    return consultar(caso);
  },
});
