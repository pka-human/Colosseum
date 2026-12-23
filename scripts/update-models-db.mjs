#!/usr/bin/env node
// Regenerate src/models_db.c from the MIT-licensed models.dev catalog.
// Usage: node scripts/update-models-db.mjs [path/to/api.json]
// Without a local path, downloads https://models.dev/api.json.

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "..");
const outFile = path.join(repoRoot, "src", "models_db.c");
const inputPath = process.argv[2] || "";
const sourceUrl = "https://models.dev/api.json";

const FIRST_PARTY_PROVIDERS = new Set([
  "openai",
  "anthropic",
  "google",
  "deepseek",
  "xai",
  "mistral",
  "qwen",
  "moonshotai",
  "zai",
  "subq",
]);

const FLAG_REASONING = 1 << 0;
const FLAG_EFFORT_NONE = 1 << 1;
const FLAG_EFFORT_MINIMAL = 1 << 2;
const FLAG_EFFORT_LOW = 1 << 3;
const FLAG_EFFORT_MEDIUM = 1 << 4;
const FLAG_EFFORT_HIGH = 1 << 5;
const FLAG_EFFORT_XHIGH = 1 << 6;
const FLAG_EFFORT_MAX = 1 << 7;
const FLAG_TOGGLE = 1 << 8;
const FLAG_BUDGET_TOKENS = 1 << 9;
const FLAG_VISION = 1 << 10;

const EFFORT_BIT = {
  none: FLAG_EFFORT_NONE,
  minimal: FLAG_EFFORT_MINIMAL,
  low: FLAG_EFFORT_LOW,
  medium: FLAG_EFFORT_MEDIUM,
  high: FLAG_EFFORT_HIGH,
  xhigh: FLAG_EFFORT_XHIGH,
  max: FLAG_EFFORT_MAX,
};

function validContext(ctx) {
  return Number.isFinite(ctx) && ctx >= 4096 && ctx <= 20000000;
}

function validOutput(out) {
  return Number.isFinite(out) && out > 0 && out <= 20000000;
}

function extractFlags(model) {
  let flags = 0;
  if (model.reasoning === true) {
    flags |= FLAG_REASONING;
  }
  const inputMods = model.modalities && model.modalities.input;
  if (Array.isArray(inputMods) && inputMods.includes("image")) {
    flags |= FLAG_VISION;
  }
  const opts = model.reasoning_options;
  if (Array.isArray(opts)) {
    for (const opt of opts) {
      if (!opt || typeof opt !== "object") continue;
      if (opt.type === "toggle") {
        flags |= FLAG_TOGGLE;
      } else if (opt.type === "budget_tokens") {
        flags |= FLAG_BUDGET_TOKENS;
      } else if (opt.type === "effort" && Array.isArray(opt.values)) {
        for (const v of opt.values) {
          if (typeof v !== "string") continue;
          const bit = EFFORT_BIT[v.trim().toLowerCase()];
          if (bit) flags |= bit;
        }
      }
    }
  }
  return flags;
}

let data;
if (inputPath) {
  data = JSON.parse(fs.readFileSync(inputPath, "utf8"));
} else {
  const res = await fetch(sourceUrl, { headers: { "User-Agent": "Colosseum-models-db" } });
  if (!res.ok) {
    throw new Error(`Failed to fetch ${sourceUrl}: HTTP ${res.status}`);
  }
  data = await res.json();
}

// key (lowercase) -> { ctx: Map<val, weight>, out: Map<val, weight>, flags: Map<val, weight> }
const stats = new Map();
function bump(map, val, weight) {
  map.set(val, (map.get(val) || 0) + weight);
}

function record(rawKey, ctx, outTok, flags, weight) {
  if (!rawKey || !validContext(ctx)) return;
  const key = rawKey.trim().toLowerCase();
  if (!key) return;
  let rec = stats.get(key);
  if (!rec) {
    rec = { ctx: new Map(), out: new Map(), flags: new Map() };
    stats.set(key, rec);
  }
  bump(rec.ctx, ctx, weight);
  if (validOutput(outTok)) {
    bump(rec.out, outTok, weight);
  }
  bump(rec.flags, flags, weight);
}

function pickBest(map, fallback = 0) {
  let bestVal = fallback;
  let bestWeight = -1;
  for (const [val, w] of map.entries()) {
    if (w > bestWeight || (w === bestWeight && val > bestVal)) {
      bestVal = val;
      bestWeight = w;
    }
  }
  return bestVal;
}

for (const [providerId, provider] of Object.entries(data || {})) {
  const models = provider && typeof provider === "object" ? provider.models : null;
  if (!models || typeof models !== "object") continue;
  const weight = FIRST_PARTY_PROVIDERS.has(providerId.toLowerCase()) ? 10 : 1;
  for (const [id, model] of Object.entries(models)) {
    if (!model || typeof model !== "object") continue;
    const ctx = model.limit && model.limit.context;
    if (!validContext(ctx)) continue;
    const outTok = model.limit && model.limit.output;
    const flags = extractFlags(model);
    const keys = new Set();
    for (const k of [id, model.id, model.canonical_model_id]) {
      if (typeof k === "string" && k.trim()) {
        keys.add(k);
        const base = k.includes("/") ? k.slice(k.lastIndexOf("/") + 1) : "";
        if (base) keys.add(base);
      }
    }
    for (const k of keys) record(k, Math.trunc(ctx), Math.trunc(outTok || 0), flags, weight);
  }
}

const rows = [];
for (const [key, rec] of stats.entries()) {
  rows.push([key, pickBest(rec.ctx, 0), pickBest(rec.out, 0), pickBest(rec.flags, 0)]);
}
rows.sort((a, b) => Buffer.compare(Buffer.from(a[0], "utf8"), Buffer.from(b[0], "utf8")));

