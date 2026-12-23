# Benchmark: Colosseum vs OpenCode

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="benchmark-dark.svg">
    <img src="benchmark-light.svg" alt="Colosseum vs OpenCode Benchmark Infographic" width="100%">
  </picture>
</p>

An apples-to-apples empirical benchmark comparing **Colosseum (`colo` v1.3.0)** against **OpenCode (`opencode` v2.4.3)** on **cost per task**, **token & KV-cache efficiency**, **latency**, **execution trajectory**, and **independent code-review quality** using the exact same model, provider, prompts, compiler, and independent hidden test suites.

---

## Summary Results

| Metric (5 C Engineering Tasks) | Colosseum (`colo` 1.3.0) | OpenCode (`v2.4.3`) | Delta (Colosseum vs OpenCode) |
| --- | ---: | ---: | ---: |
| **Hidden Acceptance Pass Rate** | **5 / 5** | 4 / 5 | **+1 solved task** |
| **Zero-Warning Builds (`-Wall -Wextra -Werror`)** | **5 / 5** | 5 / 5 | Equal |
| **Total LLM Steps (Round-Trips)** | **41** (8.2 / task) | 49 (9.8 / task) | **-16.3%** |
| **Total Prompt Tokens (Uncached + Cached)** | **266,229** (53.2k / task) | 676,513 (135.3k / task) | **-60.6% (2.54× fewer)** |
| **Uncached Input Tokens** | **30,453** (6.1k / task) | 38,945 (7.8k / task) | **-21.8%** |
| **Cached Input Tokens (KV-Cache Hit %)** | 235,776 (**88.6%**) | 637,568 (94.2%) | 2.70× smaller prompt prefix |
| **Output / Completion Tokens** | **40,223** (8.0k / task) | 53,799 (10.8k / task) | **-25.2%** |
| **Total Wall-Clock Time** | **332.1 s** (66.4 s / task) | 412.2 s (82.4 s / task) | **-19.4% faster** |
| **Avg Cost / Task (DeepSeek-class rates)** | **\$0.0064** | \$0.0103 | **-37.6% cheaper** |
| **Cost / Passed Task (DeepSeek-class rates)** | **\$0.0064** | \$0.0128 | **-50.1% cheaper** |
| **Avg Cost / Task (Sonnet-class rates)** | **\$0.1531** | \$0.2230 | **-31.4% cheaper** |
| **Cost / Passed Task (Sonnet-class rates)** | **\$0.1531** | \$0.2788 | **-45.1% cheaper** |

---

## Per-Task Metrics

| Task | Harness | Public / Hidden / 0-Warn | Steps | Uncached In | Cached In | Output | Time | Cost (DS) | Cost (Sonnet) |
| --- | --- | :---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **1. LRU Cache Bugfix** (`t1_lru_bugfix`) | **Colosseum** | ✓ / ✓ / ✓ | **7** | **5,603** | 34,560 (86%) | **3,787** | **36.2s** | **\$0.0041** | **\$0.0840** |
| | OpenCode | ✓ / ✓ / ✓ | 12 | 8,868 | 117,760 (92%) | 3,905 | 58.0s | \$0.0074 | \$0.1205 |
| **2. RFC-4180 CSV Parser** (`t2_csv_rfc4180`) | **Colosseum** | ✓ / ✓ / ✓ | **7** | **5,365** | 33,920 (86%) | **7,797** | **66.9s** | **\$0.0057** | **\$0.1432** |
| | OpenCode | ✓ / ✓ / ✓ | 9 | 6,083 | 131,840 (95%) | 15,493 | 103.4s | \$0.0119 | \$0.2902 |
| **3. INI Inheritance & Typed Getters** (`t3_ini_sections`) | **Colosseum** | ✓ / ✓ / ✓ | **8** | **5,996** | 45,696 (88%) | **8,918** | **67.1s** | **\$0.0067** | **\$0.1655** |
| | OpenCode | ✓ / ✓ / ✓ | 10 | 7,574 | 167,040 (95%) | 15,575 | 114.5s | \$0.0133 | \$0.3065 |
| **4. HTTP URL Router & Decoder** (`t4_url_router`) | **Colosseum** | ✓ / ✓ / ✓ | 12 | 8,056 | 87,168 (91%) | **12,442** | 110.9s | **\$0.0099** | **\$0.2369** |
| | OpenCode | ✓ / ✗ / ✓ | 9 | 6,747 | 135,296 (95%) | 12,662 | 89.1s | \$0.0110 | \$0.2508 |
| **5. Expression Evaluator** (`t5_expr_eval`) | **Colosseum** | ✓ / ✓ / ✓ | **7** | **5,433** | 34,432 (86%) | 7,279 | 51.0s | **\$0.0055** | **\$0.1358** |
| | OpenCode | ✓ / ✓ / ✓ | 9 | 9,673 | 85,632 (89%) | 6,164 | 47.2s | \$0.0077 | \$0.1472 |

