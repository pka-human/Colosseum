#include "packs.h"
#include "tools_internal.h"

static const char *validate_look(char **arg, GString *body, bool lenient) {
    (void)body;
    (void)lenient;
    if (!**arg) {
        return "&look requires 1 to 4 image paths or URLs";
    }
    return NULL;
}

static char *cmd_look(ToolContext *tc, const ProtocolProfile *prof, const Block *b,
                      const char **kind, void *ud) {
    (void)prof;
    (void)ud;
    return tools_exec_look(tc, b->argument ? b->argument : "", kind);
}

static char *vision_prompt_hook(const ProtocolProfile *p, PromptHookSlot slot, void *ud) {
    (void)ud;
    if (slot == PROMPT_SLOT_SECTION && profile_has_command(p, "look")) {
        if (p->vision == VISION_PROXY) {
            return g_strdup("# Vision\n- Use `&look <paths>` with a body asking what to "
                            "inspect.\n\n");
        }
        return g_strdup("# Vision\n- Use `&look <paths>` (one-line, no body) to inspect up to "
                        "4 images directly.\n\n");
    }
    return NULL;
}

static const ColoBuiltinPackDef vision_pack = {
    "vision",
    "Direct visual image inspection (&look)",
    PACK_VISION,
};

static const ColoBuiltinCmdDef vision_cmds[] = {
    {"look", "&look <path|url> [<path|url> ...] [detail=low|high]",
     "Inspect up to 4 images directly (one-line command, no body).", CMD_GROUP_ACTION, PACK_VISION,
     "vision", true, false,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_READ, .validate_fn = validate_look},
};

void colo_pack_vision_register(void) {
    profile_register_builtin_pack(&vision_pack, vision_cmds, G_N_ELEMENTS(vision_cmds));
    profile_register_pack_prompt_hook("vision", vision_prompt_hook, NULL);
    colo_packs_register_command("look", cmd_look, NULL);
}
