#pragma once
#include "tools.h"
#include <glib.h>
#include <stdbool.h>

typedef struct BrowserSession BrowserSession;

// Auto-detect a system Chromium-based browser executable (Edge, Chrome, Brave, Chromium).
// Honors COLOSSEUM_BROWSER env var if set. Caller frees with g_free().
char *browser_find_executable(void);

// Terminate any running browser subprocess, close WebSocket, and remove temp profile.
void browser_session_free(BrowserSession *bs);

// Execute `&browser <subcmd> ...` using the session stored lazily on `tc->browser`.
// Subcommands: open | shot | wait | snapshot | click | hover | select | type | key | scroll | back | forward | reload | resize | eval | js | console | status | close
char *browser_execute_command(ToolContext *tc, const char *argument, const char *body,
                              const char **kind);

// Returns true when both URLs are non-empty and match up to the first '#' fragment.
bool browser_urls_same_document(const char *a, const char *b);

// Test helper: attach an already-running loopback CDP WebSocket endpoint (ws://127.0.0.1:PORT/...)
// to `tc->browser` without spawning a system browser binary.
bool browser_attach_ws_for_test(ToolContext *tc, const char *ws_url, char **err_out);
