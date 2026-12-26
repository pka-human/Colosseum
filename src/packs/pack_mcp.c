#include "mcp.h"
#include "packs.h"

static char *cmd_mcp(ToolContext *tc, const ProtocolProfile *prof, const Block *b,
                     const char **kind, void *ud) {
    (void)prof;
    (void)ud;
    return mcp_execute_command(tc, b->argument ? b->argument : "", b->body ? b->body->str : "",
                               kind);
}

static char *mcp_prompt_hook(const ProtocolProfile *p, PromptHookSlot slot, void *ud) {
    (void)ud;
    if (slot == PROMPT_SLOT_SECTION && profile_has_command(p, "mcp")) {
        g_autofree char *sum = mcp_prompt_summary();
        if (sum && *sum) {
            return g_strdup_printf("# MCP Servers\n%s\n\n", sum);
        }
    }
    return NULL;
}

static const ColoBuiltinPackDef mcp_pack = {
    "mcp",
    "Model Context Protocol servers (&mcp list, tools, call, resources, prompts)",
    PACK_MCP,
};

static const ColoBuiltinCmdDef mcp_cmds[] = {
    {"mcp",
     "&mcp list | tools <srv> [q] | call <srv> <tool> | resources <srv> | read <srv> <uri> | "
     "prompts <srv> | prompt <srv> <name>",
     "Query and invoke configured MCP servers. For call/prompt, put JSON arguments object in body.",
     CMD_GROUP_ACTION, PACK_MCP, "mcp", true, true,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_EXEC_OTHER},
};

void colo_pack_mcp_register(void) {
    profile_register_builtin_pack(&mcp_pack, mcp_cmds, G_N_ELEMENTS(mcp_cmds));
    profile_register_pack_prompt_hook("mcp", mcp_prompt_hook, NULL);
    colo_packs_register_command("mcp", cmd_mcp, NULL);
}
