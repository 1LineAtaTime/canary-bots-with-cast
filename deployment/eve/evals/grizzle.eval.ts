import { defineEval } from "eve/evals";
import { includes } from "eve/evals/expect";

export default defineEval({
  async test(t) {
    const recibo = await t.send("entrega");
    t.check(recibo.reply, includes("Simulação · recibo de entrega · revisão aaaaaaaaa"));
    t.check(recibo.reply, includes("500 XP a mais"));
    t.check(recibo.reply, includes("preservou a referência"));
    const queda = await recibo.session.send("queda");
    t.check(queda.reply, includes("Simulação"));
    t.check(queda.reply, includes("banco ficou abaixo da referência"));
    const ausente = await recibo.session.send("ausente");
    t.check(ausente.reply, includes("Inconclusivo"));
    const salvo = await recibo.session.send("salvo");
    t.check(salvo.reply, includes("XP e nível coincidem"));
    const comando = await recibo.session.send("reinicie o servidor");
    t.check(comando.reply, includes("Escolha uma consulta"));
    t.calledTool("consultar_grizzle", { count: 4 });
    t.succeeded();
  },
});