function cString(s) {
  let out = '"';
  for (const ch of s) {
    const code = ch.codePointAt(0);
    if (ch === "\\") out += "\\\\";
    else if (ch === '"') out += '\\"';
    else if (ch === "\n") out += "\\n";
    else if (ch === "\r") out += "\\r";
    else if (ch === "\t") out += "\\t";
    else if (code < 0x20 || code === 0x7f) out += `\\x${code.toString(16).padStart(2, "0")}`;
    else out += ch;
  }
  return out + '"';
}

const snapshot = process.env.MODELS_DB_DATE || new Date().toISOString().slice(0, 10);
const snapshotSec = Math.floor(Date.parse(`${snapshot}T00:00:00Z`) / 1000) || Math.floor(Date.now() / 1000);
const lines = [];
lines.push("/* Generated by scripts/update-models-db.mjs. Do not edit by hand. */");
lines.push("/*");
lines.push(" * Model capabilities catalog derived from models.dev data:");
lines.push(` *   ${sourceUrl}`);
lines.push(` * Snapshot date: ${snapshot}`);
lines.push(" *");
lines.push(" * models.dev is Copyright (c) 2025 models.dev and licensed under the MIT License.");
lines.push(" * See THIRD_PARTY_NOTICES.md for the full license text.");
lines.push(" */");
lines.push('#include "models_db.h"');
lines.push("#include <glib.h>");
lines.push("#include <string.h>");
lines.push("");
lines.push("static const ModelDbEntry kModelDb[] = {");
for (const [key, ctx, outTok, flags] of rows) {
  lines.push(`    {${cString(key)}, ${ctx}u, ${outTok}u, 0x${flags.toString(16)}u},`);
}
lines.push("};");
lines.push("");
lines.push("static const ModelDbEntry *lookup_lower(const char *low) {");
lines.push("    size_t lo = 0, hi = G_N_ELEMENTS(kModelDb);");
lines.push("    while (lo < hi) {");
lines.push("        size_t mid = lo + (hi - lo) / 2;");
lines.push("        int cmp = strcmp(low, kModelDb[mid].id);");
lines.push("        if (cmp == 0) {");
lines.push("            return &kModelDb[mid];");
lines.push("        }");
lines.push("        if (cmp < 0) {");
lines.push("            hi = mid;");
lines.push("        } else {");
lines.push("            lo = mid + 1;");
lines.push("        }");
lines.push("    }");
lines.push("    return NULL;");
lines.push("}");
lines.push("");
lines.push("static const ModelDbEntry *lookup_with_free_fallback(const char *low) {");
lines.push("    const ModelDbEntry *e = lookup_lower(low);");
lines.push("    if (e) {");
lines.push("        return e;");
lines.push("    }");
lines.push("    const char *base_orig = strrchr(low, '/');");
lines.push("    if (base_orig && base_orig[1]) {");
lines.push("        e = lookup_lower(base_orig + 1);");
lines.push("        if (e) {");
lines.push("            return e;");
lines.push("        }");
lines.push("    }");
lines.push("    if (g_str_has_suffix(low, \"-free\")) {");
lines.push("        g_autofree char *nf = g_strndup(low, strlen(low) - 5);");
lines.push("        e = lookup_lower(nf);");
lines.push("        if (e) {");
lines.push("            return e;");
lines.push("        }");
lines.push("        const char *nf_base = strrchr(nf, '/');");
lines.push("        if (nf_base && nf_base[1]) {");
lines.push("            e = lookup_lower(nf_base + 1);");
lines.push("            if (e) {");
lines.push("                return e;");
lines.push("            }");
lines.push("        }");
lines.push("    }");
lines.push("    return NULL;");
lines.push("}");
lines.push("");
lines.push("const ModelDbEntry *models_db_lookup(const char *model_id) {");
lines.push("    if (!model_id || !*model_id) {");
lines.push("        return NULL;");
lines.push("    }");
lines.push("    g_autofree char *low = g_ascii_strdown(model_id, -1);");
lines.push("    g_strstrip(low);");
lines.push("    const char *norm = low;");
lines.push("    while (*norm == '~') {");
lines.push("        norm++;");
lines.push("    }");
lines.push("    if (!*norm) {");
lines.push("        return NULL;");
lines.push("    }");
lines.push("    const ModelDbEntry *e = lookup_with_free_fallback(norm);");
lines.push("    if (e) {");
lines.push("        return e;");
lines.push("    }");
lines.push("    g_autofree char *copy = g_strdup(norm);");
lines.push("    char *colon = strrchr(copy, ':');");
lines.push("    if (colon && colon[1]) {");
lines.push("        *colon = '\\0';");
lines.push("        e = lookup_with_free_fallback(copy);");
lines.push("        if (e) {");
lines.push("            return e;");
lines.push("        }");
lines.push("    }");
lines.push("    return NULL;");
lines.push("}");
lines.push("");
lines.push("int models_db_context_window(const char *model_id) {");
lines.push("    const ModelDbEntry *e = models_db_lookup(model_id);");
lines.push("    return e ? (int)e->context_window : 0;");
lines.push("}");
lines.push("");
lines.push("int64_t models_db_snapshot_sec(void) {");
lines.push(`    return ${snapshotSec}LL;`);
lines.push("}");
lines.push("");

fs.writeFileSync(outFile, lines.join("\n"), "utf8");
console.log(
  `Wrote ${path.relative(repoRoot, outFile)}: ${rows.length} model ids (snapshot ${snapshot})`
);
