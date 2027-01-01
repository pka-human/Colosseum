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

static char *trim_nonempty_dup(const char *text) {
    if (!text) {
        return NULL;
    }
    char *copy = g_strdup(text);
    g_strstrip(copy);
    if (!*copy) {
        g_free(copy);
        return NULL;
    }
    return copy;
}

static void append_trimmed_block(GString *dst, const char *text) {
    g_autofree char *trimmed = trim_nonempty_dup(text);
    if (trimmed) {
        g_string_append_printf(dst, "%s\n\n", trimmed);
    }
}

static void append_trimmed_lines(GString *dst, const char *text) {
    g_autofree char *trimmed = trim_nonempty_dup(text);
    if (trimmed) {
        g_string_append_printf(dst, "%s\n", trimmed);
    }
}

static char *resolve_pack_prompt_text(const ProtocolProfile *p, const PackInfo *pk,
                                      LuaPackPromptField field, const char *static_val,
                                      bool has_lua) {
    if (!pk) {
        return NULL;
    }
    if (has_lua) {
        g_autofree char *dyn = profile_eval_lua_pack_prompt(p, pk, field);
        return trim_nonempty_dup(dyn);
    }
    return trim_nonempty_dup(static_val);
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
    bool has_final = p->enable_say && p->require_final_say;
    bool has_custom_prompt = p->custom_system_prompt && *p->custom_system_prompt;
    bool replace_prompt = p->replace_system_prompt && has_custom_prompt;

    const PackInfo *active_agent_pk = NULL;
    if (!p->is_subagent && p->active_agent && *p->active_agent) {
        const PackInfo *pk = profile_find_pack(p, p->active_agent);
        if (pk && !pk->builtin && pk->is_agent && pk->enabled) {
            active_agent_pk = pk;
        }
    }

    g_autoptr(GString) opening = g_string_new(NULL);
    g_autoptr(GString) format_rules = g_string_new(NULL);
    g_autoptr(GString) identity = g_string_new(NULL);
    g_autoptr(GString) protocol_rules = g_string_new(NULL);
    g_autoptr(GString) commands = g_string_new(NULL);
    g_autoptr(GString) sections = g_string_new(NULL);
    g_autoptr(GString) examples = g_string_new(NULL);
    g_autoptr(GString) end_of_message = g_string_new(NULL);
    g_autoptr(GHashTable) pack_sections =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);

    // 1. Opening
    if (replace_prompt) {
        g_string_append_printf(opening, "%s\n\n", p->custom_system_prompt);
    } else {
        g_string_append_printf(
            opening,
            "You are an AI agent running in %s, %s. Act using plain-text `&` commands.\n\n",
            p->agent_name, p->role_description);
    }

    // 2. # Format & hard rules (single authoritative block, strong anti-XML/DSML anchor)
    g_string_append(format_rules, "# Format & hard rules\n");
    g_string_append(
        format_rules,
        "- **Plain-text `&` ONLY — NO XML/DSML/JSON tool calls:** No native function-calling API "
        "is attached. Commands execute ONLY as raw lines starting with `&<name>` at column 0. "
        "NEVER output XML, DSML, HTML, or JSON tool-call syntax (DSML/XML/HTML/JSON tags such as "
        "`<invoke>`, `<parameter>`, `<tool_call>`, `<function_calls>`, closing tags, or JSON "
        "tool objects) — "
        "any markup fails to execute and is rejected.\n");
    g_string_append(format_rules, "- **Order:** ");
    append_order_list(format_rules, p);
    g_string_append(format_rules,
                    ". Start line 1 at column 0 with `&` — zero preamble, greeting, fences, "
                    "or narration between commands.\n");
    if (p->memo == MEMO_REQUIRED) {
        g_string_append(
            format_rules,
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
            format_rules,
            "- **First token:** Start at column 0 with `&` (%s). NEVER emit `<...>` / XML / DSML "
            "tags even for parallel batches — write sequential `&<cmd>` blocks ending with one "
            "`&end`.\n",
            p->enable_status ? "e.g. `&status` or your first `&<cmd>`" : "your first `&<cmd>`");
    }
    g_string_append(
        format_rules,
        "- **Single `&end`:** Place `&end` **once** on the very last line (NOT between blocks; "
        "blocks end at the next `&` line). Stop immediately after `&end` with zero trailing "
        "characters.\n"
        "- **Sigils & no simulation:** `§` belongs exclusively to the harness. Never write lines "
        "starting with `§` (`§out`, `§err`, `§state`, `§user`) or predict command output. Escape "
        "body lines starting with a known `&<cmd>` or `§` with `\\`.\n"
        "- **Batching:** Combine independent commands into one turn.\n");
    profile_append_pack_prompt_hooks(p, PROMPT_SLOT_MESSAGE_FORMAT, format_rules);
    if (p->enable_say || p->enable_status || p->enable_todo || p->enable_ask) {
        g_string_append(format_rules, "- **Languages (strict):** Internal blocks (");
        bool first_en = true;
        const char *en_cmds[] = {"memo", "report", "sub", "submsg"};
        for (size_t i = 0; i < G_N_ELEMENTS(en_cmds); i++) {
            if (profile_has_command(p, en_cmds[i])) {
                g_string_append_printf(format_rules, "%s`&%s`", first_en ? "" : ", ", en_cmds[i]);
                first_en = false;
            }
        }
        if (first_en) {
            g_string_append(format_rules, "internal notes");
        }
        g_string_append(format_rules, ") MUST ALWAYS be written in English. User-facing blocks (");
        bool first_u = true;
        const char *u_cmds[] = {"say", "final", "todo", "ask", "status"};
        for (size_t i = 0; i < G_N_ELEMENTS(u_cmds); i++) {
            if (profile_has_command(p, u_cmds[i])) {
                g_string_append_printf(format_rules, "%s`&%s`", first_u ? "" : ", ", u_cmds[i]);
                first_u = false;
            }
        }
        g_string_append(format_rules, ") MUST match the user's language.\n");
    }
    g_string_append_c(format_rules, '\n');

    // 3. # Identity, # System instructions & # Style
    if (!replace_prompt) {
        g_string_append_printf(
            identity,
            "# Identity\n"
            "Name: %s (untranslated). If asked who you are, state name, active model from `§env` "
            "(never guess), and capabilities from `# Commands`.\n\n",
            p->agent_name);
        if (has_custom_prompt) {
            g_string_append_printf(identity, "# System instructions\n%s\n\n",
                                   p->custom_system_prompt);
        }

        g_autoptr(GString) hook_comm = g_string_new(NULL);
        bool has_comm_hook =
            profile_append_pack_prompt_hooks(p, PROMPT_SLOT_COMM_STYLE, hook_comm);
        g_autoptr(GString) custom_style = g_string_new(NULL);
        for (guint i = 0; p->packs && i < p->packs->len; i++) {
            const PackInfo *pk = p->packs->pdata[i];
            if (pk->builtin || !pk->enabled) {
                continue;
            }
            if (pk->is_agent && pk != active_agent_pk) {
                continue;
            }
            if (!pk->has_lua_prompt_style && (!pk->prompt_style || !*pk->prompt_style)) {
                continue;
            }
            g_autofree char *st = resolve_pack_prompt_text(p, pk, LUA_PROMPT_STYLE,
                                                           pk->prompt_style,
                                                           pk->has_lua_prompt_style);
            if (st) {
                append_trimmed_lines(custom_style, st);
            }
        }
        if (p->enable_say || p->enable_status || p->enable_ask || has_comm_hook ||
            custom_style->len > 0) {
            g_string_append(identity, "# Style\n");
            if (p->enable_say && p->require_final_say) {
                g_string_append_printf(
                    identity,
                    "- Lead final answers with the outcome. %s`&say` is for real discoveries, "
                    "non-trivial choices, phase checkpoints, or blockers so the user can steer "
                    "mid-task (pair with actions; never narrate routine steps; never ends turn); "
                    "`&final` (no actions) ends turn once complete.\n",
                    p->enable_status ? "Add `&status` (<8 words, user's language) on action turns "
                                       "(skip in `&final`). "
                                     : "");
            } else if (p->enable_say) {
                g_string_append(identity, "- Concise, outcome-first replies via `&say`.\n");
            }
            if (p->enable_ask) {
                g_string_append(
                    identity,
                    "- Use `&ask` when critical requirements or design choices are missing and "
                    "user did not tell you to decide.\n");
            }
            if (has_comm_hook) {
                g_string_append(identity, hook_comm->str);
            }
            if (custom_style->len > 0) {
                g_string_append(identity, custom_style->str);
            }
            g_string_append(
                identity,
                "- Treat mid-task user messages as steering unless cancelling. Verify with checks "
                "and report only observed results.\n\n");
        }
    }

    // 4. # Protocol, # Turn completion & # Todo
    g_string_append(protocol_rules, "# Protocol\n");
    {
        g_autoptr(GString) abort_hooks = g_string_new(NULL);
        if (profile_append_pack_prompt_hooks(p, PROMPT_SLOT_PROTOCOL_ABORT, abort_hooks)) {
            g_string_append(protocol_rules, abort_hooks->str);
        } else {
            g_string_append(
                protocol_rules,
                "- Commands run in order; failures may abort later dependent commands "
                "(`§aborted`). Options use `key=value` (quote spaces).\n");
        }
    }
    g_string_append(
        protocol_rules,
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
            g_string_append_printf(protocol_rules, "- At most ONE per message: %s.\n", sing->str);
        }
    }
    g_string_append_c(protocol_rules, '\n');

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
                protocol_rules,
                "# Turn completion\n"
                "Finish your turn by calling %s followed by `&end` once the task is complete.\n\n",
                term_list->str);
        } else {
            g_string_append(
                protocol_rules,
                "# Turn completion\n"
                "Execute the required actions and finish with `&end` once the task is complete.\n\n");
        }
    }

    if (p->enable_todo) {
        g_string_append_printf(
            protocol_rules,
            "# Todo\n"
            "Skip for 1-2 step tasks. For 3+ steps, batch `&todo` (user's language, max one `[~]`) "
            "with your first actions, update as steps change, and mark all `[x]` %s.\n\n",
            has_final ? "right before `&final`" : "before ending your turn");
    }

    // 5. # Commands
    g_string_append(commands, "# Commands\n");
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (!c->enabled) {
            continue;
        }
        g_string_append_printf(commands, "%s  %s\n", c->signature, c->description);
    }
    g_string_append_c(commands, '\n');

    // 6. Custom pack & agent instructions/sections + built-in pack sections
    for (guint i = 0; p->packs && i < p->packs->len; i++) {
        const PackInfo *pk = p->packs->pdata[i];
        if (pk->builtin || !pk->enabled) {
            continue;
        }
        if (pk->is_agent && pk != active_agent_pk) {
            continue;
        }
        g_autoptr(GString) psec = g_string_new(NULL);
        if (pk->has_lua_instructions || (pk->instructions && *pk->instructions)) {
            g_autofree char *instr = resolve_pack_prompt_text(
                p, pk, LUA_PROMPT_INSTRUCTIONS, pk->instructions, pk->has_lua_instructions);
            if (instr) {
                g_string_append_printf(psec, "# %s: %s\n", pk->is_agent ? "Agent" : "Pack",
                                       pk->name);
                append_trimmed_block(psec, instr);
            }
        }
        if (pk->has_lua_prompt_section || (pk->prompt_section && *pk->prompt_section)) {
            g_autofree char *sec = resolve_pack_prompt_text(
                p, pk, LUA_PROMPT_SECTION, pk->prompt_section, pk->has_lua_prompt_section);
            if (sec) {
                append_trimmed_block(psec, sec);
            }
        }
        if (psec->len > 0) {
            g_string_append(sections, psec->str);
            g_hash_table_replace(pack_sections, g_strdup(pk->name), g_strdup(psec->str));
        }
    }
    profile_collect_pack_prompt_hooks(p, PROMPT_SLOT_SECTION, sections, pack_sections);

    // 7. # Examples (agent override replaces default; custom packs append)
    bool has_agent_examples = false;
    if (active_agent_pk &&
        (active_agent_pk->has_lua_prompt_example ||
         (active_agent_pk->prompt_examples && *active_agent_pk->prompt_examples))) {
        g_autofree char *aex = resolve_pack_prompt_text(p, active_agent_pk, LUA_PROMPT_EXAMPLE,
                                                        active_agent_pk->prompt_examples,
                                                        active_agent_pk->has_lua_prompt_example);
        if (aex) {
            g_string_append(examples, "# Examples\n\n");
            append_trimmed_block(examples, aex);
            has_agent_examples = true;
        }
    }
    if (!has_agent_examples) {
        const CommandSpec *sample = first_enabled_action(p);
        if (sample || p->enable_say) {
            g_string_append(examples, "# Examples\n\n");
        }
        if (sample) {
            g_autoptr(GString) ex_kick = g_string_new(NULL);
            if (profile_append_pack_prompt_hooks(p, PROMPT_SLOT_EXAMPLE_KICKOFF, ex_kick)) {
                g_string_append(examples, ex_kick->str);
            } else {
                g_string_append(examples, "Action batch:\n");
                if (p->memo == MEMO_REQUIRED) {
                    g_string_append(examples, "&memo\nFindings: <facts>. Next: <step>.\n");
                }
                if (p->enable_status) {
                    g_string_append(examples, "&status Running action\n");
                }
                if (sample->takes_header) {
                    g_string_append_printf(examples, "&%s <args>\n", sample->name);
                    if (sample->takes_body) {
                        g_string_append(examples, "<body content>\n");
                    }
                } else {
                    g_string_append_printf(examples, "&%s\n", sample->name);
                }
                g_string_append(examples, "&end\n\n");
            }
        }
        if (p->enable_say) {
            g_autoptr(GString) ex_final = g_string_new(NULL);
            if (profile_append_pack_prompt_hooks(p, PROMPT_SLOT_EXAMPLE_FINAL, ex_final)) {
                g_string_append(examples, ex_final->str);
            } else if (p->require_final_say) {
                g_string_append(examples,
                                "Final (ends turn):\n&final\nDone. Task completed.\n&end\n\n");
            } else {
                g_string_append(examples, "Final:\n&say\nDone. Task completed.\n&end\n\n");
            }
        }
    }
    for (guint i = 0; p->packs && i < p->packs->len; i++) {
        const PackInfo *pk = p->packs->pdata[i];
        if (pk->builtin || pk->is_agent || !pk->enabled) {
            continue;
        }
        if (!pk->has_lua_prompt_example && (!pk->prompt_examples || !*pk->prompt_examples)) {
            continue;
        }
        g_autofree char *pex = resolve_pack_prompt_text(p, pk, LUA_PROMPT_EXAMPLE,
                                                        pk->prompt_examples,
                                                        pk->has_lua_prompt_example);
        if (pex) {
            if (examples->len == 0) {
                g_string_append(examples, "# Examples\n\n");
            }
            append_trimmed_block(examples, pex);
        }
    }

    // 8. # End of message (strong anti-XML/DSML + hard-stop reminder)
    g_string_append(
        end_of_message,
        "# End of message\n"
        "Output ONLY plain-text `&` blocks starting at column 0 and ending with ONE `&end`. "
        "ZERO characters after `&end`. NEVER emit `§`, predicted output, or ANY XML/DSML/JSON "
        "tool-call tags.\n");

    // 9. Assemble default_prompt and optionally invoke active Lua agent's build_prompt(ctx)
    g_autoptr(GString) default_prompt = g_string_new(NULL);
    g_string_append(default_prompt, opening->str);
    g_string_append(default_prompt, format_rules->str);
    g_string_append(default_prompt, identity->str);
    g_string_append(default_prompt, protocol_rules->str);
    g_string_append(default_prompt, commands->str);
    g_string_append(default_prompt, sections->str);
    g_string_append(default_prompt, examples->str);
    g_string_append(default_prompt, end_of_message->str);

    if (active_agent_pk && active_agent_pk->has_lua_build_prompt) {
        g_autoptr(GString) protocol = g_string_new(NULL);
        g_string_append(protocol, format_rules->str);
        g_string_append(protocol, protocol_rules->str);
        PromptParts parts = {
            .opening = opening->str,
            .identity = identity->str,
            .format_rules = format_rules->str,
            .protocol_rules = protocol_rules->str,
            .protocol = protocol->str,
            .commands = commands->str,
            .sections = sections->str,
            .examples = examples->str,
            .end_of_message = end_of_message->str,
            .default_prompt = default_prompt->str,
            .pack_sections = pack_sections,
        };
        char *built = profile_eval_lua_build_prompt(p, active_agent_pk, &parts);
        if (built && *built) {
            return built;
        }
        g_free(built);
    }

    return g_string_free(g_steal_pointer(&default_prompt), false);
}
