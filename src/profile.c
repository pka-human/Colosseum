#include "profile.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    const char *name;
    const char *signature;
    const char *description;
    CmdGroup group;
    unsigned pack;
    bool takes_header;
    bool takes_body;
} BuiltinCmd;

static const BuiltinCmd builtins[] = {
    {"thoughts", "&thoughts", "Brief private reasoning (English, max 100 words).",
     CMD_GROUP_THOUGHTS, PACK_CORE, false, true},
    {"status", "&status <at most 8 words>", "Live progress indicator shown to the user. Skip in final report.",
     CMD_GROUP_STATUS, PACK_CORE, true, false},
    {"plan", "&plan", "Short concrete plan (English). Send at kickoff of non-trivial tasks and when it changes.",
     CMD_GROUP_PLAN, PACK_CORE, false, true},
    {"todo", "&todo", "Body: one item per line starting with [ ], [~], or [x] (no - or * bullet). Send full list.",
     CMD_GROUP_TODO, PACK_CORE, false, true},
    {"say", "&say", "Message to the user. Always before action commands; required in final turn when enabled.",
     CMD_GROUP_SAY, PACK_CORE, false, true},
    {"read", "&read <path>[:<from>-<to>]", "Read a file with line numbers, or list a directory.",
     CMD_GROUP_ACTION, PACK_FS, true, false},
    {"find", "&find <glob> [in=<dir>] [n=100] [ignored]", "Find paths by glob, sorted.",
     CMD_GROUP_ACTION, PACK_FS, true, false},
    {"grep", "&grep <path> [n=100] [ctx=0] [mode=lines|files|count] [glob=<g>] [ci] [lit]",
     "Body: pattern. Start with mode=files.", CMD_GROUP_ACTION, PACK_FS, true, true},
    {"write", "&write <path>", "Body: full file (auto-creates parent dirs). For new files, or existing files already read/written in this session.",
     CMD_GROUP_ACTION, PACK_FS, true, true},
    {"edit", "&edit <path> [all]", "Body: one or more &search / &replace pairs (exact match; unique unless all).",
     CMD_GROUP_ACTION, PACK_FS, true, true},
    {"patch", "&patch <path>", "Body: unified diff patch for an existing file.",
     CMD_GROUP_ACTION, PACK_FS, true, true},
    {"mv", "&mv <src> <dst>", "Move or rename a path.",
     CMD_GROUP_ACTION, PACK_FS, true, false},
    {"rm", "&rm <path>", "Move a file to trash (no recursive directory delete).",
     CMD_GROUP_ACTION, PACK_FS, true, false},
    {"bash", "&bash <timeout-sec> [cwd=<dir>] [n=<lines>]",
     "Body: shell script. No TTY/stdin; cd does not persist (use cwd=).", CMD_GROUP_ACTION, PACK_EXEC, true, true},
    {"bg", "&bg <name> [t=<sec>] [ready=\"<substring>\"] [wait=<sec>]",
     "Body: script. Start background process; stop with &bgkill.", CMD_GROUP_ACTION, PACK_EXEC, true, true},
    {"bglog", "&bglog <name> [n=50] [new]", "Tail of a background process log.",
     CMD_GROUP_ACTION, PACK_EXEC, true, false},
    {"bgkill", "&bgkill <name>", "Stop a background process.",
     CMD_GROUP_ACTION, PACK_EXEC, true, false},
    {"timer", "&timer <sec|ISO8601> [label]", "Set a timer (&timer off <label> cancels).",
     CMD_GROUP_ACTION, PACK_EXEC, true, false},
    {"wait", "&wait [t=<sec>]", "Wait for subagents, background processes, or timers.",
     CMD_GROUP_ACTION, PACK_EXEC, true, false},
    {"web", "&web [n=5] [site=<domain>] [recent=<days>] <query>", "Web search results (titles and URLs).",
     CMD_GROUP_ACTION, PACK_WEB, true, false},
    {"fetch", "&fetch <url>", "Body: what to extract.",
     CMD_GROUP_ACTION, PACK_WEB, true, true},
    {"look", "&look <path|url> [<path|url> ...] [detail=low|high]",
     "Inspect up to 4 images directly (one-line command, no body).", CMD_GROUP_ACTION, PACK_VISION, true, false},
    {"digest", "&digest <path> [n=<lines>]", "Body: question about a long log.",
     CMD_GROUP_ACTION, PACK_SKILLS, true, true},
    {"skill", "&skill <name>", "Load a matching skill listed in §env (once per epoch).",
     CMD_GROUP_ACTION, PACK_SKILLS, true, false},
    {"handover", "&handover", "Compact handover summary when requested by §compact.",
     CMD_GROUP_ACTION, PACK_SKILLS, false, true},
    {"ask", "&ask <question> [multi]",
     "Body: 2-5 options as label | explanation (first = recommended). Last command before &end.",
     CMD_GROUP_ASK, PACK_CORE, true, true},
    {"sub", "&sub <name> [role=explore|work|review] [model=<alias>] [owns=<globs>] [fork]",
     "Body: self-contained brief.", CMD_GROUP_ACTION, PACK_SUBAGENTS, true, true},
    {"submsg", "&submsg <name>", "Body: message to a live subagent.",
     CMD_GROUP_ACTION, PACK_SUBAGENTS, true, true},
    {"subfree", "&subfree <name>[,<name>]", "Free or cancel subagents.",
     CMD_GROUP_ACTION, PACK_SUBAGENTS, true, false},
    {"report", "&report [status=done|partial|blocked|failed] [verdict=pass|revise] [better=N same=N worse=N]",
     "Last block of a subagent's final message before &end.", CMD_GROUP_REPORT, PACK_SUBAGENTS, true, true},
    {"end", "&end", "Mandatory last line of every message. No body. Stop immediately after it.",
     CMD_GROUP_END, PACK_CORE, false, false},
};

