# `colo-core` — Standalone Protocol & Agent-Loop Library

`colo-core` is Colosseum's minimal, embeddable C23 library implementing:

- The plain-text `&` / `§` Colosseum protocol parser, completion gate, and sigil escaper (`tools_escape_sigils`)
- Declarative command metadata (`turn_role`, `ends_turn_on_ok`, `singleton`, `raw_body`, `effect_flags`) and turn-end policies (`TURN_END_AUTO`, `TERMINAL_CMD`, `NO_ACTIONS`, `SINGLE_STEP`, `allow_empty_end`, `no_workspace`)
- Composable blank-slate profiles (`&end` only by default) and dynamic system prompt composition
- The multi-step agent loop with KV-cache epoch stability, cooperative cancellation/yield hooks, grouped mid-turn steering queue, and smart batch abort
- **Optional** built-in OpenAI / Anthropic / Google Gemini SSE streaming client and live ETag-cached `models.dev` metadata fetcher (enabled by default; disable with `-DCOLO_CORE_WITH_LLM=OFF`)

It contains **zero** built-in tool packs, **zero** SQLite, **zero** LuaJIT, **zero** MCP, **zero** browser CDP, **zero** Gladius, and **zero** workspace/snapshot dependencies.

---

## Architecture Layering

```text
colo-core         (shared by default; optional static; optional -DCOLO_CORE_WITH_LLM=OFF)
  ├── colo-packs       (9 built-in C packs, tools, LuaJIT addons, MCP, browser, workspace, snapshot)
  │     └── colo-runtime     (SQLite session store, Gladius backend, full Agent orchestrator)
  │           ├── colo-server      (headless HTTP/SSE/stdio/daemon API server)
  │           └── colo-runtime-ui  (AI Builder, 30 themes, updater, embedded Web UI assets)
  │                 └── colo       (full CLI + OpenTUI terminal UI + Web UI)
```

---

## Build Options

| CMake Option | Default | Effect |
| --- | --- | --- |
| `COLO_CORE_SHARED` | `ON` | Build `libcolocore.{so,dylib,dll}` (`OFF` builds static `libcolocore.a`). |
| `COLO_CORE_WITH_LLM` | `ON` | Include built-in OpenAI/Anthropic/Google HTTP/SSE client and `models.dev` cache (`libcurl` + `json-glib`). |
| `COLO_ONLY_CORE` | `OFF` | Build only `colo-core`, `colo-core.pc`, and core unit/ABI tests (required when `COLO_CORE_WITH_LLM=OFF`). |

### Build Standalone `colo-core`

```sh
# Shared library WITH built-in LLM HTTP client (default releases)
cmake -S . -B build-core -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCOLO_ONLY_CORE=ON -DCOLO_CORE_SHARED=ON -DCOLO_CORE_WITH_LLM=ON
cmake --build build-core --parallel
ctest --test-dir build-core --output-on-failure

# Static bare-protocol core WITHOUT networking (only GLib required)
cmake -S . -B build-core-nonet -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCOLO_ONLY_CORE=ON -DCOLO_CORE_SHARED=OFF -DCOLO_CORE_WITH_LLM=OFF
cmake --build build-core-nonet --parallel
ctest --test-dir build-core-nonet --output-on-failure
```

After installing with `cmake --install build-core --prefix /usr/local`, consumers can compile with `pkg-config`:

```sh
cc app.c $(pkg-config --cflags --libs colo-core) -o app
```

### Prebuilt Release Archives

Each GitHub Release publishes standalone `libcolocore` archives (built with `COLO_CORE_WITH_LLM=ON`, `include/colo-core.h`, relocatable `lib/pkgconfig/colo-core.pc`, and bundled runtime dependencies — no `opentui`, `cmark`, `sqlite3`, or `luajit`):

- `libcolocore-<tag>-linux-x64.tar.gz`
- `libcolocore-<tag>-linux-arm64.tar.gz`
- `libcolocore-<tag>-macos-arm64.tar.gz`
- `libcolocore-<tag>-windows-x64.zip`