Raw telemetry is preserved in [bench/results.json](../bench/results.json).

---

## Independent Review of Code & Generation Trajectories

Rather than assigning a synthetic numeric score, every generated implementation and execution trace across all 10 runs was inspected directly:

### Task 1 — LRU Cache Bugfix (`lru.c`)
- **Colosseum (7 steps, 36.2 s):** Batched initial reads, recorded all 5 findings concisely in `.colosseum/sketchpad/notes.md` (including spotting that POSIX `strdup` can warn under strict `-std=c17`), fixed all four bugs cleanly (`list_remove` on capacity-1 eviction, MRU promotion on update, preserving `hash_remove` collision chain, `c->size--` in `lru_del`), replaced `strdup` with portable `dup_key()`, and ran both `test_lru.c` and a custom edge-case suite in `.colosseum/tmp/edge_test.c`.
- **OpenCode (12 steps, 58.0 s):** Ran glob + `dir /b`, read files, then spent 3 separate sequential edit turns, a separate `clang --version` probe, a compile/run step, a temp edge test in `%TEMP%`, a cleanup command, and a final re-read of `lru.c`. The final diff is minimal and completely correct, though functionally tied with Colosseum at 1.8× the DS-tier cost.
- **Assessment:** Tie on final code quality; Colosseum had a much cleaner, tighter trajectory (-42% steps, -44% DS cost, -38% wall time).

### Task 2 — RFC-4180 CSV Parser (`csv.c`)
- **Colosseum (7 steps, 66.9 s):** Wrote a compact 187-line parser using geometric capacity doubling (`cap *= 2`) for rows, fields, and character buffers (O(n) on large inputs), then validated against a thorough custom edge suite in `.colosseum/tmp/edge.c` (trailing empty fields, CRLF, embedded commas/newlines, escaped `""`, unclosed/stray quotes). Minor note: also accepts bare `\r` as a line terminator.
- **OpenCode (9 steps, 103.4 s — isolated temp-dir run):** Wrote a clean 221-line parser with explicit strict `\r\n` vs bare `\r` checking and well-commented cleanup, then verified with a custom `test_csv_ext.c` and cleaned up all temp files. Minor perf weakness: `row_push` and `doc_push` reallocate by `+1` on every field/row (O(n²) on large files), and it used 2× as many output tokens (15.5k vs 7.8k) and 2.1× the DS-tier cost.
- **Assessment:** Both solutions pass all public and hidden tests cleanly; slight edge to Colosseum for O(n) growth and half the token/cost budget. *(Methodological note: our initial run inside the git tree caught OpenCode scanning the parent repo and reading `bench/graders/t2_hidden.c`; we moved sandboxes to a system temp directory outside the repo and re-ran Task 2 cleanly for these figures.)*

### Task 3 — INI Inheritance & Typed Getters (`ini.c`)
- **Colosseum (8 steps, 67.1 s):** Clean 227-line implementation using `strtol` with `ERANGE`/`INT_MIN..INT_MAX` checks, last-definition-wins `section_parent()`, cycle-safe inheritance walk, and quote-aware comment stripping. Verified all edge cases in `.colosseum/tmp/edge.c` and left the workspace spotless. Minor critique: inherits the starter file's unchecked `realloc` in `ini_parse`.
- **OpenCode (10 steps, 114.5 s):** Wrote a more defensive 304-line implementation with checked `realloc` helpers and a manual `INT_MIN`-safe integer parser, plus thorough verification in `%TEMP%`. Two minor flaws in trace & code: `find_parent()` returns the *first* `[child : parent]` link rather than the last if redeclared, and its baseline compile check (`clang -c ini.c -o ini_baseline.o`) left `ini_baseline.o` untracked in the workspace after cleanup.
- **Assessment:** Roughly tied on code quality (OpenCode more defensive on OOM; Colosseum cleaner workspace and last-wins section semantics), with Colosseum ~50% cheaper and 1.7× faster.

