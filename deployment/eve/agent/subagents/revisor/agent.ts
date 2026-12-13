import { defineAgent } from "eve";
import { modeloEspecialista } from "../../lib/especialista.ts";

export default defineAgent({
  description: "Confere testes de CI, compara a revisão e explica quais evidências faltam.",
  tool: false,
  defaultTools: false,
  model: modeloEspecialista("revisar_ci"),
});
