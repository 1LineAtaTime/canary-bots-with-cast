import { defineAgent } from "eve";
import { modeloEspecialista } from "../../lib/especialista.ts";

export default defineAgent({
  description: "Resume uma ou duas coletas do servidor e compara o progresso do Grizzle.",
  tool: false,
  defaultTools: false,
  model: modeloEspecialista("comparar_digests"),
});
