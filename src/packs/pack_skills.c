#include "packs.h"
#include "tools_internal.h"

static char *cmd_digest(ToolContext *tc, const ProtocolProfile *prof, const Block *b,
                        const char **kind, void *ud) {
    (void)prof;
    (void)ud;
    return tools_exec_digest(tc, b->argument ? b->argument : "", b->body ? b->body->str : "", kind);
}
static char *cmd_skill(ToolContext *tc, const ProtocolProfile *prof, const Block *b,
                       const char **kind, void *ud) {
    (void)ud;
    return tools_exec_skill(tc, prof, b->argument ? b->argument : "", kind);
}

static char *skills_prompt_hook(const ProtocolProfile *p, PromptHookSlot slot, void *ud) {
    (void)ud;
    if (slot != PROMPT_SLOT_SECTION || !profile_has_command(p, "skill")) {
        return NULL;
    }
    GString *out = g_string_new(
        "# Skills\n- Load a matching skill from `§env` with `&skill <name>` first.\n");
    if (profile_has_command(p, "skill_save") || profile_has_command(p, "pack_save") ||
        profile_has_command(p, "agent_save") || profile_has_command(p, "mcp_save")) {
        g_string_append(
            out,
            "- **Self-authoring:** To create or update your own skills, packs, agents, or MCP "
            "servers, load `&skill colosseum-authoring` first (documents `&skill_save`, "
            "`&pack_save`, `&pack_enable`, `&agent_save`, `&mcp_save`, `&mcp_enable`, formats, "
            "and OS config paths). Packs and MCP servers can be enabled live; agents are saved "
            "only and must be activated by the user (`/agent`).\n");
    }
    g_string_append_c(out, '\n');
    return g_string_free(out, false);
}

static const ColoBuiltinPackDef skills_pack = {
    "skills",
    "Reusable skills, self-authoring commands & log digestion (&skill, &skill_save, "
    "&pack_save, &agent_save, &mcp_save, &mcp_enable, &digest)",
    PACK_SKILLS,
};

static const ColoBuiltinCmdDef skills_cmds[] = {
    {"digest", "&digest <path> [n=<lines>]",
     "Body: question about any long log or text file. Reads up to n lines (default 2000, max "
     "10000) via an auxiliary reader LLM with verified L<num> citations (falls back to head/tail 20 "
     "lines).",
     CMD_GROUP_ACTION, PACK_SKILLS, "skills", true, true,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_READ},
    {"skill", "&skill <name>", "Load a matching skill listed in §env (once per epoch).",
     CMD_GROUP_ACTION, PACK_SKILLS, "skills", true, false,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_READ},
    {"skill_save", "&skill_save <name> [scope=global|workspace]",
     "Save a SKILL.md (YAML frontmatter + Markdown); load colosseum-authoring first.",
     CMD_GROUP_ACTION, PACK_SKILLS, "skills", true, true,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_MUTATE | CMD_EFFECT_NO_SUBAGENT | CMD_EFFECT_SELF_AUTHOR},
    {"skill_delete", "&skill_delete <name> [scope=global|workspace]",
     "Delete a global or workspace skill.",
     CMD_GROUP_ACTION, PACK_SKILLS, "skills", true, false,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_MUTATE | CMD_EFFECT_NO_SUBAGENT | CMD_EFFECT_SELF_AUTHOR},
    {"pack_save",
     "&pack_save <name> [scope=global|workspace] [format=ini|lua] [enable=true|false]",
     "Validate and save a custom .ini/.lua pack; load colosseum-authoring first.",
     CMD_GROUP_ACTION, PACK_SKILLS, "skills", true, true,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_MUTATE | CMD_EFFECT_NO_SUBAGENT | CMD_EFFECT_SELF_AUTHOR},
    {"pack_enable", "&pack_enable list | <name> [off]",
     "List packs or toggle an installed custom pack live (built-in/agents rejected).",
     CMD_GROUP_ACTION, PACK_SKILLS, "skills", true, false,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_MUTATE | CMD_EFFECT_NO_SUBAGENT | CMD_EFFECT_SELF_AUTHOR},
    {"agent_save", "&agent_save <name> [scope=global|workspace] [format=ini|lua]",
     "Save an agent manifest only (activated by user via /agent); load colosseum-authoring first.",
     CMD_GROUP_ACTION, PACK_SKILLS, "skills", true, true,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_MUTATE | CMD_EFFECT_NO_SUBAGENT | CMD_EFFECT_SELF_AUTHOR},
    {"mcp_save", "&mcp_save <name> [scope=global|workspace] [enable=true|false]",
     "Save and reload an MCP server JSON config; load colosseum-authoring first.",
     CMD_GROUP_ACTION, PACK_SKILLS, "skills", true, true,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_MUTATE | CMD_EFFECT_NO_SUBAGENT | CMD_EFFECT_SELF_AUTHOR},
    {"mcp_enable", "&mcp_enable <name> [off]",
     "Toggle an installed MCP server live in this workspace.",
     CMD_GROUP_ACTION, PACK_SKILLS, "skills", true, false,
     .turn_role = CMD_ROLE_ACTION,
     .effect_flags = CMD_EFFECT_MUTATE | CMD_EFFECT_NO_SUBAGENT | CMD_EFFECT_SELF_AUTHOR},
};

void colo_pack_skills_register(void) {
    profile_register_builtin_pack(&skills_pack, skills_cmds, G_N_ELEMENTS(skills_cmds));
    profile_register_pack_prompt_hook("skills", skills_prompt_hook, NULL);
    colo_packs_register_command("digest", cmd_digest, NULL);
    colo_packs_register_command("skill", cmd_skill, NULL);
}