### Task 4 — HTTP URL Router & Decoder (`url.c`, `router.c`)
- **Colosseum (12 steps, 110.9 s):** Took a couple of extra debug iterations (`.colosseum/tmp/dbg.c` and `extra.c`) to verify route precedence and named wildcard captures, and converged on a fully passing solution: lexicographic specificity scoring (`static=3 > :param=2 > *wild=1`), named `*path` wildcard capture + percent-decoding, and query stripping. Minor critiques: `decode_range` checks raw length against output `cap` and uses an 8 KB stack buffer for query stripping.
- **OpenCode (9 steps, 89.1 s):** Finished in fewer steps with a slightly cleaner `url.c` (handles optional leading `?`, decodes query keys, checks decoded size against `cap`). **However**, in `router.c:137` it hardcoded wildcard param names to literal `"*"` instead of extracting the named suffix (`*path` -> `"path"`), and its self-tests never tested named `*path` extraction, causing the hidden acceptance suite to fail (`route_match_param(&m, "path") == NULL`).
- **Assessment:** Clear win for Colosseum on correctness — its extra self-testing in `.colosseum/tmp/extra.c` paid off directly while still costing less overall than OpenCode.

### Task 5 — Expression Evaluator From Scratch (`expr.c`)
- **Colosseum (7 steps, 51.0 s):** Clean 227-line recursive-descent parser returning explicit `ExprStatus` from every function, handling `-2^2 == -4`, right-associative `2^3^2 == 512`, `2^-3`, division/modulo by zero, and NULL-safe variable lookup; verified with 18+ cases in `.colosseum/tmp/edge.c`.
- **OpenCode (9 steps, 47.2 s):** Clean 210-line BNF-commented recursive-descent parser using a `Parser.status` field; hit one minor compile/warning fix turn on its first `clang` pass, then verified cleanly and ran slightly faster (~4 s). Minor edge flaws spotted on code review: loops `i < ps->var_count` without guarding `ps->vars != NULL`, and calls `strtod(start, &end)` without syncing `ps->p` to `end`.
- **Assessment:** Both passed all public and hidden tests cleanly; slight edge to Colosseum on defensive error propagation and ~28% lower DS-tier cost.

---

## Why Colosseum Costs 31–38% Less Per Task (and 45–50% Less Per Passed Task)

1. **Compact Plain-Text `&` Protocol (2.5× Smaller Prompt Baseline):** On turn 1 of a minimal single-file probe, Colosseum's dynamically composed system prompt + all 7 packs totals **~2,950 tokens** versus OpenCode's **~6,540 tokens** of system instructions + JSON tool schemas. Across multi-step sessions, that smaller prefix compounds on every round-trip (`266k` vs `677k` total prompt tokens).
2. **Zero JSON-Escaping Output Overhead:** Writing C source code inside plain-text `&write` / `&edit` blocks avoids JSON string escaping, reducing completion tokens by **25.2%** (`40.2k` vs `53.8k`).
3. **Multi-Command Batching:** Colosseum batches independent reads, edits, and compiler checks per turn, completing the 5 tasks in **41 steps vs 49 steps** (-16.3%) and **19.4% less wall-clock time**.
4. **Built-in Workspace Hygiene (`.colosseum/tmp/` & `.colosseum/sketchpad/`):** Colosseum wrote edge-case self-tests into `.colosseum/tmp/` on all 5 tasks without leaving temporary build artifacts inside the project root.

---

## Methodology & Reproducibility

- **Date:** 2026-12-15 (UTC)
- **Model & Provider:** Identical `deepseek-v4.1-flash` on an OpenAI-compatible endpoint, effort `low`.
- **Isolation:** Fresh copy of each task staged in an isolated temporary directory (outside any git repository containing `bench/graders/`) using `colo --memory --json` and `opencode run --standalone --auto --format json`.
- **Fair Token Normalization:**
  - OpenAI-style `usage` (Colosseum): `prompt_tokens` includes `cached_tokens`, so `uncached_input = prompt_tokens - cached_tokens`.
  - OpenCode v2 `step_finish.part.tokens`: `tokens.input` already excludes `tokens.cache.read`, so `total_prompt = tokens.input + tokens.cache.read` and `uncached_input = tokens.input`.
- **Pricing Reference Tiers (per 1M tokens):**
  - *DeepSeek-class:* \$0.28 uncached input / \$0.028 cached input / \$0.42 output.
  - *Sonnet-class:* \$3.00 uncached input / \$0.30 cached input / \$15.00 output.

### Re-running the Benchmark

Works on Linux, macOS, and Windows (Python 3 stdlib only):

```sh
python3 bench/run_bench.py --model deepseek-v4.1-flash
```

Optional flags: `--opencode-model <provider/model>`, `--colo <path>`, `--cc <compiler>`, `--tasks t1_lru_bugfix,t4_url_router`, `--keep-workspaces`.