static void cmd_free(gpointer data) {
    CommandSpec *c = data;
    g_free(c->name);
    g_free(c->signature);
    g_free(c->description);
    g_free(c);
}

static CommandSpec *find_mut(ProtocolProfile *p, const char *name) {
    for (guint i = 0; i < p->commands->len; i++) {
        CommandSpec *c = p->commands->pdata[i];
        if (g_str_equal(c->name, name)) {
            return c;
        }
    }
    return NULL;
}

static ProtocolProfile *alloc_base(const char *name, const char *role) {
    ProtocolProfile *p = g_new0(ProtocolProfile, 1);
    p->agent_name = g_strdup(name && *name ? name : "Colosseum");
    p->role_description = g_strdup(role && *role ? role : "a coding agent harness");
    p->commands = g_ptr_array_new_with_free_func(cmd_free);
    for (size_t i = 0; i < G_N_ELEMENTS(builtins); i++) {
        CommandSpec *c = g_new0(CommandSpec, 1);
        c->name = g_strdup(builtins[i].name);
        c->signature = g_strdup(builtins[i].signature);
        c->description = g_strdup(builtins[i].description);
        c->group = builtins[i].group;
        c->pack = builtins[i].pack;
        c->takes_header = builtins[i].takes_header;
        c->takes_body = builtins[i].takes_body;
        c->enabled = false;
        g_ptr_array_add(p->commands, c);
    }
    return p;
}

static void sync_flags(ProtocolProfile *p) {
    CommandSpec *c;
    if ((c = find_mut(p, "thoughts"))) {
        c->enabled = p->thoughts != THOUGHTS_OFF;
    }
    if ((c = find_mut(p, "status"))) {
        c->enabled = p->enable_status;
    }
    if ((c = find_mut(p, "say"))) {
        c->enabled = p->enable_say;
    }
    if (!p->enable_say) {
        p->require_final_say = false;
    }
    if ((c = find_mut(p, "plan"))) {
        c->enabled = p->enable_plan;
    }
    if ((c = find_mut(p, "todo"))) {
        c->enabled = p->enable_todo;
    }
    if ((c = find_mut(p, "ask"))) {
        c->enabled = p->enable_ask;
    }
    if ((c = find_mut(p, "look"))) {
        if (p->vision == VISION_NONE) {
            c->enabled = false;
        } else if (p->vision == VISION_PROXY) {
            c->takes_body = true;
            g_free(c->description);
            c->description = g_strdup("Body: what to check or compare (up to 4 images, via vision proxy).");
        } else {
            c->takes_body = false;
            g_free(c->description);
            c->description = g_strdup("Inspect up to 4 images directly (one-line command, no body).");
        }
    }
    if ((c = find_mut(p, "end"))) {
        c->enabled = true;
    }
}

ProtocolProfile *profile_new_default(void) {
    ProtocolProfile *p = alloc_base("Colosseum", "a coding agent harness");
    p->thoughts = THOUGHTS_OFF;
    p->enable_status = true;
    p->enable_say = true;
    p->require_final_say = true;
    p->enable_plan = true;
    p->enable_todo = true;
    p->enable_ask = true;
    p->enable_scratch = true;
    p->vision = VISION_NATIVE;
    p->parse_mode = PARSE_LENIENT;
    p->end_required = true;
    p->warn_trailing = true;
    profile_set_packs(p, PACK_ALL);
    // Keep patch off by default in prompt unless explicitly enabled (edit/write preferred).
    profile_set_command_enabled(p, "patch", false);
    return p;
}

