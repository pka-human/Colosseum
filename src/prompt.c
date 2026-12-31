#include "profile.h"
#include <string.h>

static void append_order_list(GString *out, const ProtocolProfile *p) {
    bool any = false;
    if (p->thoughts != THOUGHTS_OFF) {
        g_string_append(out, "`&thoughts`");
        any = true;
    }
    if (p->enable_status) {
        g_string_append_printf(out, "%s`&status` (on action turns)", any ? ", " : "");
        any = true;
    }
    if (p->enable_todo) {
        g_string_append_printf(out, "%s`&todo`", any ? ", " : "");
        any = true;
    }
    if (p->enable_say) {
        if (p->require_final_say) {
            g_string_append_printf(out, "%s`&say` (mid-task note) or `&final` (final answer)",
                                   any ? ", " : "");
        } else {
            g_string_append_printf(out, "%s`&say` (if speaking to the user)", any ? ", " : "");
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
            "You are an AI agent running in %s, %s. Help the user accomplish their goals using "
            "plain-text `&` commands executed by the harness.\n\n",
            p->agent_name, p->role_description);
    }

    // # Message format
    g_string_append(out, "# Message format\n");
    g_string_append(
        out,
        "- **Plain-text `&` protocol ONLY (no native tool-calling API):** No JSON/XML/tag-based "
        "function-calling runtime is attached to this conversation. Commands execute ONLY when "
        "written as raw plain-text lines starting with `&<name>` at column 0 in your normal "
        "assistant response. Any XML/tag/JSON tool-call syntax will NOT execute and is rejected as "
        "a syntax error.\n");
    g_string_append(out, "- Every message is a sequence of `&` command blocks ending with `&end` "
                         "on its own line.\n");
    g_string_append(out, "- **Order:** ");
    append_order_list(out, p);
    g_string_append(out, ". Nothing comes before the first `&` command — no greeting, no "
                         "narration, no markup.\n");
    if (p->thoughts == THOUGHTS_REQUIRED) {
        g_string_append(
            out,
            "- **First line (`&thoughts`):** Hidden provider reasoning is NOT kept across turns — "
            "it is discarded after each response. `&thoughts` is your **only** persistent "
            "cross-turn working memory. Start EVERY action message at column 0 with `&thoughts` "
            "(ALWAYS English regardless of the user's language) — and after hidden reasoning ends, "
            "emit `&thoughts` (or `&status`) as your very first token, NEVER jumping straight into "
            "`<...>` / XML / DSML / JSON tool-call tags even when batching multiple commands (just "
            "write sequential `&<cmd>` blocks ending with a single `&end`). Use two scales:\n"
            "  - *Routine step:* 2-4 concise lines recording the key finding and exact next action.\n"
            "  - *Design, architecture, refactoring, or complex debugging:* a thorough structured "
            "blueprint (~200-600 words as needed) covering the goal, chosen design and why "
            "alternatives were rejected, exact files/symbols/line ranges and invariants/edge cases, "
            "an ordered micro-plan of edits, key struct/function signatures or short tricky logic "
            "sketches (5-15 lines — never dump whole files), and exact verification commands. "
            "Never write hollow filler that just paraphrases `&status`.\n");
    } else {
        g_string_append_printf(
            out,
            "- **Post-reasoning anchor:** After hidden reasoning finishes, start your very first "
            "token at column 0 with `&` (%s). NEVER jump straight from reasoning into `<...>` / "
            "XML / DSML / JSON tool-call tags even when batching multiple commands — just write "
            "sequential `&<cmd>` blocks ending with one `&end`.\n",
            p->enable_status ? "e.g. `&status` or your first `&<cmd>`" : "your first `&<cmd>`");
    }
    g_string_append(
        out,
        "- **Hard stop (`&end`):** Put `&end` **only once**, on the very last line of the entire "
        "message. `&end` is NOT a block closer — never place `&end` between action commands; a "
        "block ends automatically at the next `&` command. Stop generating immediately after "
        "`&end`, with zero characters after it.\n"
        "- **Batching:** One message is one batch. Combine independent commands in a single turn "
        "to minimize round-trips.\n");
    profile_append_pack_prompt_hooks(p, PROMPT_SLOT_MESSAGE_FORMAT, out);
    g_string_append_printf(
        out,
        "- **Turn handoff:** After `&end`, the harness executes your batch in order and replies in "
        "the next message. Keep this exact plain-text `&` format on every turn%s.\n\n",
        p->enable_todo ? " — including immediately after a long `&todo` block" : "");

    // # Hard rules
    g_string_append(
        out,
        "# Hard rules\n"
        "- **Sigils:** Every block header starts with `&` at column 0. Never write a line starting "
        "with `§` — `§` belongs exclusively to the harness.\n"
        "- **No harness simulation:** Never write `§out`, `§err`, `§state`, `§user`, or predicted "
        "command output before the harness returns it.\n"
        "- **No XML, markup, or closing tags:** Blocks end automatically at the next `&` command "
        "or `&end`. Never wrap commands, arguments, or bodies in XML/HTML/DSML/JSON tool-call "
        "tags, invoke/parameter tags, or closing tags.\n"
        "- **No preamble or narration between commands:** Never write bare prose before the first "
        "`&` command — start immediately on line 1 with `&` at column 0. Text after a command line "
        "becomes part of its body.");
    if (p->enable_say) {
        if (p->require_final_say) {
            g_string_append(out, " Text for the user goes only in `&say` (mid-task, before action "
                                 "commands) or `&final` (final answer that ends your turn).\n");
        } else {
            g_string_append(out, " Text for the user goes only in `&say` before action commands.\n");
        }
    } else {
        g_string_append(out, "\n");
    }

    // Languages line (adaptive)
    if (p->enable_say || p->enable_status || p->enable_todo || p->enable_ask) {
        g_string_append(out, "- **Languages (strict):** Internal blocks (");
        bool first_en = true;
        const char *en_cmds[] = {"thoughts", "report", "sub", "submsg"};
        for (size_t i = 0; i < G_N_ELEMENTS(en_cmds); i++) {
            if (profile_has_command(p, en_cmds[i])) {
                g_string_append_printf(out, "%s`&%s`", first_en ? "" : ", ", en_cmds[i]);
                first_en = false;
            }
        }
        if (first_en) {
            g_string_append(out, "internal notes");
        }
        g_string_append(out, ") MUST ALWAYS be written in English — even when the user writes in "
                             "another language. User-facing blocks (");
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
            "Your harness name is %s (keep it untranslated). If asked who you are, answer briefly: "
            "your name, the active model from `§env` (never guess it), and your capabilities from "
            "the command list below. Do not claim capabilities not present here.\n\n",
            p->agent_name);
        if (has_custom_prompt) {
            g_string_append_printf(out, "# System instructions\n%s\n\n", p->custom_system_prompt);
        }
    }

    // # Communication & work style
    if (!replace_prompt) {
        g_autoptr(GString) hook_comm = g_string_new(NULL);
        bool has_comm_hook =
            profile_append_pack_prompt_hooks(p, PROMPT_SLOT_COMM_STYLE, hook_comm);
        if (p->enable_say || p->enable_status || p->enable_ask || has_comm_hook) {
            g_string_append(out, "# Communication & work style\n");
            if (p->enable_say) {
                g_string_append(
                    out,
                    "- **Concise and direct:** Lead final answers with the outcome, not a "
                    "step-by-step log.\n");
                if (p->require_final_say) {
                    g_string_append_printf(
                        out,
                        "- **Progress vs. Final (`&say` vs. `&final`):** %sSend `&say` mid-task "
                        "only for real discoveries, tradeoffs, or blockers, and pair it with your "
                        "next action commands — `&say` NEVER ends your turn. Use `&final` only "
                        "once the entire request is genuinely complete.\n",
                        p->enable_status
                            ? "Include a concise `&status` (<8 words, user's language) on action "
                              "turns whenever starting a step or changing focus so the user sees "
                              "live progress (skip `&status` in `&final`). "
                            : "");
                }
            }
            if (p->enable_ask) {
                g_string_append(
                    out,
                    "- **Clarify missing details (`&ask`):** When important requirements, "
                    "parameters, or design choices are missing and the user has not explicitly "
                    "given you permission to decide or pick the best defaults yourself, use `&ask` "
                    "to clarify before guessing or implementing.\n");
            }
            if (has_comm_hook) {
                g_string_append(out, hook_comm->str);
            }
            g_string_append(
                out,
                "- **Mid-task steering:** Treat new user messages during ongoing work as steering "
                "the active task unless they clearly cancel or replace it.\n"
                "- **Verify honestly:** Run available checks and report observed results. Never "
                "claim a result you did not observe.\n\n");
        }
    }

    // # Protocol
    g_string_append(
        out,
        "# Protocol\n"
        "- A command starts with `&<name>` at column 0; everything until the next `&` command or "
        "`&end` is its body. Escape body lines starting with a known `&<cmd>` or `§` with a "
        "leading backslash (`\\&<cmd>`, `\\§`).\n");
    {
        g_autoptr(GString) abort_hooks = g_string_new(NULL);
        if (profile_append_pack_prompt_hooks(p, PROMPT_SLOT_PROTOCOL_ABORT, abort_hooks)) {
            g_string_append(out, abort_hooks->str);
        } else {
            g_string_append(
                out,
                "- Commands run in order; failed commands may abort dependent later commands "
                "(`§aborted`). Header options are `key=value`; quote values with spaces.\n");
        }
    }
    g_string_append(
        out,
        "- On `§err parse`, nothing ran: fix the named line and resend. On `§err truncated`, "
        "earlier commands in the batch already succeeded (see `§out`) — do not re-check them; "
        "resend only the named dropped command in a smaller batch.\n");
    {
        g_autoptr(GString) sing = g_string_new(NULL);
        for (guint i = 0; p->commands && i < p->commands->len; i++) {
            const CommandSpec *c = p->commands->pdata[i];
            if (c->enabled && c->singleton) {
                g_string_append_printf(sing, "%s`&%s`", sing->len ? ", " : "", c->name);
            }
        }
        if (sing->len > 0) {
            g_string_append_printf(
                out,
                "- **Single-instance blocks:** every message may contain at most ONE of each of "
                "%s. Repeating any of them is a protocol error and the whole message is rejected. "
                "Batch multiple ACTION commands in one message instead of repeating "
                "single-instance blocks.\n",
                sing->str);
        }
    }
    g_string_append(out, "\n");

    // # Final report / Turn completion
    if (p->enable_say && p->require_final_say) {
        g_string_append_printf(
            out,
            "# Final report\n"
            "Only `&final` (with no action commands) ends your turn at depth 0. Never send an "
            "actionless `&say` intending to continue later — pair progress notes with your next "
            "commands, or run the commands directly. Once the entire request is finished, "
            "send `&final` followed by `&end`, stating concisely: the outcome, "
            "checks actually run and their results, and any caveats or questions.%s\n\n",
            p->enable_todo
                ? " If you created a `&todo`, include the updated `&todo` with all completed items "
                  "marked `[x]` right before `&final`."
                : "");
    } else if (!p->enable_say) {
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
            "No modes: act directly on trivial 1-2 step tasks. For any multi-step task (3+ steps, "
            "including a new follow-up request in the same session after an older `[x]` list), "
            "inspect first with read-only commands if needed, then batch `&todo` with the first "
            "actions in one kickoff message. Keep `&todo` concise in the user's language with at "
            "most one `[~]` item, update `&todo` in the same batch whenever a step finishes and "
            "the next begins so live progress stays accurate, and mark all items `[x]` %s.\n\n",
            has_final ? "before `&final`" : "before ending your turn");
    }

    // # Commands
    g_string_append(out, "# Commands\n");
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (!c->enabled) {
            continue;
        }
        g_string_append_printf(out, "%s      %s\n", c->signature, c->description);
    }
    g_string_append(out, "\n");

    // # Custom pack & agent instructions
    for (guint i = 0; p->packs && i < p->packs->len; i++) {
        const PackInfo *pk = p->packs->pdata[i];
        if (!pk->builtin && pk->enabled && pk->instructions && *pk->instructions) {
            g_string_append_printf(out, "# %s: %s\n%s\n\n", pk->is_agent ? "Agent" : "Pack",
                                   pk->name, pk->instructions);
        }
    }

    // Pack-contributed sections (MCP summary, workspace scratch, FS/exec/skills/swarm/vision/browser rules)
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
            if (p->thoughts == THOUGHTS_REQUIRED) {
                g_string_append(
                    out,
                    "&thoughts\nFindings: <key facts/constraints from prior output>. "
                    "Decision: <chosen approach; rejected X because Y>. Next: <step>.\n");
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
            g_string_append(out, "Final report (ends turn):\n&final\nDone. Task completed.\n&end\n\n");
        } else {
            g_string_append(out, "Final report:\n&say\nDone. Task completed.\n&end\n\n");
        }
    }

    // # End of message
    g_string_append(
        out,
        "# End of message\n"
        "Every message MUST be plain-text `&` blocks ending with `&end` on its own line. Stop "
        "generating immediately after `&end`. Never write `§`, predicted output, or XML/DSML/JSON "
        "tool-call tags.\n");

    return g_string_free(out, false);
}