The shared `colo-core.pc` is relocatable (`prefix=${pcfiledir}/../..`) and requires no host `glib-2.0`/`libcurl`/`json-glib` `.pc` files for shared consumers.

---

## Public C ABI (`include/colo-core.h`)

`include/colo-core.h` is **GLib-free** and includes only `<stdbool.h>`, `<stddef.h>`, and `<stdint.h>`. All types are opaque (`ColoProfile`, `ColoBatch`, `ColoToolContext`, `ColoEngine`), and strings crossing the DLL boundary use `colo_strdup()` / `colo_free()`.

### Minimal Custom Agent Example

```c
#include <colo-core.h>
#include <stdio.h>
#include <string.h>

static char *on_tool(const ColoBlockView *blk, ColoToolContext *ctx,
                     bool *is_error_out, void *userdata) {
    (void)ctx;
    (void)userdata;
    if (strcmp(blk->name, "lookup_order") == 0) {
        *is_error_out = false;
        return colo_strdup("order #42: shipped yesterday");
    }
    if (strcmp(blk->name, "reply_user") == 0) {
        printf("BOT -> USER: %s\n", blk->body);
        *is_error_out = false;
        return colo_strdup("delivered");
    }
    *is_error_out = true;
    return colo_strdup("unknown command");
}

int main(void) {
    ColoProfile *prof = colo_profile_new("SupportBot", "a customer support bot");
    colo_profile_set_turn_control(prof, COLO_TURN_END_TERMINAL_CMD, false, true);

    colo_profile_add_command(prof, "lookup_order", "&lookup_order <id>",
                             "Fetch order status.", true, false);
    colo_profile_set_command_control(prof, "lookup_order", COLO_ROLE_ACTION,
                                     false, false, false, COLO_EFFECT_READ);

    colo_profile_add_command(prof, "reply_user", "&reply_user <id>",
                             "Send final reply to the customer.", true, true);
    colo_profile_set_command_control(prof, "reply_user", COLO_ROLE_ACTION,
                                     true /* ends_turn_on_ok */, false, false,
                                     COLO_EFFECT_EXEC_OTHER);

    ColoHttpLlmConfig llm_cfg = {
        .base_url = "https://api.openai.com/v1",
        .api_key = "sk-...",
        .model = "gpt-4.1-mini",
    };
    ColoTransport tr;
    if (!colo_transport_http_init(&llm_cfg, &tr)) {
        fprintf(stderr, "HTTP LLM support not compiled in or invalid config\n");
        colo_profile_free(prof);
        return 1;
    }

    ColoEngine *eng = colo_engine_new(prof, &tr, on_tool, NULL);
    colo_engine_set_env_header(eng, "§env\nchannel: webchat");

    ColoOutcome res = colo_engine_run_user(eng, "Where is order #42?", NULL);
    printf("outcome=%d\n", (int)res);

    colo_engine_free(eng);
    colo_profile_free(prof);
    return 0;
}
```

### Turn Control Primitives

- **`COLO_ROLE_ACTION` + `ends_turn_on_ok = true`:** Ends the turn automatically when the action succeeds (e.g. `&reply_user`), without requiring an extra LLM call for `&final`. If the tool returns an error, the loop continues so the model can recover.
- **`COLO_ROLE_TERMINAL`:** Standalone turn terminator (e.g. `&done`, `&final`, `&report`).
- **`COLO_ROLE_PAUSE`:** Pauses the loop and returns `COLO_RESULT_PAUSED` (resume via `colo_engine_resume_pause()`).
- **`COLO_TURN_END_NO_ACTIONS` + `allow_empty_end = true`:** Ends when the model emits no action commands (or bare `&end`).
- **`colo_engine_queue_push()`:** Thread-safe mid-turn steering queue; flips `colo_tool_ctx_should_yield(ctx)` to `true` and groups queued messages into a single `§user` block in the next harness reply.
