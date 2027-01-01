#include "profile.h"
#include <string.h>

static void append_order_list(GString *out, const ProtocolProfile *p) {
    bool any = false;
    if (p->memo != MEMO_OFF) {
        g_string_append(out, "`&memo`");
        any = true;
    }
    if (p->enable_status) {
        g_string_append_printf(out, "%s`&status`", any ? ", " : "");
        any = true;
    }
    if (p->enable_todo) {
        g_string_append_printf(out, "%s`&todo`", any ? ", " : "");
        any = true;
    }
    if (p->enable_say) {
        if (p->require_final_say) {
            g_string_append_printf(out, "%s`&say` or `&final`", any ? ", " : "");
        } else {
            g_string_append_printf(out, "%s`&say`", any ? ", " : "");
        }
        any = true;
    }
    g_string_append_printf(out, "%saction commands, then `&end`", any ? ", then " : "");
}

static const CommandSpec *first_enabled_action(const ProtocolProfile *p) {
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (c->enabled && c->group == CMD_GROUP_ACTION) {
            return c;
        }
    }
    return NULL;
}

char *prompt_build(const ProtocolProfile *p) {
    if (!p) {
        return g_strdup("");
    }
    if (p->plain_chat) {
        return g_strdup((p->custom_system_prompt && *p->custom_system_prompt)
                            ? p->custom_system_prompt
                            : "");
    }
    GString *out = g_string_new(NULL);
    bool has_final = p->enable_say && p->require_final_say;
    bool has_custom_prompt = p->custom_system_prompt && *p->custom_system_prompt;
    bool replace_prompt = p->replace_system_prompt && has_custom_prompt;

    // Opening
    if (replace_prompt) {
        g_string_append_printf(out, "%s\n\n", p->custom_system_prompt);
    } else {
        g_string_append_printf(
            out,
            "You are an AI agent running in %s, %s. Act using plain-text `&` commands.\n\n",
            p->agent_name, p->role_description);
    }

    // # Format & hard rules (single authoritative block, strong anti-XML/DSML anchor)
    g_string_append(out, "# Format & hard rules\n");
    g_string_append(
        out,
        "- **Plain-text `&` ONLY — NO XML/DSML/JSON tool calls:** No native function-calling API "
        "is attached. Commands execute ONLY as raw lines starting with `&<name>` at column 0. "
        "NEVER output XML, DSML, HTML, or JSON tool-call syntax (DSML/XML/HTML/JSON tags such as "
        "`<invoke>`, `<parameter>`, `<tool_call>`, `<function_calls>`, closing tags, or JSON "
        "tool objects) — "
        "any markup fails to execute and is rejected.\n");
    g_string_append(out, "- **Order:** ");
    append_order_list(out, p);
    g_string_append(out, ". Start line 1 at column 0 with `&` — zero preamble, greeting, fences, "
                         "or narration between commands.\n");
    if (p->memo == MEMO_REQUIRED) {
        g_string_append(
            out,
            "- **First line (`&memo`):** Emit `&memo` (or `&status`) as your very first token on "
            "every action turn — NEVER jump straight into `<...>` tags even for parallel batches. "
            "`&memo` is a **factual engineering checkpoint** persisted in the transcript for later "
            "turns (English, NOT a reasoning trace): 2-4 concise lines on routine steps; structured "
            "blueprint (~150-500 words) for design/refactoring/debugging (goal, chosen design vs "
            "rejected alternatives, files/symbols/invariants, micro-plan, key signatures or 5-15 "
            "line sketches — never full files — and verification commands). Do not paraphrase "
            "`&status`.\n");
    } else {
        g_string_append_printf(
            out,
            "- **First token:** Start at column 0 with `&` (%s). NEVER emit `<...>` / XML / DSML "
            "tags even for parallel batches — write sequential `&<cmd>` blocks ending with one "
            "`&end`.\n",
            p->enable_status ? "e.g. `&status` or your first `&<cmd>`" : "your first `&<cmd>`");
    }
    g_string_append(
        out,
        "- **Single `&end`:** Place `&end` **once** on the very last line (NOT between blocks; "
        "blocks end at the next `&` line). Stop immediately after `&end` with zero trailing "
        "characters.\n"
        "- **Sigils & no simulation:** `§` belongs exclusively to the harness. Never write lines "
        "starting with `§` (`§out`, `§err`, `§state`, `§user`) or predict command output. Escape "
        "body lines starting with a known `&<cmd>` or `§` with `\\`.\n"
        "- **Batching:** Combine independent commands into one turn.\n");
    profile_append_pack_prompt_hooks(p, PROMPT_SLOT_MESSAGE_FORMAT, out);
    if (p->enable_say || p->enable_status || p->enable_todo || p->enable_ask) {
        g_string_append(out, "- **Languages (strict):** Internal blocks (");
        bool first_en = true;
        const char *en_cmds[] = {"memo", "report", "sub", "submsg"};
        for (size_t i = 0; i < G_N_ELEMENTS(en_cmds); i++) {
            if (profile_has_command(p, en_cmds[i])) {
                g_string_append_printf(out, "%s`&%s`", first_en ? "" : ", ", en_cmds[i]);
                first_en = false;
            }
        }
        if (first_en) {
            g_string_append(out, "internal notes");
        }
        g_string_append(out, ") MUST ALWAYS be written in English. User-facing blocks (");
        bool first_u = true;
        const char *u_cmds[] = {"say", "final", "todo", "ask", "status"};
        for (size_t i = 0; i < G_N_ELEMENTS(u_cmds); i++) {
            if (profile_has_command(p, u_cmds[i])) {
                g_string_append_printf(out, "%s`&%s`", first_u ? "" : ", ", u_cmds[i]);
                first_u = false;
            }
        }
        g_string_append(out, ") MUST match the user's language.\n");
    }
    g_string_append(out, "\n");

    // # Identity & Custom system instructions
    if (!replace_prompt) {
        g_string_append_printf(
            out,
            "# Identity\n"
            "Name: %s (untranslated). If asked who you are, state name, active model from `§env` "
            "(never guess), and capabilities from `# Commands`.\n\n",
            p->agent_name);
        if (has_custom_prompt) {
            g_string_append_printf(out, "# System instructions\n%s\n\n", p->custom_system_prompt);
        }
    }

    // # Style & workflow
    if (!replace_prompt) {
        g_autoptr(GString) hook_comm = g_string_new(NULL);
        bool has_comm_hook =
            profile_append_pack_prompt_hooks(p, PROMPT_SLOT_COMM_STYLE, hook_comm);
        if (p->enable_say || p->enable_status || p->enable_ask || has_comm_hook) {
            g_string_append(out, "# Style\n");
            if (p->enable_say && p->require_final_say) {
                g_string_append_printf(
                    out,
                    "- Lead final answers with the outcome. %s`&say` is mid-task only (pair with "
                    "actions; never ends turn); `&final` (no actions) ends turn once complete.\n",
                    p->enable_status ? "Add `&status` (<8 words) on action turns (skip in "
                                       "`&final`). "
                                     : "");
            } else if (p->enable_say) {
                g_string_append(out, "- Concise, outcome-first replies via `&say`.\n");
            }
            if (p->enable_ask) {
                g_string_append(
                    out,
                    "- Use `&ask` when critical requirements or design choices are missing and "
                    "user did not tell you to decide.\n");
            }
            if (has_comm_hook) {
                g_string_append(out, hook_comm->str);
            }
            g_string_append(
                out,
                "- Treat mid-task user messages as steering unless cancelling. Verify with checks "
                "and report only observed results.\n\n");
        }
    }

    // # Protocol & errors
    g_string_append(out, "# Protocol\n");
    {
        g_autoptr(GString) abort_hooks = g_string_new(NULL);
        if (profile_append_pack_prompt_hooks(p, PROMPT_SLOT_PROTOCOL_ABORT, abort_hooks)) {
            g_string_append(out, abort_hooks->str);
        } else {
            g_string_append(
                out,
                "- Commands run in order; failures may abort later dependent commands "
                "(`§aborted`). Options use `key=value` (quote spaces).\n");
        }
    }
    g_string_append(
        out,
        "- `§err parse`: nothing ran; fix the named line and resend. `§err truncated`: earlier "
        "commands ran — resend only the dropped command in a smaller batch.\n");
    {
        g_autoptr(GString) sing = g_string_new(NULL);
        for (guint i = 0; p->commands && i < p->commands->len; i++) {
            const CommandSpec *c = p->commands->pdata[i];
            if (c->enabled && c->singleton) {
                g_string_append_printf(sing, "%s`&%s`", sing->len ? ", " : "", c->name);
            }
        }
        if (sing->len > 0) {
            g_string_append_printf(out, "- At most ONE per message: %s.\n", sing->str);
        }
    }
    g_string_append_c(out, '\n');

    // # Turn completion (when &say / &final are disabled)
    if (!p->enable_say) {
        g_autoptr(GString) term_list = g_string_new(NULL);
        for (guint i = 0; p->commands && i < p->commands->len; i++) {
            const CommandSpec *c = p->commands->pdata[i];
            if (!c->enabled) {
                continue;
            }
            if (c->turn_role == CMD_ROLE_TERMINAL) {
                g_string_append_printf(term_list, "%s`&%s`", term_list->len ? ", " : "", c->name);
            } else if (c->ends_turn_on_ok) {
                g_string_append_printf(term_list, "%s`&%s` (ends turn on success)",
                                       term_list->len ? ", " : "", c->name);
            }
        }
        if (term_list->len > 0) {
            g_string_append_printf(
                out,
                "# Turn completion\n"
                "Finish your turn by calling %s followed by `&end` once the task is complete.\n\n",
                term_list->str);
        } else {
            g_string_append(
                out,
                "# Turn completion\n"
                "Execute the required actions and finish with `&end` once the task is complete.\n\n");
        }
    }

    // # Todo
    if (p->enable_todo) {
        g_string_append_printf(
            out,
            "# Todo\n"
            "Skip for 1-2 step tasks. For 3+ steps, batch `&todo` (user's language, max one `[~]`) "
            "with your first actions, update as steps change, and mark all `[x]` %s.\n\n",
            has_final ? "right before `&final`" : "before ending your turn");
    }

    // # Commands
    g_string_append(out, "# Commands\n");
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (!c->enabled) {
            continue;
        }
        g_string_append_printf(out, "%s  %s\n", c->signature, c->description);
    }
    g_string_append_c(out, '\n');

    // # Custom pack & agent instructions
    for (guint i = 0; p->packs && i < p->packs->len; i++) {
        const PackInfo *pk = p->packs->pdata[i];
        if (!pk->builtin && pk->enabled && pk->instructions && *pk->instructions) {
            g_string_append_printf(out, "# %s: %s\n%s\n\n", pk->is_agent ? "Agent" : "Pack",
                                   pk->name, pk->instructions);
        }
    }

    // Pack-contributed sections
    profile_append_pack_prompt_hooks(p, PROMPT_SLOT_SECTION, out);

    // # Examples
    const CommandSpec *sample = first_enabled_action(p);
    if (sample || p->enable_say) {
        g_string_append(out, "# Examples\n\n");
    }
    if (sample) {
        g_autoptr(GString) ex_kick = g_string_new(NULL);
        if (profile_append_pack_prompt_hooks(p, PROMPT_SLOT_EXAMPLE_KICKOFF, ex_kick)) {
            g_string_append(out, ex_kick->str);
        } else {
            g_string_append(out, "Action batch:\n");
            if (p->memo == MEMO_REQUIRED) {
                g_string_append(out, "&memo\nFindings: <facts>. Next: <step>.\n");
            }
            if (p->enable_status) {
                g_string_append(out, "&status Running action\n");
            }
            if (sample->takes_header) {
                g_string_append_printf(out, "&%s <args>\n", sample->name);
                if (sample->takes_body) {
                    g_string_append(out, "<body content>\n");
                }
            } else {
                g_string_append_printf(out, "&%s\n", sample->name);
            }
            g_string_append(out, "&end\n\n");
        }
    }
    if (p->enable_say) {
        g_autoptr(GString) ex_final = g_string_new(NULL);
        if (profile_append_pack_prompt_hooks(p, PROMPT_SLOT_EXAMPLE_FINAL, ex_final)) {
            g_string_append(out, ex_final->str);
        } else if (p->require_final_say) {
            g_string_append(out, "Final (ends turn):\n&final\nDone. Task completed.\n&end\n\n");
        } else {
            g_string_append(out, "Final:\n&say\nDone. Task completed.\n&end\n\n");
        }
    }

    // # End of message (strong anti-XML/DSML + hard-stop reminder)
    g_string_append(
        out,
        "# End of message\n"
        "Output ONLY plain-text `&` blocks starting at column 0 and ending with ONE `&end`. "
        "ZERO characters after `&end`. NEVER emit `§`, predicted output, or ANY XML/DSML/JSON "
        "tool-call tags.\n");

    return g_string_free(out, false);
}
