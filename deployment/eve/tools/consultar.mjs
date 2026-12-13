import { readFileSync } from "node:fs";
import { Client } from "eve/client";

const message = process.argv.slice(2).join(" ").trim();
if (!message) {
  console.error("Uso sugerido em modo de simulação — node tools/consultar.mjs equipe exemplo");
  process.exit(2);
}
const timer = setTimeout(
  () => {
    console.error("Inconclusivo. O Eve demorou demais para responder.");
    process.exit(1);
  },
  message === "--health" ? 4500 : 150000,
);
try {
  const client = new Client({
    baseUrl: "http://127.0.0.1:3000",
    auth: { basic: { username: "eve", password: readFileSync("/tmp/eve-client", "utf8") } },
  });
  if (message === "--health") {
    const health = await client.health();
    if (!health.ok || health.status !== "ready") process.exitCode = 1;
  } else {
    const { session, delivery } = await client.sessions.create({ message });
    try {
      const result = await delivery.result();
      if (result.status !== "completed" || !result.reply) throw Error("turn");
      console.log(result.reply);
    } finally {
      await session.end();
    }
  }
} catch {
  console.error("Inconclusivo. Confira se o serviço Eve está pronto.");
  process.exitCode = 1;
} finally {
  clearTimeout(timer);
}
