import { randomBytes } from "node:crypto";
import { writeFileSync } from "node:fs";
import { execve } from "node:process";

// Private to this container. The client reads it locally and it disappears on stop.
const password = randomBytes(32).toString("hex");
writeFileSync("/tmp/eve-client", password, { mode: 0o600, flag: "wx" });
execve(
  process.execPath,
  [
    process.execPath,
    "node_modules/eve/bin/eve.js",
    "start",
    "--host",
    "127.0.0.1",
    "--port",
    "3000",
    "--no-schedules",
  ],
  { ...process.env, EVE_LOCAL_PASSWORD: password },
);
