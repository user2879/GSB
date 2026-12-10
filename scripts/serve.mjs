import path from "node:path";
import { fileURLToPath } from "node:url";
import { startStaticServer } from "./lib/server.mjs";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const root = path.resolve(process.env.SERVE_ROOT ?? path.join(ROOT, "public"));
const port = Number(process.env.PORT ?? 4173);

const server = await startStaticServer(root, { port });
console.log(`只读静态服务: ${server.origin}/  (${root})`);
