import { mkdir, writeFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { createReportDiff, readJson } from "./lib/report.mjs";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const REPORT_PATH = path.join(ROOT, "artifacts", "public-surface-report.json");
const DIFF_PATH = path.join(ROOT, "artifacts", "public-surface-diff.json");

function parseArgs(argv) {
  const result = {
    command: "query",
    category: null,
    decision: null,
    baseline: REPORT_PATH,
    output: null,
  };
  const positional = [];
  for (let index = 0; index < argv.length; index += 1) {
    const arg = argv[index];
    if (arg === "query" || arg === "diff") {
      result.command = arg;
    } else if (arg === "--category" || arg === "--exposure") {
      result.category = argv[index + 1];
      index += 1;
    } else if (arg.startsWith("--category=") || arg.startsWith("--exposure=")) {
      result.category = arg.slice(arg.indexOf("=") + 1);
    } else if (arg === "--decision" || arg === "--status") {
      result.decision = argv[index + 1];
      index += 1;
    } else if (arg.startsWith("--decision=") || arg.startsWith("--status=")) {
      result.decision = arg.slice(arg.indexOf("=") + 1);
    } else if (arg === "--baseline") {
      result.baseline = path.resolve(argv[index + 1]);
      index += 1;
    } else if (arg.startsWith("--baseline=")) {
      result.baseline = path.resolve(arg.slice("--baseline=".length));
    } else if (arg === "--output") {
      result.output = path.resolve(argv[index + 1]);
      index += 1;
    } else if (arg.startsWith("--output=")) {
      result.output = path.resolve(arg.slice("--output=".length));
    } else if (!arg.startsWith("-")) {
      positional.push(arg);
    }
  }
  if (result.command === "diff" && positional[0]) {
    result.baseline = path.resolve(positional[0]);
  }
  return result;
}

function compactResource(resource) {
  return {
    path: resource.path,
    decision: resource.decision,
    exposureCategories: resource.exposureCategories,
    referencedBy: resource.referencedBy,
    sourcePages: resource.sourcePages,
    sourcePageCount: resource.sourcePageCount,
    directlyReferencedBy: resource.directlyReferencedBy,
    referenceKinds: resource.referenceKinds,
    foundVia: resource.foundVia,
    publication: resource.publication,
  };
}

function printJson(value, outputPath) {
  const text = `${JSON.stringify(value, null, 2)}\n`;
  if (outputPath) {
    return writeFile(outputPath, text, "utf8").then(() => process.stdout.write(text));
  }
  process.stdout.write(text);
}

async function main() {
  const args = parseArgs(process.argv.slice(2));
  const report = await readJson(REPORT_PATH);
  await mkdir(path.join(ROOT, "artifacts"), { recursive: true });

  if (args.command === "diff") {
    const baseline = await readJson(args.baseline, null);
    if (!baseline) {
      throw new Error(`基线判定不存在: ${args.baseline}`);
    }
    const diff = createReportDiff(baseline, report);
    diff.baselinePath = args.baseline;
    if (!args.output) {
      await writeFile(DIFF_PATH, `${JSON.stringify(diff, null, 2)}\n`, "utf8");
    }
    await printJson(diff, args.output);
    return;
  }

  const resources = report.resources
    .filter(
      (resource) =>
        (!args.category || resource.exposureCategories.includes(args.category)) &&
        (!args.decision || resource.decision === args.decision),
    )
    .map(compactResource)
    .sort((left, right) => left.path.localeCompare(right.path, "en"));

  await printJson(
    {
      generatedAt: report.generatedAt,
      scopeRelease: report.scope.release,
      filters: { category: args.category, decision: args.decision },
      count: resources.length,
      resources,
    },
    args.output,
  );
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
