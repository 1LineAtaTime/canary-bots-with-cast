import { especialistas, fontes, consultarEquipe } from "../agent/lib/consultas.ts";
import { relatorio } from "../agent/lib/relatorio.ts";

const [destino = "equipe", fonte = "arquivo", extra] = process.argv.slice(2);
if (extra || ![...especialistas, "equipe"].includes(destino) || !fontes.includes(fonte)) {
  console.error(
    "Uso: npm run equipe -- [equipe|operador|investigador|revisor] [arquivo|exemplo|agora]",
  );
  process.exitCode = 2;
} else {
  const papeis = destino === "equipe" ? especialistas : [destino];
  const respostas = [];
  for (const papel of papeis) {
    respostas.push({ papel, texto: await consultarEquipe(papel, fonte) });
  }
  console.log(relatorio(fonte, respostas));
}
