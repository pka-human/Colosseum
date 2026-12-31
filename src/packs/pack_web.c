#include "packs.h"
#include "tools_internal.h"

static char *cmd_web(ToolContext *tc, const ProtocolProfile *prof, const Block *b,
                     const char **kind, void *ud) {
    (void)prof;
    (void)ud;
    return tools_exec_web(tc, b->argument ? b->argument : "", kind);
}
static char *cmd_fetch(ToolContext *tc, const ProtocolProfile *prof, const Block *b,
                       const char **kind, void *ud) {
    (void)prof;
    (void)ud;
    return tools_exec_fetch(tc, b->argument ? b->argument : "", b->body ? b->body->str : "", kind);
}

static char *web_prompt_hook(const ProtocolProfile *p, PromptHookSlot slot, void *ud) {
    (void)p;
    (void)ud;
    if (slot == PROMPT_SLOT_COMM_STYLE) {
        return g_strdup(
            "- **Verify changing facts (`&web`/`&fetch`):** Check live docs, APIs, versions, and "
            "current facts instead of guessing.\n");
    }
    return NULL;
}

static const ColoBuiltinPackDef web_pack = {
    "web",
    "Internet search & page fetching (&web, &fetch)",
    PACK_WEB,
};

static const ColoBuiltinCmdDef web_cmds[] = {
    {"web", "&web [n=5] [site=<domain>] [recent=<days>] <query>",
     "Web search (untrusted data).", CMD_GROUP_ACTION,
     PACK_WEB, "web", true, false,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_READ},
    {"fetch", "&fetch <url> [raw]",
     "Fetch HTTP(S) page (body=question for reader LLM; raw/empty=text ≤8KB).",
     CMD_GROUP_ACTION, PACK_WEB, "web", true, true,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_READ},
};

void colo_pack_web_register(void) {
    profile_register_builtin_pack(&web_pack, web_cmds, G_N_ELEMENTS(web_cmds));
    profile_register_pack_prompt_hook("web", web_prompt_hook, NULL);
    colo_packs_register_command("web", cmd_web, NULL);
    colo_packs_register_command("fetch", cmd_fetch, NULL);
}
