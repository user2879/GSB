import path from "node:path";
import { fileURLToPath } from "node:url";

const directory = path.dirname(fileURLToPath(import.meta.url));

export function productionBuildOptions(outdir) {
  return {
    absWorkingDir: path.resolve(directory, "../.."),
    entryPoints: {
      docs: path.join(directory, "src/docs.ts"),
      vendor: path.join(directory, "src/vendor.ts"),
    },
    outdir,
    bundle: true,
    minify: true,
    format: "esm",
    target: ["es2022"],
    sourcemap: "external",
    sourcesContent: true,
    legalComments: "none",
    charset: "utf8",
    logLevel: "silent",
  };
}
