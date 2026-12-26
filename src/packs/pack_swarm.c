#include "packs.h"

static char *swarm_prompt_hook(const ProtocolProfile *p, PromptHookSlot slot, void *ud) {
    (void)ud;
    if (slot != PROMPT_SLOT_SECTION) {
        return NULL;
    }
    bool has_skills = profile_has_command(p, "skill");
    bool has_wait = profile_has_command(p, "wait");
    bool has_read = profile_has_command(p, "read");
    bool has_final = p->enable_say && p->require_final_say;
    bool has_exec = profile_has_pack_enabled(p, PACK_EXEC);
    bool has_fs = profile_has_pack_enabled(p, PACK_FS);
    bool has_browser = profile_has_command(p, "browser");
    bool has_look = profile_has_command(p, "look");

    g_autoptr(GString) sc = g_string_new(NULL);
    if (has_exec || has_fs) {
        g_string_append(sc, "build/tests");
    }
    if (has_browser) {
        g_string_append_printf(
            sc, "%slive `&browser` open + click/key interaction + console/network check",
            sc->len ? ", " : "");
        if (has_look) {
            g_string_append(sc, " + desktop/mobile `&browser shot` paired with `&look`");
        } else {
            g_string_append(sc, " + desktop/mobile `&browser shot`");
        }
    }

    return g_strdup_printf(
        "# Subagents\n"
        "- **Subagents (`&sub`):** Delegate independent exploration (`role=explore`), parallel "
        "edits (`role=work owns=<globs>`), or independent critique (`role=review`, no `fork`) with "
        "a self-contained English brief. Subagents (`depth = 1`) inherit your enabled packs%s "
        "(respecting disabled packs), share the workspace filesystem (so parallel `role=work` "
        "must use non-overlapping `owns=`), and cannot spawn nested subagents. %s`&submsg` to "
        "follow up, and `&subfree <name1>,<name2>` to free finished subagents once no longer "
        "needed%s. Subagents already know protocol syntax and `&report` — put all findings "
        "directly inside the `&report` body (never empty, never write `.colosseum/reports/` "
        "manually) and do not put unescaped `&report` or `&end` lines at column 0 inside a `&sub` "
        "brief.\n"
        "- **Two-stage verification & Critique (`role=review`):**\n"
        "  1. **Self-check first:** Before delegating to a critic, finish implementing and verify "
        "the work yourself%s%s%s, and fix every obvious defect yourself. Never send untested work "
        "to a critic.\n"
        "  2. **Independent critic after self-check:** For any non-trivial user-facing web app, "
        "browser game, UI/frontend build or redesign, or when a review is requested, spawn a "
        "**fresh** (no `fork`) independent critic (`&sub critic role=review`)%s. Give it a "
        "self-contained English brief with the user's goal, exact URL/file path (or launch "
        "command), what you already tested, and instruct it to %s%s%sreturn `&report status=done "
        "verdict=pass|revise ...`.%s If `verdict=revise`, fix the concrete defects/design issues "
        "found, re-verify, and optionally run another critic round (max 3 rounds per turn). Clean "
        "up with `&subfree critic`%s.\n\n",
        has_skills ? " & skills" : "",
        has_wait ? (has_read ? "Use `&wait [all|from=a,b]` to collect `§from` reports (use "
                               "`&read` on the saved `report=` path if truncated), "
                             : "Use `&wait [all|from=a,b]` to collect `§from` reports, ")
                 : "Use ",
        has_final ? " (may be paired with `&final`)" : "",
        sc->len ? " (" : "", sc->str, sc->len ? ")" : "",
        has_final ? " **before** `&final`" : "",
        has_skills ? (has_browser ? "load `&skill design-review` (plus `&skill browser` for live "
                                    "web/UI/game testing), "
                                  : "load `&skill design-review`, ")
                   : "",
        has_browser ? "actively interact with the rendered app and " : "",
        has_look ? "inspect screenshots with `&look`, and " : "",
        has_wait ? " Collect the verdict with `&wait from=critic`." : "",
        has_final ? " before or alongside `&final`" : "");
}

static const ColoBuiltinPackDef swarm_pack = {
    "subagents",
    "Multi-agent delegation & critique (&sub, &submsg, &subfree, &report)",
    PACK_SUBAGENTS,
};

static const ColoBuiltinCmdDef swarm_cmds[] = {
    {"sub", "&sub <name> [role=explore|work|review] [model=<alias|id>] [owns=<globs>] [fork]",
     "Body: self-contained English brief. Spawns async subagent and returns immediately (returns "
     "§from report asynchronously). fork inherits conversation context; model= accepts a model ID "
     "or role alias (main/explore/work/review); owns= restricts writable globs for role=work.",
     CMD_GROUP_ACTION, PACK_SUBAGENTS, "subagents", true, true,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_ASYNC_SPAWN | CMD_EFFECT_NO_SUBAGENT, .raw_body = true},
    {"submsg", "&submsg <name>",
     "Body: follow-up/steering message to a live subagent. If it is currently working, the message "
     "is queued and delivered on its very next harness reply (and holds premature &report); if "
     "idle, resumes it asynchronously. Returns reply asynchronously.",
     CMD_GROUP_ACTION, PACK_SUBAGENTS, "subagents", true, true,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_ASYNC_SPAWN | CMD_EFFECT_NO_SUBAGENT, .raw_body = true},
    {"substatus", "&substatus [<name>]",
     "Inspect live progress, changed files, turns, tokens, and recent trace steps of running or "
     "recent subagents without stopping or waiting on them.",
     CMD_GROUP_ACTION, PACK_SUBAGENTS, "subagents", true, false,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_READ | CMD_EFFECT_NO_SUBAGENT},
    {"subfree", "&subfree <name>[,<name>]",
     "Stop any active work and release subagent(s) to free resources.", CMD_GROUP_ACTION,
     PACK_SUBAGENTS, "subagents", true, false,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_CLEANUP | CMD_EFFECT_NO_SUBAGENT},
    {"report",
     "&report [status=done|partial|blocked|failed] [verdict=pass|revise] [better=N same=N worse=N]",
     "Last block of a subagent's final message before &end. Body: full findings. For role=review, "
     "set verdict= and optional comparison counts (better/same/worse vs previous round).",
     CMD_GROUP_REPORT, PACK_SUBAGENTS, "subagents", true, true,
     .turn_role = CMD_ROLE_TERMINAL, .singleton = true},
};

void colo_pack_swarm_register(void) {
    profile_register_builtin_pack(&swarm_pack, swarm_cmds, G_N_ELEMENTS(swarm_cmds));
    profile_register_pack_prompt_hook("subagents", swarm_prompt_hook, NULL);
}
