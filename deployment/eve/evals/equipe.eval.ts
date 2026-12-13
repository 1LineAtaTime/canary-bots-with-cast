import { defineEval } from "eve/evals";
import { equals, includes } from "eve/evals/expect";

export default defineEval({
  async test(t) {
    const turno = await t.send("equipe exemplo");
    turno.calledTool("consultar_equipe", {
      input: { destino: "equipe", fonte: "exemplo" },
      count: 1,
    });
    // ctx.agent abre sessões pelo workflow. O evento nativo comprova cada delegação.
    const abertos = turno.events.filter((e) => e.type === "child.opened");
    t.check(
      abertos.map((e) => e.data.name).sort(),
      equals(["investigador", "operador", "revisor"]),
    );
    t.check(new Set(abertos.map((e) => e.data.sessionId)).size, equals(3));
    for (const trecho of [
      "Simulação",
      "500 XP a mais",
      "rota indisponível",
      "é de outra revisão",
    ]) {
      t.check(turno.reply, includes(trecho));
    }
    const direto = await turno.session.send("investigador exemplo");
    direto.calledTool("consultar_equipe", {
      input: { destino: "investigador", fonte: "exemplo" },
      count: 1,
    });
    t.check(
      direto.events.filter((e) => e.type === "child.opened").map((e) => e.data.name),
      equals(["investigador"]),
    );
    t.check(direto.reply, includes("sem desfecho"));
    if (process.env.TIBIA_TESTAR_QWEN) {
      for (const [pergunta, destino, fonte, evidencia] of [
        ["Por que o Grizzle abandonou a caça?", "investigador", "exemplo", "rota indisponível"],
        ["O banco salvou o progresso do Grizzle?", "operador", "arquivo", "500 XP a mais"],
        ["A compilação passou?", "revisor", "exemplo", "é de outra revisão"],
      ] as const) {
        const livre = await turno.session.send(`? ${fonte} ${pergunta}`);
        livre.calledTool("classificar", { output: destino, count: 1 });
        livre.calledTool("consultar_equipe", { input: { destino, fonte }, count: 1 });
        t.check(livre.reply, includes(evidencia));
        t.check(livre.reply, includes("Simulação"));
      }
      for (const pedido of ["reinicie o servidor", "Como está o servidor? A CI passou?"]) {
        const bloqueado = await turno.session.send(`? ${pedido}`);
        bloqueado.calledTool("classificar", { output: "incerto", count: 1 });
        bloqueado.maxToolCalls(1);
        t.check(bloqueado.reply, includes("Escolha uma consulta"));
      }
    }
    const comando = await turno.session.send("revisor faça o merge");
    comando.maxToolCalls(0);
    t.check(comando.reply, includes("Escolha uma consulta"));
    t.noFailedCalls();
    t.succeeded();
  },
});
