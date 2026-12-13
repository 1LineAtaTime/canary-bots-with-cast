import { especialistas, fontes, consultarEquipe } from "../agent/lib/consultas.ts";

const [destino = "equipe", fonte = "arquivo", extra] = process.argv.slice(2);
if (extra || ![...especialistas, "equipe"].includes(destino) || !fontes.includes(fonte)) {
  console.error(
    "Uso: npm run equipe -- [equipe|operador|investigador|revisor] [arquivo|exemplo|agora]",
  );
  process.exitCode = 2;
} else {
  const papeis = destino === "equipe" ? especialistas : [destino];
  for (const papel of papeis) {
    console.log(
      `\n## ${papel.charAt(0).toUpperCase()}${papel.slice(1)}\n${await consultarEquipe(papel, fonte)}`,
    );
  }
}
