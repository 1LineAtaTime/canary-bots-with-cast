import { defineEval } from "eve/evals";
import { equals, includes } from "eve/evals/expect";
import { especialistas, parecer } from "../agent/lib/consultas.ts";

export default defineEval({
  async test(t) {
    const turno = await t.send("equipe");
    turno.calledTool("consultar_equipe", {
      input: { destino: "equipe", fonte: "arquivo" },
      count: 1,
    });
    for (const papel of especialistas) t.check(turno.reply, includes(parecer(papel, "arquivo")));
    const filhos = turno.events.filter((e) => e.type === "child.opened");
    t.check(filhos.length, equals(3));
    if (
      process.env.TIBIA_REVISAO === "a".repeat(40) &&
      process.env.TIBIA_CI?.endsWith("revisao.json")
    ) {
      t.check(turno.reply, includes("conferidas com sucesso"));
      const simulado = await turno.session.send("revisor exemplo");
      t.check(simulado.reply, includes("é de outra revisão"));
    }
    t.noFailedCalls();
    t.succeeded();
  },
});
