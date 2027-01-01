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
    "Core protocol blocks (&memo, &status, &todo, &say, &final, &ask, &end)",
    PACK_CORE,
};

static const ColoBuiltinCmdDef dialog_cmds[] = {
    {"memo", "&memo",
     "English engineering checkpoint for later turns (NOT a reasoning trace). 2-4 lines routine; "
     "structured blueprint (~150-500 words) for design/debug.",
     CMD_GROUP_MEMO, PACK_CORE, "core", false, true,
     .turn_role = CMD_ROLE_PASSIVE, .singleton = true},
    {"status", "&status <≤8 words>",
     "Live progress label (user's language).",
     CMD_GROUP_STATUS, PACK_CORE, "core", true, false,
     .turn_role = CMD_ROLE_PASSIVE, .singleton = true, .allow_order_flex = true,
     .partial_preview = true, .validate_fn = validate_status},
    {"todo", "&todo",
     "Full replacement checklist: [ ], [~] (max 1), or [x] per line (no bullets).",
     CMD_GROUP_TODO, PACK_CORE, "core", false, true,
     .turn_role = CMD_ROLE_PASSIVE, .singleton = true, .allow_order_flex = true,
     .validate_fn = validate_todo},
    {"say", "&say",
     "Mid-task GFM Markdown note (pair with actions; does NOT end turn).",
     CMD_GROUP_SAY, PACK_CORE, "core", false, true,
     .turn_role = CMD_ROLE_PASSIVE, .hoist_before_action = true, .partial_preview = true},
    {"final", "&final",
     "Final GFM Markdown answer (no actions; ENDS turn).",
     CMD_GROUP_SAY, PACK_CORE, "core", false, true,
     .turn_role = CMD_ROLE_TERMINAL, .singleton = true, .hoist_before_action = true,
     .partial_preview = true},
    {"ask", "&ask <question> [multi]",
     "Body: 2-5 `label | explanation` options (first=recommended). Put last before &end (max 4).",
     CMD_GROUP_ASK, PACK_CORE, "core", true, true,
     .turn_role = CMD_ROLE_PAUSE, .effect_flags = CMD_EFFECT_NO_SUBAGENT,
     .validate_fn = validate_ask},
    {"end", "&end", "Mandatory last line. No body. Stop immediately.",
     CMD_GROUP_END, PACK_CORE, "core", false, false,
     .turn_role = CMD_ROLE_END, .singleton = true},
};

void colo_pack_dialog_register(void) {
    profile_register_builtin_pack(&dialog_pack, dialog_cmds, G_N_ELEMENTS(dialog_cmds));
}
