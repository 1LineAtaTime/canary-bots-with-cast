import { execFile } from "node:child_process";
import { promisify } from "node:util";
import { analisarOperacao } from "./operador.ts";
import { analisarEpisodios } from "./investigador.ts";
import { analisarRevisao } from "./revisor.ts";
import { consultarFeed } from "./feed.ts";
import { resolve } from "node:path";

const executar = promisify(execFile);
async function comando(programa: string, args: string[]): Promise<string> {
  const { stdout } = await executar(programa, args, {
    windowsHide: true,
    encoding: "utf8",
    timeout: 90_000,
    maxBuffer: 8 * 1024 * 1024,
    env: { ...process.env, GH_PROMPT_DISABLED: "1" },
  });
  return stdout.trim();
}

async function trajetoria(id: number): Promise<unknown> {
  const url = new URL("http://127.0.0.1:8092/api/monitor/track");
  url.searchParams.set("bot", `brain:${id}`);
  const resposta = await fetch(url, { redirect: "error", signal: AbortSignal.timeout(15_000) });
  if (!resposta.ok) throw new Error("Observatório indisponível");
  return resposta.json();
}

// Nenhuma entrada de texto do chat vira argumento de shell, destino HTTP ou caminho de arquivo.
export async function agora(
  papel: "operador" | "investigador" | "revisor",
  env: NodeJS.ProcessEnv = process.env,
  fontes = { comando, trajetoria },
): Promise<string> {
  if (env.EVE_FEED_DIR) return consultarFeed(env.EVE_FEED_DIR, papel);
  try {
    if (papel === "operador") {
      const cmd = ["python3", "-B", "deployment/wsl/ops-digest.py", "--window", "45m", "--json"];
      const raiz =
        env.CANARY_WSL_ROOT ??
        resolve("../..")
          .replace(/^([a-z]):/i, (_, unidade: string) => `/mnt/${unidade.toLowerCase()}`)
          .replaceAll("\\", "/");
      const dados =
        process.platform === "win32"
          ? await fontes.comando("wsl.exe", ["-d", "Ubuntu", "--cd", raiz, "--exec", ...cmd])
          : await fontes.comando("python3", ["-B", `${raiz}/${cmd[2]}`, ...cmd.slice(3)]);
      return analisarOperacao(JSON.parse(dados));
    }
    if (papel === "investigador") {
      const bot = env.TIBIA_BOT ?? "65001";
      if (!/^[1-9]\d{0,9}$/.test(bot) || Number(bot) > 0xffffffff) {
        return "Inconclusivo. Confira o identificador em TIBIA_BOT.";
      }
      return analisarEpisodios(await fontes.trajetoria(Number(bot)), Number(bot));
    }

    const repo = env.TIBIA_REPO ?? "dandpb/canary-bots-with-cast";
    if (!["dandpb/canary-bots-with-cast", "dandpb/tibia-otclient"].includes(repo)) {
      return "Inconclusivo. Selecione o Canary ou o OTClient em TIBIA_REPO.";
    }
    const gh = (...args: string[]) => fontes.comando("gh", args);
    const sha = await gh("api", `repos/${repo}/commits/main`, "--jq", ".sha");
    if (!/^[0-9a-f]{40}$/.test(sha)) return "Inconclusivo. Revisão da main indisponível.";
    const id = await gh(
      "run",
      "list",
      "--repo",
      repo,
      "--branch",
      "main",
      "--event",
      "push",
      "--workflow",
      "ci.yml",
      "--commit",
      sha,
      "--limit",
      "1",
      "--json",
      "databaseId",
      "--jq",
      ".[0].databaseId // empty",
    );
    if (!/^[1-9]\d*$/.test(id))
      return `Inconclusivo. Não encontrei uma execução da CI para ${repo} na revisão ${sha}.`;
    const ci = JSON.parse(
      await gh(
        "run",
        "view",
        id,
        "--repo",
        repo,
        "--json",
        "headSha,workflowName,status,conclusion,url,updatedAt,jobs",
      ),
    );
    if (ci?.url !== `https://github.com/${repo}/actions/runs/${id}`) {
      return "Inconclusivo. O repositório ou a execução diverge da consulta.";
    }
    return analisarRevisao(ci, sha);
  } catch {
    const origem = {
      operador: "o coletor de 45 minutos no Ubuntu WSL",
      investigador: "a trajetória do Brain no Observatório da porta 8092",
      revisor: "a leitura da main e do GitHub Actions pela CLI gh",
    }[papel];
    return `Inconclusivo. Não consegui consultar ${origem}.`;
  }
}
