import { defineEval } from "eve/evals";
import { equals, includes } from "eve/evals/expect";
import { lerArquivo } from "../agent/lib/casos.ts";

export default defineEval({
  async test(t) {
    const turno = await t.send("arquivo");
    t.calledTool("consultar_grizzle", { input: { caso: "arquivo" }, count: 1 });
    // Confere o transporte pelo Eve. Os números e as regras têm testes próprios em teste.mjs.
    t.check(turno.reply, equals(lerArquivo(process.env.TIBIA_EVIDENCIA)));
    if (process.env.TIBIA_EVIDENCIA?.endsWith("operador-atual.json")) {
      t.check(turno.reply, includes("Simulação\nArquivo de 2026-01-10T11:00:00.000Z"));
      t.check(turno.reply, includes("500 XP a mais"));
    }
    t.succeeded();
  },
});
