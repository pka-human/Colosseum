#include "packs.h"
#include <string.h>

static bool valid_todo_body(GString *body, bool lenient) {
    g_auto(GStrv) lines = g_strsplit(body->str, "\n", -1);
    GString *cleaned = lenient ? g_string_new(NULL) : NULL;
    int active = 0;
    for (char **p = lines; *p; p++) {
        char *line = *p;
        if (!*line) {
            if (cleaned) {
                g_string_append_c(cleaned, '\n');
            }
            continue;
        }
        if (lenient && (g_str_has_prefix(line, "- [") || g_str_has_prefix(line, "* ["))) {
            line += 2;
        }
        if (g_str_has_prefix(line, "[~] ")) {
            active++;
        } else if (!g_str_has_prefix(line, "[x] ") && !g_str_has_prefix(line, "[ ] ")) {
            if (cleaned) {
                g_string_free(cleaned, true);
            }
            return false;
        }
        if (!line[4]) {
            if (cleaned) {
                g_string_free(cleaned, true);
            }
            return false;
        }
        if (cleaned) {
            if (cleaned->len) {
                g_string_append_c(cleaned, '\n');
            }
            g_string_append(cleaned, line);
        }
    }
    if (cleaned) {
        g_string_assign(body, cleaned->str);
        g_string_free(cleaned, true);
    }
    return active <= 1;
}

static const char *validate_status(char **arg, GString *body, bool lenient) {
    (void)lenient;
    if (!**arg || body->len) {
        return "&status takes one line of text";
    }
    return NULL;
}

static const char *validate_todo(char **arg, GString *body, bool lenient) {
    (void)arg;
    if (!valid_todo_body(body, lenient)) {
        return "expected [ ], [~], or [x]; only one item may be active";
    }
    return NULL;
}

static const char *validate_ask(char **arg, GString *body, bool lenient) {
    (void)lenient;
    g_auto(GStrv) options = g_strsplit(body->str, "\n", -1);
    guint count = g_strv_length(options);
    if (!**arg || count < 2 || count > 5) {
        return "&ask needs a question and 2–5 options";
    }
    for (guint i = 0; i < count; i++) {
        options[i][strcspn(options[i], "|")] = 0;
        if (!*g_strstrip(options[i])) {
            return "empty &ask option";
        }
    }
    return NULL;
}

static const ColoBuiltinPackDef dialog_pack = {
    "core",
    "Core protocol blocks (&thoughts, &status, &plan, &todo, &say, &ask, &end)",
    PACK_CORE,
};

static const ColoBuiltinCmdDef dialog_cmds[] = {
    {"thoughts", "&thoughts",
     "Persistent working notes visible across turns (ALWAYS English regardless of user language; "
     "up to ~250 words when designing/"
     "debugging; concise on trivial steps). Record findings (symbols/files/constraints), "
     "decisions & why alternatives were rejected, and the next step — never just repeat &status.",
     CMD_GROUP_THOUGHTS, PACK_CORE, "core", false, true,
     .turn_role = CMD_ROLE_PASSIVE, .singleton = true},
    {"status", "&status <at most 8 words>",
     "Live progress indicator shown to the user (at most one per message; skip in final report).",
     CMD_GROUP_STATUS, PACK_CORE, "core", true, false,
     .turn_role = CMD_ROLE_PASSIVE, .singleton = true, .allow_order_flex = true,
     .partial_preview = true, .validate_fn = validate_status},
    {"plan", "&plan",
     "Detailed technical execution plan for the agent (ALWAYS English). Send at kickoff of "
     "non-trivial "
     "tasks and update when scope changes.",
     CMD_GROUP_PLAN, PACK_CORE, "core", false, true,
     .turn_role = CMD_ROLE_PASSIVE, .singleton = true},
    {"todo", "&todo",
     "Body: full replacement task list, one item per line starting with [ ] (pending), [~] "
     "(in progress, max one), or [x] (done) — no - or * bullets.",
     CMD_GROUP_TODO, PACK_CORE, "core", false, true,
     .turn_role = CMD_ROLE_PASSIVE, .singleton = true, .allow_order_flex = true,
     .validate_fn = validate_todo},
    {"say", "&say",
     "Mid-task message to the user while continuing work (full GFM Markdown). Does NOT end your "
     "turn — pair with action commands. Never use &say to finish; use &final for the final reply.",
     CMD_GROUP_SAY, PACK_CORE, "core", false, true,
     .turn_role = CMD_ROLE_PASSIVE, .hoist_before_action = true, .partial_preview = true},
    {"final", "&final",
     "Final answer / report to the user (full GFM Markdown) that ENDS your turn. Use only once "
     "the entire user request is complete (with no action commands), followed by &end.",
     CMD_GROUP_SAY, PACK_CORE, "core", false, true,
     .turn_role = CMD_ROLE_TERMINAL, .singleton = true, .hoist_before_action = true,
     .partial_preview = true},
    {"ask", "&ask <question> [multi]",
     "Body: 2-5 options as label | explanation (first = recommended). Pass multi to allow "
     "selecting multiple options. User may pick option(s) or reply with free text. Questions "
     "must come last, right before &end (up to 4 per message, shown one at a time).",
     CMD_GROUP_ASK, PACK_CORE, "core", true, true,
     .turn_role = CMD_ROLE_PAUSE, .effect_flags = CMD_EFFECT_NO_SUBAGENT,
     .validate_fn = validate_ask},
    {"end", "&end", "Mandatory last line of every message. No body. Stop immediately after it.",
     CMD_GROUP_END, PACK_CORE, "core", false, false,
     .turn_role = CMD_ROLE_END, .singleton = true},
};

void colo_pack_dialog_register(void) {
    profile_register_builtin_pack(&dialog_pack, dialog_cmds, G_N_ELEMENTS(dialog_cmds));
}
