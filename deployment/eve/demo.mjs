import { casos, consultar, lerArquivo } from "./agent/lib/casos.ts";

const arquivo = process.argv[2];
if (!arquivo) {
  for (const caso of casos) {
    if (caso !== "arquivo") console.log(`\n[${caso}] ${consultar(caso)}`);
  }
} else {
  const parecer = lerArquivo(arquivo);
  console.log(parecer);
  if (parecer.startsWith("Inconclusivo")) process.exitCode = 1;
}
