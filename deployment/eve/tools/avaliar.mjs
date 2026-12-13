import { spawnSync } from "node:child_process";
import { resolve } from "node:path";

// A suíte roda sem importar as escolhas de arquivos do terminal do operador.
const env = Object.fromEntries(Object.entries(process.env).filter(([k]) => !/^TIBIA_/i.test(k)));
Object.assign(env, {
  TIBIA_DIGEST: resolve("exemplos/operador-atual.json"),
  TIBIA_EVIDENCIA: resolve("exemplos/operador-atual.json"),
  TIBIA_ANTERIOR: resolve("exemplos/operador-anterior.json"),
  TIBIA_EPISODIOS: resolve("exemplos/episodios.json"),
  TIBIA_CI: resolve("exemplos/revisao.json"),
  TIBIA_REVISAO: "a".repeat(40),
});
if (process.argv.includes("--qwen")) env.TIBIA_TESTAR_QWEN = "1";
const resultado = spawnSync(process.execPath, ["node_modules/eve/bin/eve.js", "eval"], {
  stdio: "inherit",
  env,
});
process.exitCode = resultado.status ?? 1;