ProtocolProfile *profile_new_local(void) {
    ProtocolProfile *p = alloc_base("Colosseum", "a local protocol workbench");
    p->thoughts = THOUGHTS_OPTIONAL;
    p->enable_status = true;
    p->enable_say = true;
    p->require_final_say = false;
    p->enable_plan = true;
    p->enable_todo = true;
    p->enable_ask = true;
    p->enable_scratch = true;
    p->vision = VISION_NONE;
    p->parse_mode = PARSE_STRICT;
    p->end_required = false;
    p->warn_trailing = false;
    const char *local_cmds[] = {"thoughts", "status", "plan", "todo", "say", "read", "ask", "end"};
    for (size_t i = 0; i < G_N_ELEMENTS(local_cmds); i++) {
        CommandSpec *c = find_mut(p, local_cmds[i]);
        if (c) {
            c->enabled = true;
        }
    }
    return p;
}

ProtocolProfile *profile_new_minimal(const char *agent_name, const char *role_description) {
    ProtocolProfile *p = alloc_base(agent_name, role_description ? role_description : "an AI agent");
    p->thoughts = THOUGHTS_OFF;
    p->enable_status = false;
    p->enable_say = false;
    p->require_final_say = false;
    p->enable_plan = false;
    p->enable_todo = false;
    p->enable_ask = false;
    p->enable_scratch = false;
    p->vision = VISION_NONE;
    p->parse_mode = PARSE_LENIENT;
    p->end_required = true;
    p->warn_trailing = true;
    sync_flags(p);
    return p;
}

void profile_free(ProtocolProfile *p) {
    if (!p) {
        return;
    }
    g_free(p->agent_name);
    g_free(p->role_description);
    g_ptr_array_unref(p->commands);
    g_free(p);
}

void profile_set_identity(ProtocolProfile *p, const char *name, const char *role) {
    if (name && *name) {
        g_free(p->agent_name);
        p->agent_name = g_strdup(name);
    }
    if (role && *role) {
        g_free(p->role_description);
        p->role_description = g_strdup(role);
    }
}

void profile_set_packs(ProtocolProfile *p, unsigned pack_mask) {
    for (guint i = 0; i < p->commands->len; i++) {
        CommandSpec *c = p->commands->pdata[i];
        if (!c->custom) {
            c->enabled = (c->pack & pack_mask) != 0;
        }
    }
    if (!(pack_mask & PACK_CORE)) {
        p->thoughts = THOUGHTS_OFF;
        p->enable_status = false;
        p->enable_say = false;
        p->require_final_say = false;
        p->enable_plan = false;
        p->enable_todo = false;
        p->enable_ask = false;
    }
    if (!(pack_mask & PACK_VISION)) {
        p->vision = VISION_NONE;
    } else if (p->vision == VISION_NONE) {
        p->vision = VISION_NATIVE;
    }
    sync_flags(p);
}

bool profile_set_command_enabled(ProtocolProfile *p, const char *name, bool enabled) {
    CommandSpec *c = find_mut(p, name);
    if (!c) {
        return false;
    }
    if (g_str_equal(name, "thoughts")) {
        p->thoughts = enabled ? THOUGHTS_REQUIRED : THOUGHTS_OFF;
    } else if (g_str_equal(name, "status")) {
        p->enable_status = enabled;
    } else if (g_str_equal(name, "say")) {
        p->enable_say = enabled;
        if (!enabled) {
            p->require_final_say = false;
        }
    } else if (g_str_equal(name, "plan")) {
        p->enable_plan = enabled;
    } else if (g_str_equal(name, "todo")) {
        p->enable_todo = enabled;
    } else if (g_str_equal(name, "ask")) {
        p->enable_ask = enabled;
    } else if (g_str_equal(name, "look")) {
        p->vision = enabled ? (p->vision == VISION_NONE ? VISION_NATIVE : p->vision) : VISION_NONE;
    }
    c->enabled = enabled;
    if (g_str_equal(name, "end")) {
        c->enabled = true;
    }
    return true;
}

void profile_set_thoughts(ProtocolProfile *p, ThoughtsMode mode) {
    p->thoughts = mode;
    sync_flags(p);
}

void profile_set_status(ProtocolProfile *p, bool enabled) {
    p->enable_status = enabled;
    sync_flags(p);
}

