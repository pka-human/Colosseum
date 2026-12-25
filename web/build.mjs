// Rebuilds the embedded Web UI client from the numbered source parts.
// The parts are plain scripts that share one scope; this script concatenates
// them in file-name order and wraps them in the same IIFE the UI has always
// used, then lets esbuild strip the TypeScript types.
import { readFileSync, readdirSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { transformSync } from "esbuild";

const here = dirname(fileURLToPath(import.meta.url));
const srcDir = join(here, "src");

const files = readdirSync(srcDir)
  .filter((f) => /^\d\d-.+\.ts$/.test(f))
  .sort();
if (!files.length) throw new Error("no source parts found in web/src");
files.forEach((f, i) => {
  if (Number(f.slice(0, 2)) !== i + 1) {
    throw new Error(`web/src parts must be numbered 01..${String(files.length).padStart(2, "0")} in order (got ${f})`);
  }
});

const body = files.map((f) => readFileSync(join(srcDir, f), "utf8")).join("");
// The leading directive mirrors what esbuild's CLI emitted for the original
// single-file script; the IIFE repeats it for its own scope.
const source = `"use strict";\n(() => {\n  "use strict";\n${body}})();\n`;

const { code } = transformSync(source, { loader: "ts", target: "es2020", minify: true });
writeFileSync(join(here, "app.js"), code);
console.log(`app.js <- ${files.length} parts (${code.length} bytes)`);
