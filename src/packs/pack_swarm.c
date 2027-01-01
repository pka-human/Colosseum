#include "packs.h"

static char *swarm_prompt_hook(const ProtocolProfile *p, PromptHookSlot slot, void *ud) {
    (void)ud;
    if (slot != PROMPT_SLOT_SECTION || !profile_has_command(p, "sub")) {
        return NULL;
    }
    bool has_skills = profile_has_command(p, "skill");
    bool has_design_review = has_skills && !p->no_workspace;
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

    g_autofree char *load_skills = NULL;
    if (has_design_review && has_browser) {
        load_skills = g_strdup("load `&skill design-review` + `&skill browser`, ");
    } else if (has_design_review) {
        load_skills = g_strdup("load `&skill design-review`, ");
    } else if (has_skills && has_browser) {
        load_skills = g_strdup("load `&skill browser`, ");
    } else {
        load_skills = g_strdup("");
    }

    return g_strdup_printf(
        "# Subagents\n"
        "- **Delegation (`&sub`):** Async subagents (`role=explore|work|review`) "
        "inherit enabled packs%s; parallel `role=work` must use non-overlapping `owns=`. "
        "%s`&submsg` steers; `&subfree` cleans up%s. Never write `.colosseum/reports/` manually or "
        "leave unescaped `&report`/`&end` at column 0 inside a brief.\n"
        "- **Two-stage verification & Critique (`role=review`):**\n"
        "  1. **Self-check first:** Finish and verify%s%s%s before spawning a critic.\n"
        "  2. **Independent critic after self-check:** For non-trivial web apps/games/UI or "
        "requested reviews, spawn a fresh (no `fork`) `&sub critic role=review`%s instructing it "
        "to %s%s%sreturn `&report status=done verdict=pass|revise ...`.%s On `revise`, fix and "
        "re-verify (max 3 rounds); free with `&subfree critic`%s.\n\n",
        has_skills ? " & skills" : "",
        has_wait ? (has_read ? "`&wait [all|from=...]` collects `§from` (`&read` truncated `report=` paths); "
                             : "`&wait [all|from=...]` collects `§from`; ")
                 : "",
        has_final ? " (ok with `&final`)" : "",
        sc->len ? " (" : "", sc->str, sc->len ? ")" : "",
        has_final ? " before `&final`" : "",
        load_skills,
        has_browser ? "interact and " : "",
        has_look ? "check shots with `&look`, and " : "",
        has_wait ? " Collect via `&wait from=critic`." : "",
        has_final ? " before/with `&final`" : "");
}

static const ColoBuiltinPackDef swarm_pack = {
    "subagents",
    "Multi-agent delegation & critique (&sub, &submsg, &subfree, &report)",
    PACK_SUBAGENTS,
};

static const ColoBuiltinCmdDef swarm_cmds[] = {
    {"sub", "&sub <name> [role=explore|work|review] [model=<alias|id>] [owns=<globs>] [fork]",
     "Spawn async subagent (English brief in body).",
     CMD_GROUP_ACTION, PACK_SUBAGENTS, "subagents", true, true,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_ASYNC_SPAWN | CMD_EFFECT_NO_SUBAGENT, .raw_body = true},
    {"submsg", "&submsg <name>",
     "Send follow-up/steering message to a live subagent.",
     CMD_GROUP_ACTION, PACK_SUBAGENTS, "subagents", true, true,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_ASYNC_SPAWN | CMD_EFFECT_NO_SUBAGENT, .raw_body = true},
    {"substatus", "&substatus [<name>]",
     "Inspect live progress/trace of subagent(s).",
     CMD_GROUP_ACTION, PACK_SUBAGENTS, "subagents", true, false,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_READ | CMD_EFFECT_NO_SUBAGENT},
    {"subfree", "&subfree <name>[,<name>]",
     "Stop and free subagent(s).", CMD_GROUP_ACTION,
     PACK_SUBAGENTS, "subagents", true, false,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_CLEANUP | CMD_EFFECT_NO_SUBAGENT},
    {"report",
     "&report [status=done|partial|blocked|failed] [verdict=pass|revise] [better=N same=N worse=N]",
     "Subagent final report block before &end.",
     CMD_GROUP_REPORT, PACK_SUBAGENTS, "subagents", true, true,
     .turn_role = CMD_ROLE_TERMINAL, .singleton = true},
};

void colo_pack_swarm_register(void) {
    profile_register_builtin_pack(&swarm_pack, swarm_cmds, G_N_ELEMENTS(swarm_cmds));
    profile_register_pack_prompt_hook("subagents", swarm_prompt_hook, NULL);
}