void profile_set_say(ProtocolProfile *p, bool enabled, bool require_final) {
    p->enable_say = enabled;
    p->require_final_say = enabled && require_final;
    sync_flags(p);
}

void profile_set_plan(ProtocolProfile *p, bool enabled) {
    p->enable_plan = enabled;
    sync_flags(p);
}

void profile_set_todo(ProtocolProfile *p, bool enabled) {
    p->enable_todo = enabled;
    sync_flags(p);
}

void profile_set_vision(ProtocolProfile *p, VisionMode mode) {
    p->vision = mode;
    CommandSpec *c = find_mut(p, "look");
    if (c) {
        c->enabled = mode != VISION_NONE;
    }
    sync_flags(p);
}

void profile_add_custom_command(ProtocolProfile *p, const char *name, const char *signature,
                                const char *description, bool takes_header, bool takes_body) {
    if (!name || !*name) {
        return;
    }
    CommandSpec *existing = find_mut(p, name);
    if (existing) {
        g_free(existing->signature);
        g_free(existing->description);
        existing->signature = g_strdup(signature && *signature ? signature : name);
        existing->description = g_strdup(description ? description : "");
        existing->takes_header = takes_header;
        existing->takes_body = takes_body;
        existing->enabled = true;
        existing->custom = true;
        return;
    }
    CommandSpec *c = g_new0(CommandSpec, 1);
    c->name = g_strdup(name);
    c->signature = g_strdup(signature && *signature ? signature : name);
    c->description = g_strdup(description ? description : "");
    c->group = CMD_GROUP_ACTION;
    c->pack = 0;
    c->takes_header = takes_header;
    c->takes_body = takes_body;
    c->enabled = true;
    c->custom = true;
    // Insert right before &end so &end stays last in command listing.
    if (p->commands->len > 0) {
        g_ptr_array_insert(p->commands, (gint)p->commands->len - 1, c);
    } else {
        g_ptr_array_add(p->commands, c);
    }
}

const CommandSpec *profile_find_command(const ProtocolProfile *p, const char *name, size_t len) {
    if (!p || !name || !len) {
        return NULL;
    }
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (strlen(c->name) == len && !memcmp(c->name, name, len)) {
            return c;
        }
    }
    return NULL;
}

bool profile_has_command(const ProtocolProfile *p, const char *name) {
    const CommandSpec *c = profile_find_command(p, name, strlen(name));
    return c && c->enabled;
}

bool profile_has_pack_enabled(const ProtocolProfile *p, unsigned pack) {
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (c->enabled && (c->pack & pack)) {
            return true;
        }
    }
    return false;
}

unsigned profile_parse_pack_list(const char *csv, bool *ok) {
    if (ok) {
        *ok = true;
    }
    if (!csv || !*csv) {
        return 0;
    }
    unsigned mask = 0;
    g_auto(GStrv) parts = g_strsplit(csv, ",", -1);
    for (char **it = parts; *it; it++) {
        char *s = g_strstrip(*it);
        if (!*s || g_str_equal(s, "none")) {
            continue;
        }
        if (g_str_equal(s, "all")) {
            mask |= PACK_ALL;
        } else if (g_str_equal(s, "core")) {
            mask |= PACK_CORE;
        } else if (g_str_equal(s, "fs")) {
            mask |= PACK_FS;
        } else if (g_str_equal(s, "exec")) {
            mask |= PACK_EXEC;
        } else if (g_str_equal(s, "web")) {
            mask |= PACK_WEB;
        } else if (g_str_equal(s, "vision")) {
            mask |= PACK_VISION;
        } else if (g_str_equal(s, "subagents")) {
            mask |= PACK_SUBAGENTS;
        } else if (g_str_equal(s, "skills")) {
            mask |= PACK_SKILLS;
        } else if (ok) {
            *ok = false;
        }
    }
    return mask;
}

