#include "ui.h"
#include <string.h>

// Adapted from the ambiguous edit in §10.4 of the Colosseum v4 specification.
// These are display events, not protocol input. Nothing here is dispatched or journaled.
static Event example[] = {
    {"user",
     "Set the default API rate limit to 60 requests per minute. Document it and add a test.", 1},
    {"say", "I’ll find the settings class and check how defaults are tested.", 2},
    {"status", "Locating the configuration", 2},
    {"todo",
     "[~] Locate settings\n[ ] Set the default\n[ ] Document the limit\n[ ] Verify with tests", 2},
    {"command", "&read src/config.py:10-12", 2},
    {"out",
     "read src/config.py lines=10-12/52\n10\tclass Settings:\n11\t    ENV = 'production'\n12\t    "
     "DEBUG = False",
     2},
    {"command", "&read tests/test_config.py", 2},
    {"out",
     "read tests/test_config.py lines=1-4/4\n1\tfrom src.config import Settings\n2\t\n3\tdef "
     "test_debug_default():\n4\t    assert Settings.DEBUG is False",
     2},
    {"status", "Adding the rate-limit default", 3},
    {"todo",
     "[x] Locate settings\n[~] Set the default\n[ ] Document the limit\n[ ] Verify with tests", 3},
    {"command",
     "&edit src/config.py\n&search\n    DEBUG = False\n&replace\n    DEBUG = False\n    "
     "RATE_LIMIT_PER_MIN = 60",
     3},
    {"err", "edit ambiguous: two matches in src/config.py (lines 12 and 48); no changes applied",
     3},
    {"say", "That edit matched twice. I’ll check the second class before changing either default.",
     4},
    {"status", "Comparing the matching settings", 4},
    {"command", "&read src/config.py:46-48", 4},
    {"out",
     "read src/config.py lines=46-48/52\n46\tclass WorkerSettings:\n47\t    QUEUE = 'jobs'\n48\t   "
     " DEBUG = False",
     4},
    {"say", "The second match is WorkerSettings. Only the API settings need the new limit.", 5},
    {"status", "Applying the scoped edit", 5},
    {"command",
     "&edit src/config.py\n&search\nclass Settings:\n    ENV = 'production'\n    DEBUG = "
     "False\n&replace\nclass Settings:\n    ENV = 'production'\n    DEBUG = False\n    "
     "RATE_LIMIT_PER_MIN = 60",
     5},
    {"out", "edit src/config.py: one match, one line added", 5},
    {"diff",
     "diff --git a/src/config.py b/src/config.py\n--- a/src/config.py\n+++ b/src/config.py\n@@ "
     "-10,3 +10,4 @@\n class Settings:\n     ENV = 'production'\n     DEBUG = False\n+    "
     "RATE_LIMIT_PER_MIN = 60",
     5},
    {"status", "Documenting the new default", 6},
    {"todo",
     "[x] Locate settings\n[x] Set the default\n[~] Document the limit\n[ ] Verify with tests", 6},
    {"command",
     "&write docs/limits.md\n# API limits\n\nThe default API limit is 60 requests per minute.", 6},
    {"out", "write docs/limits.md: created, 3 lines", 6},
    {"status", "Adding a regression test", 7},
    {"todo",
     "[x] Locate settings\n[x] Set the default\n[x] Document the limit\n[~] Verify with tests", 7},
    {"command",
     "&edit tests/test_config.py\n&search\n    assert Settings.DEBUG is False\n&replace\n    "
     "assert Settings.DEBUG is False\n\n\ndef test_default_rate_limit():\n    assert "
     "Settings.RATE_LIMIT_PER_MIN == 60",
     7},
    {"out", "edit tests/test_config.py: added test_default_rate_limit", 7},
    {"status", "Running the configuration tests", 8},
    {"command", "&bash 60\npytest -q tests/test_config.py", 8},
    {"out", "bash (exit 0, 0.12s):\n..  [100%]\n2 passed in 0.12s", 8},
    {"say",
     "The API default is 60 requests per minute. WorkerSettings is unchanged. The docs and "
     "regression test are in place; both config tests passed.",
     9},
    {"status", "Review complete", 9},
    {"todo",
     "[x] Locate settings\n[x] Set the default\n[x] Document the limit\n[x] Verify with tests", 9},
};
const int demo_step_count = 9;
const char *demo_latest(int step, const char *kind) {
    for (int i = G_N_ELEMENTS(example) - 1; i >= 0; i--) {
        if (example[i].turn <= step && !strcmp(example[i].kind, kind)) {
            return example[i].body;
        }
    }
    return "";
}
GPtrArray *demo_events(int step, bool details) {
    GPtrArray *result = g_ptr_array_new();
    for (guint i = 0; i < G_N_ELEMENTS(example); i++) {
        Event *e = &example[i];
        if (e->turn > step) {
            break;
        }
        if (!details ||
            (e->turn == step && (!strcmp(e->kind, "command") || !strcmp(e->kind, "out") ||
                                 !strcmp(e->kind, "err") || !strcmp(e->kind, "diff")))) {
            g_ptr_array_add(result, e);
        }
    }
    return result;
}
