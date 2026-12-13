import { execFile } from "node:child_process";
import { resolve } from "node:path";
import { defineTool } from "eve/tools";
import { z } from "zod";
import { especialistas } from "../lib/consultas.ts";

export default defineTool({
  description: "Encaminha somente a pergunta ao Qwen local. Não recebe os dados dos relatórios.",
  inputSchema: z.strictObject({ pergunta: z.string().trim().min(1).max(400) }),
  execute({ pergunta }, ctx) {
    const windows = process.platform === "win32";
    const args = [...(windows ? ["-3.12"] : []), "-B", resolve("tools/classificar.py")];
    const env = Object.fromEntries(
      Object.entries(process.env).filter(([nome]) =>
        /^(path|systemroot|windir|userprofile|home|localappdata|appdata|tmp|temp|programfiles|EVE_QWEN_PATH)$/i.test(
          nome,
        ),
      ),
    );
    return new Promise<string>((concluir) => {
      const processo = execFile(
        windows ? "py" : "python3",
        args,
        { env, windowsHide: true, timeout: 120_000, signal: ctx.abortSignal, encoding: "utf8" },
        (erro, saida) => {
          if (erro) return concluir("indisponivel");
          concluir(especialistas.find((p) => p === saida.trim()) ?? "incerto");
        },
      );
      processo.stdin?.on("error", () => concluir("indisponivel"));
      processo.stdin?.end(pergunta, "utf8");
    });
  },
});
