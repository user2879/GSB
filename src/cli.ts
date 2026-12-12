import fs from "node:fs/promises";
import path from "node:path";
import { runAudit } from "./audit.js";
import { compareScanModes } from "./compare.js";
import { queryResource } from "./query.js";
import { parsePositiveInteger } from "./util.js";

const HELP = `Usage:
  node dist/cli.js audit --host <dir> --declaration <file> --out <dir> --public-out <dir> [options]
  node dist/cli.js compare --host <dir> --chunk-sizes <bytes|whole,...> [options]
  node dist/cli.js query --report <audit-dir> --resource <resource-name>

Audit options:
  --chunk-size <bytes>       Coverage segment size (default: 262144)
  --overlap-bytes <bytes>    Boundary look-ahead (default: 32768)
  --owners <file>            Optional owner map JSON

Compare options:
  --overlap-bytes <bytes>    Boundary look-ahead for all modes
  --out <file>               Write the comparison JSON to this file

Examples:
  npm run build && node dist/cli.js audit --host .work/demo/12miB/host \\
    --declaration .work/demo/12miB/public-scope.txt \\
    --out artifacts/audit-12miB --public-out artifacts/public-12miB
  node dist/cli.js query --report artifacts/audit-12miB --resource pages/doc-001.html
`;

interface ParsedArguments {
  command: string | undefined;
  values: Map<string, string[]>;
  positionals: string[];
}

function parseArguments(argv: string[]): ParsedArguments {
  const values = new Map<string, string[]>();
  const positionals: string[] = [];
  for (let index = 0; index < argv.length; index += 1) {
    const token = argv[index]!;
    if (token.startsWith("--")) {
      const equals = token.indexOf("=");
      const key = (equals >= 0 ? token.slice(0, equals) : token).slice(2);
      let value: string;
      if (equals >= 0) value = token.slice(equals + 1);
      else {
        const next = argv[index + 1];
        if (next === undefined || next.startsWith("--")) throw new Error(`Missing value for --${key}`);
        value = next;
        index += 1;
      }
      const existing = values.get(key);
      if (existing) existing.push(value);
      else values.set(key, [value]);
    } else {
      positionals.push(token);
    }
  }
  return { command: positionals.shift(), values, positionals };
}

function single(parsed: ParsedArguments, key: string): string | undefined {
  return parsed.values.get(key)?.at(-1);
}

function required(parsed: ParsedArguments, key: string): string {
  const value = single(parsed, key);
  if (!value) throw new Error(`Missing required option --${key}`);
  return value;
}

function printJson(value: unknown): void {
  process.stdout.write(`${JSON.stringify(value, null, 2)}\n`);
}

async function auditCommand(parsed: ParsedArguments): Promise<number> {
  const result = await runAudit({
    hostRoot: required(parsed, "host"),
    declarationPath: required(parsed, "declaration"),
    outDir: required(parsed, "out"),
    publicOut: required(parsed, "public-out"),
    chunkSize: parsePositiveInteger(single(parsed, "chunk-size"), 256 * 1024, "--chunk-size"),
    overlapBytes: parsePositiveInteger(single(parsed, "overlap-bytes"), 32 * 1024, "--overlap-bytes"),
    ...(single(parsed, "owners") ? { ownersPath: single(parsed, "owners")! } : {}),
  });
  printJson({
    release: result.report.release,
    totals: result.report.totals,
    metrics: result.report.metrics,
    performance: {
      throughputMiBps: result.performance.throughputMiBps,
      peakRssMiB: result.performance.peakRssMiB,
      intermediatePeakSegmentRecords: result.performance.intermediatePeakSegmentRecords,
      selectedBudget: result.performance.selectedBudget,
    },
    artifacts: {
      report: path.join(path.resolve(required(parsed, "out")), "report.json"),
      segments: result.segmentsPath,
      exposures: result.exposuresPath,
    },
  });
  return result.report.release.allowed ? 0 : 1;
}

async function compareCommand(parsed: ParsedArguments): Promise<number> {
  const host = required(parsed, "host");
  const chunkValues = (single(parsed, "chunk-sizes") ?? "whole,262144,65537,4093").split(",");
  const overlapBytes = parsePositiveInteger(single(parsed, "overlap-bytes"), 32 * 1024, "--overlap-bytes");
  const modes = chunkValues.map((value, index) => {
    if (value === "whole" || value === "all") {
      return { name: "whole", chunkSize: 2 ** 52, overlapBytes };
    }
    return {
      name: `chunk-${value}`,
      chunkSize: parsePositiveInteger(value, 262144, "--chunk-sizes"),
      overlapBytes,
    };
  });
  const result = await compareScanModes(host, modes);
  const output = single(parsed, "out");
  if (output) {
    await fs.mkdir(path.dirname(path.resolve(output)), { recursive: true });
    await fs.writeFile(path.resolve(output), `${JSON.stringify(result, null, 2)}\n`, "utf8");
  }
  printJson({
    ok: result.ok,
    differenceCount: result.differenceCount,
    expectedRecords: result.expectedRecords,
    modes: result.modes.map((mode) => ({
      mode: mode.mode,
      chunkSize: mode.chunkSize,
      resourceCount: mode.resourceCount,
      totalBytes: mode.totalBytes,
      segmentCount: mode.segmentCount,
      exposureCount: mode.exposureCount,
    })),
    differences: result.differences.slice(0, 50),
  });
  return result.ok ? 0 : 1;
}

async function queryCommand(parsed: ParsedArguments): Promise<number> {
  const report = required(parsed, "report");
  const resource = required(parsed, "resource");
  const result = await queryResource(report, resource);
  printJson(result);
  return result.summary ? 0 : 2;
}

async function main(): Promise<void> {
  const parsed = parseArguments(process.argv.slice(2));
  if (!parsed.command || parsed.command === "help" || parsed.positionals.includes("--help")) {
    process.stdout.write(HELP);
    return;
  }
  switch (parsed.command) {
    case "audit":
      process.exitCode = await auditCommand(parsed);
      break;
    case "compare":
      process.exitCode = await compareCommand(parsed);
      break;
    case "query":
      process.exitCode = await queryCommand(parsed);
      break;
    default:
      throw new Error(`Unknown command: ${parsed.command}`);
  }
}

main().catch((error: unknown) => {
  process.stderr.write(`error: ${error instanceof Error ? error.message : String(error)}\n`);
  process.exitCode = 2;
});
