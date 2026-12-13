import { defineEvalConfig } from "eve/evals";
export default defineEvalConfig({ timeoutMs: process.env.TIBIA_TESTAR_QWEN ? 240_000 : 45_000 });