bool profile_load_file(ProtocolProfile *p, const char *path, char *err, size_t err_size) {
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_autoptr(GError) gerr = NULL;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &gerr)) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", gerr->message);
        }
        return false;
    }
    if (g_key_file_has_group(kf, "profile")) {
        g_autofree char *name = g_key_file_get_string(kf, "profile", "name", NULL);
        g_autofree char *role = g_key_file_get_string(kf, "profile", "role", NULL);
        profile_set_identity(p, name, role);

        g_autofree char *packs = g_key_file_get_string(kf, "profile", "packs", NULL);
        if (packs) {
            bool ok = true;
            unsigned mask = profile_parse_pack_list(packs, &ok);
            if (!ok) {
                if (err && err_size) {
                    snprintf(err, err_size, "unknown pack in packs=%s", packs);
                }
                return false;
            }
            profile_set_packs(p, mask);
        }

        g_autofree char *thoughts = g_key_file_get_string(kf, "profile", "thoughts", NULL);
        if (thoughts) {
            if (g_str_equal(thoughts, "off")) {
                profile_set_thoughts(p, THOUGHTS_OFF);
            } else if (g_str_equal(thoughts, "optional")) {
                profile_set_thoughts(p, THOUGHTS_OPTIONAL);
            } else if (g_str_equal(thoughts, "required")) {
                profile_set_thoughts(p, THOUGHTS_REQUIRED);
            }
        }
        if (g_key_file_has_key(kf, "profile", "status", NULL)) {
            profile_set_status(p, g_key_file_get_boolean(kf, "profile", "status", NULL));
        }
        if (g_key_file_has_key(kf, "profile", "say", NULL)) {
            bool say_on = g_key_file_get_boolean(kf, "profile", "say", NULL);
            bool req = g_key_file_has_key(kf, "profile", "require_final_say", NULL)
                           ? g_key_file_get_boolean(kf, "profile", "require_final_say", NULL)
                           : say_on;
            profile_set_say(p, say_on, req);
        } else if (g_key_file_has_key(kf, "profile", "require_final_say", NULL)) {
            profile_set_say(p, p->enable_say,
                            g_key_file_get_boolean(kf, "profile", "require_final_say", NULL));
        }
        if (g_key_file_has_key(kf, "profile", "plan", NULL)) {
            profile_set_plan(p, g_key_file_get_boolean(kf, "profile", "plan", NULL));
        }
        if (g_key_file_has_key(kf, "profile", "todo", NULL)) {
            profile_set_todo(p, g_key_file_get_boolean(kf, "profile", "todo", NULL));
        }
        if (g_key_file_has_key(kf, "profile", "ask", NULL)) {
            profile_set_command_enabled(p, "ask", g_key_file_get_boolean(kf, "profile", "ask", NULL));
        }
        if (g_key_file_has_key(kf, "profile", "scratch", NULL)) {
            p->enable_scratch = g_key_file_get_boolean(kf, "profile", "scratch", NULL);
        }
        g_autofree char *vision = g_key_file_get_string(kf, "profile", "vision", NULL);
        if (vision) {
            if (g_str_equal(vision, "native")) {
                profile_set_vision(p, VISION_NATIVE);
            } else if (g_str_equal(vision, "proxy")) {
                profile_set_vision(p, VISION_PROXY);
            } else if (g_str_equal(vision, "none")) {
                profile_set_vision(p, VISION_NONE);
            }
        }
        g_autofree char *pm = g_key_file_get_string(kf, "profile", "parse", NULL);
        if (pm) {
            p->parse_mode = g_str_equal(pm, "strict") ? PARSE_STRICT : PARSE_LENIENT;
        }
        g_autofree char *disable = g_key_file_get_string(kf, "profile", "disable", NULL);
        if (disable) {
            g_auto(GStrv) parts = g_strsplit(disable, ",", -1);
            for (char **it = parts; *it; it++) {
                char *s = g_strstrip(*it);
                if (*s) {
                    profile_set_command_enabled(p, s, false);
                }
            }
        }
        g_autofree char *enable = g_key_file_get_string(kf, "profile", "enable", NULL);
        if (enable) {
            g_auto(GStrv) parts = g_strsplit(enable, ",", -1);
            for (char **it = parts; *it; it++) {
                char *s = g_strstrip(*it);
                if (*s) {
                    profile_set_command_enabled(p, s, true);
                }
            }
        }
    }
    // Custom commands: [command.<name>]
    g_auto(GStrv) groups = g_key_file_get_groups(kf, NULL);
    for (char **g = groups; groups && *g; g++) {
        if (!g_str_has_prefix(*g, "command.")) {
            continue;
        }
        const char *cname = *g + strlen("command.");
        if (!*cname) {
            continue;
        }
        g_autofree char *sig = g_key_file_get_string(kf, *g, "signature", NULL);
        g_autofree char *desc = g_key_file_get_string(kf, *g, "description", NULL);
        bool hdr = g_key_file_has_key(kf, *g, "header", NULL)
                       ? g_key_file_get_boolean(kf, *g, "header", NULL)
                       : true;
        bool body = g_key_file_has_key(kf, *g, "body", NULL)
                        ? g_key_file_get_boolean(kf, *g, "body", NULL)
                        : false;
        profile_add_custom_command(p, cname, sig, desc, hdr, body);
    }
    return true;
}
