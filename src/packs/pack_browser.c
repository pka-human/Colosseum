#include "browser.h"
#include "packs.h"

static char *cmd_browser(ToolContext *tc, const ProtocolProfile *prof, const Block *b,
                         const char **kind, void *ud) {
    (void)prof;
    (void)ud;
    return browser_execute_command(tc, b->argument ? b->argument : "",
                                   b->body ? b->body->str : "", kind);
}

static char *browser_prompt_hook(const ProtocolProfile *p, PromptHookSlot slot, void *ud) {
    (void)ud;
    if (slot == PROMPT_SLOT_SECTION && profile_has_command(p, "browser")) {
        bool has_look = profile_has_command(p, "look");
        bool has_skills = profile_has_command(p, "skill");
        return g_strdup_printf(
            "# Browser\n"
            "- **Built-in browser (`&browser`):** Headless system Edge/Chrome/Chromium over CDP "
            "(zero Node/Playwright) with a full JS console (`eval`/`js`), auto-wait, save-only "
            "`shot` (%s), and automatic cleanup.%s\n\n",
            has_look ? "pair with `&look <path>` to inspect visually" : "saves PNGs to disk",
            has_skills ? " Load `&skill browser` before first use for exact subcommands, flags, "
                         "and JS console recipes."
                       : "");
    }
    return NULL;
}

static const ColoBuiltinPackDef browser_pack = {
    "browser",
    "Built-in headless browser via system Edge/Chrome/Chromium CDP (&browser)",
    PACK_BROWSER,
};

static const ColoBuiltinCmdDef browser_cmds[] = {
    {"browser",
     "&browser <open|shot|wait|snapshot|click|hover|select|type|key|scroll|back|forward|reload|"
     "resize|eval|js|console|status|close> [args]",
     "Built-in zero-dependency headless Edge/Chrome/Chromium CDP browser with JS console "
     "(`eval`/`js`), auto-wait, screenshots (`shot` saves PNG to disk), and auto-cleanup.",
     CMD_GROUP_ACTION, PACK_BROWSER, "browser", true, true,
     .turn_role = CMD_ROLE_ACTION, .effect_flags = CMD_EFFECT_EXEC_OTHER},
};

void colo_pack_browser_register(void) {
    profile_register_builtin_pack(&browser_pack, browser_cmds, G_N_ELEMENTS(browser_cmds));
    profile_register_pack_prompt_hook("browser", browser_prompt_hook, NULL);
    colo_packs_register_command("browser", cmd_browser, NULL);
}
