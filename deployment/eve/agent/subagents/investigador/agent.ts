import { defineAgent } from "eve";
import { modeloEspecialista } from "../../lib/especialista.ts";

export default defineAgent({
  description: "Reconstrói uma sequência de episódios do Brain e destaca lacunas ou hipóteses.",
  tool: false,
  defaultTools: false,
  model: modeloEspecialista("examinar_episodios"),
});
