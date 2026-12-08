#include "agent.h"
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>

ProtocolProfile *agent_default_profile(const ColoConfig *cfg) {
    ProtocolProfile *p = profile_new_default();
    if (cfg && cfg->thoughts_protocol) {
        profile_set_thoughts(p, THOUGHTS_REQUIRED);
    } else {
        profile_set_thoughts(p, THOUGHTS_OFF);
    }
    // Disable commands without runtime backends in v1 so every advertised tool works reliably.
    const char *unbacked[] = {"web",    "digest",  "sub",   "submsg",
                              "subfree", "report", "timer", "wait"};
    for (size_t i = 0; i < G_N_ELEMENTS(unbacked); i++) {
        profile_set_command_enabled(p, unbacked[i], false);
    }
    // Enable &patch alongside &edit/&write.
    profile_set_command_enabled(p, "patch", true);
    return p;
}

static char *make_cache_key(const Session *s, int epoch) {
    g_autofree char *hash =
        g_compute_checksum_for_string(G_CHECKSUM_SHA256, s->path ? s->path : ".", -1);
    return g_strdup_printf("colo-%.12s-s%d-e%d", hash, s->id, epoch);
}

static void append_message(Agent *a, const char *role, const char *content, GPtrArray *images) {
    if (g_str_equal(role, "user") && a->history->len > 0) {
        LlmMessage *last = a->history->pdata[a->history->len - 1];
        if (g_str_equal(last->role, "user")) {
            char *merged = g_strdup_printf("%s\n%s", last->content, content ? content : "");
            g_free(last->content);
            last->content = merged;
            if (images && images->len > 0) {
                if (!last->images) {
                    last->images = images;
                } else {
                    for (guint i = 0; i < images->len; i++) {
                        g_ptr_array_add(last->images, g_steal_pointer(&images->pdata[i]));
                    }
                    g_ptr_array_unref(images);
                }
            } else if (images) {
                g_ptr_array_unref(images);
            }
            return;
        }
    }
    LlmMessage *m = llm_message_new(role, content);
    m->images = images;
    g_ptr_array_add(a->history, m);
}

static void init_epoch_prefix(Agent *a) {
    g_ptr_array_set_size(a->history, 0);
    g_autofree char *sys = prompt_build(a->profile);
    append_message(a, "system", sys, NULL);

    if (a->config && a->config->use_primer && profile_has_command(a->profile, "read") &&
        profile_has_command(a->profile, "edit") && profile_has_command(a->profile, "bash")) {
        bool th = a->profile->thoughts == THOUGHTS_REQUIRED;
        bool st = a->profile->enable_status;
        bool sy = a->profile->enable_say;

        append_message(
            a, "user",
            "§user\n[calibration example — do not reference in real session] Check version.txt and "
            "bump it to 2.",
            NULL);

        g_autofree char *a1 = g_strdup_printf(
            "%s%s&read version.txt\n&end",
            th ? "&thoughts\nRead version.txt first.\n" : "",
            st ? "&status Checking version.txt\n" : "");
        append_message(a, "assistant", a1, NULL);

        append_message(a, "user", "§out read version.txt lines=1-1/1\n1\t1", NULL);

        g_autofree char *a2 = g_strdup_printf(
            "%s%s&edit version.txt\n&search\n1\n&replace\n2\n&bash 30\ncat version.txt\n&end",
            th ? "&thoughts\nUpdate version.txt to 2 and verify.\n" : "",
            st ? "&status Updating version.txt\n" : "");
        append_message(a, "assistant", a2, NULL);

        append_message(a, "user",
                       "§out edit version.txt: 1 pair applied\n§out bash (exit 0, 0.0s)\n2", NULL);

        g_autofree char *a3 = g_strdup_printf(
            "%s&end",
            sy ? "&say\nUpdated `version.txt:1` from `1` to `2` and verified (`2`).\n" : "");
        append_message(a, "assistant", a3, NULL);
    }
}

static char *run_git_short(const char *root, char **argv) {
    g_autofree char *out = NULL;
    int status = 0;
    if (!g_spawn_sync(root, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL,
                      NULL, &out, NULL, &status, NULL) ||
        !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return NULL;
    }
    return g_strstrip(g_steal_pointer(&out));
}

static char *build_env_section(const Agent *a) {
    char *branch_argv[] = {"git", "rev-parse", "--abbrev-ref", "HEAD", NULL};
    g_autofree char *branch = run_git_short(a->session->path, branch_argv);

    struct utsname uts;
    g_autofree char *os_str =
        uname(&uts) == 0 ? g_strdup_printf("%s %s (%s)", uts.sysname, uts.release, uts.machine)
                         : g_strdup("Linux");

    g_autoptr(GDateTime) dt = g_date_time_new_now_local();
    g_autofree char *now_str = g_date_time_format_iso8601(dt);

    GString *s = g_string_new("§env\n");
    g_string_append_printf(s, "instance: main\n");
    g_string_append_printf(s, "model: %s\n",
                           (a->config && a->config->model && *a->config->model) ? a->config->model
                                                                                : "unknown");
    g_string_append_printf(s, "effort: %s\n",
                           (a->config && a->config->effort && *a->config->effort)
                               ? a->config->effort
                               : "off");
    g_string_append_printf(s, "protocol: 4.1-v8.0\n");
    g_string_append_printf(s, "epoch: %d\n", a->stats.epoch);
    g_string_append_printf(s, "depth: 0\n");
    g_string_append_printf(s, "role: main\n");
    g_string_append_printf(s, "os: %s\n", os_str);
    g_string_append_printf(s, "shell: bash\n");
    g_string_append_printf(s, "cwd: .\n");
    g_string_append_printf(s, "project-root: .\n");
    g_string_append_printf(s, "path-separator: /\n");
    if (branch && *branch) {
        g_string_append_printf(s, "git: branch %s\n", branch);
    }
    g_string_append_printf(s, "time: %s\n", now_str ? now_str : "");
    g_string_append(s, "paths: relative to cwd; absolute paths are denied");

    g_autofree char *skills = tools_list_skills(a->session->path);
    if (skills && *skills) {
        g_string_append_printf(s, "\nskills:\n%s", skills);
    }
    return g_string_free(s, false);
}

static char *build_ctx_section(const Agent *a) {
    static const char *const files[] = {"AGENTS.md", "CONTEXT.md", ".colosseum/ctx"};
    for (size_t i = 0; i < G_N_ELEMENTS(files); i++) {
        g_autofree char *full = g_build_filename(a->session->path, files[i], NULL);
        g_autofree char *data = NULL;
        gsize len = 0;
        if (g_file_get_contents(full, &data, &len, NULL) && len > 0) {
            if (len > 16000) {
                data[16000] = '\0';
            }
            g_autofree char *valid = g_utf8_make_valid(data, -1);
            g_autofree char *esc = tools_escape_sigils(valid);
            return g_strdup_printf("§ctx (%s)\n%s", files[i], esc);
        }
    }
    return NULL;
}

Agent *agent_new(Session *session, ColoConfig *config, ProtocolProfile *profile) {
    Agent *a = g_new0(Agent, 1);
    a->session = session;
    a->config = config;
    a->profile = profile ? profile : agent_default_profile(config);
    a->tools = tool_context_new(session->root, session->path);
    tool_context_set_cancel(a->tools, &a->cancel);
    a->history = g_ptr_array_new_with_free_func(llm_message_free);
    a->user_requests = g_ptr_array_new_with_free_func(g_free);
    a->recent_actions = g_ptr_array_new_with_free_func(g_free);
    a->recent_thoughts = g_ptr_array_new_with_free_func(g_free);
    a->stats.epoch = 1;
    a->cache_key = make_cache_key(session, a->stats.epoch);
    init_epoch_prefix(a);
    return a;
}

void agent_free(Agent *a) {
    if (!a) {
        return;
    }
    tool_context_free(a->tools);
    profile_free(a->profile);
    g_ptr_array_unref(a->history);
    g_ptr_array_unref(a->user_requests);
    g_ptr_array_unref(a->recent_actions);
    g_ptr_array_unref(a->recent_thoughts);
    g_free(a->cache_key);
    g_free(a->last_error);
    g_free(a);
}

void agent_reset(Agent *a) {
    if (!a) {
        return;
    }
    g_atomic_int_set(&a->cancel, 0);
    tool_context_reset_epoch(a->tools);
    g_ptr_array_set_size(a->user_requests, 0);
    g_ptr_array_set_size(a->recent_actions, 0);
    g_ptr_array_set_size(a->recent_thoughts, 0);
    a->stats = (AgentStats){.epoch = 1};
    a->epoch_started = false;
    g_free(a->cache_key);
    a->cache_key = make_cache_key(a->session, a->stats.epoch);
    g_clear_pointer(&a->last_error, g_free);
    init_epoch_prefix(a);
}

void agent_cancel(Agent *a) {
    if (a) {
        g_atomic_int_set(&a->cancel, 1);
    }
}

void agent_sync_profile(Agent *a) {
    if (!a || !a->config) {
        return;
    }
    ThoughtsMode want = a->config->thoughts_protocol ? THOUGHTS_REQUIRED : THOUGHTS_OFF;
    if (a->profile->thoughts != want) {
        profile_set_thoughts(a->profile, want);
        if (!a->epoch_started) {
            init_epoch_prefix(a);
        }
    }
}

// Live streaming parser to surface &status, &say, and reasoning immediately while generating.
typedef struct {
    Agent *agent;
    const AgentCallbacks *cb;
    GString *line_buf;
    GString *say_buf;
    GString *reasoning_buf;
    bool in_say;
    bool saw_reasoning;
    bool saw_content;
} LiveParse;

static void live_handle_line(LiveParse *lp, const char *line) {
    if (!lp->cb) {
        return;
    }
    if (*line == '&') {
        size_t n = strcspn(line + 1, " \t\r");
        const CommandSpec *sp = profile_find_command(lp->agent->profile, line + 1, n);
        if (sp) {
            lp->in_say = false;
            const char *tail = line + 1 + n;
            while (*tail == ' ' || *tail == '\t') {
                tail++;
            }
            if (g_str_equal(sp->name, "status") && *tail && lp->cb->on_status) {
                g_autofree char *st = g_strchomp(g_strdup(tail));
                lp->cb->on_status(st, lp->cb->userdata);
            } else if (g_str_equal(sp->name, "say")) {
                lp->in_say = true;
                if (*tail) {
                    if (lp->say_buf->len) {
                        g_string_append_c(lp->say_buf, '\n');
                    }
                    g_string_append(lp->say_buf, tail);
                    if (lp->cb->on_say_stream) {
                        lp->cb->on_say_stream(lp->say_buf->str, lp->cb->userdata);
                    }
                }
            } else if (sp->group == CMD_GROUP_ACTION && lp->cb->on_status) {
                g_autofree char *st = g_strdup_printf("Preparing &%s", sp->name);
                lp->cb->on_status(st, lp->cb->userdata);
            }
            return;
        }
    }
    if (lp->in_say) {
        if (lp->say_buf->len) {
            g_string_append_c(lp->say_buf, '\n');
        }
        g_string_append(lp->say_buf, line);
        if (lp->cb->on_say_stream) {
            lp->cb->on_say_stream(lp->say_buf->str, lp->cb->userdata);
        }
    }
}

static void live_on_reasoning(const char *delta, size_t len, void *userdata) {
    LiveParse *lp = userdata;
    g_string_append_len(lp->reasoning_buf, delta, (gssize)len);
    if (!lp->saw_reasoning) {
        lp->saw_reasoning = true;
        if (lp->cb && lp->cb->on_status) {
            lp->cb->on_status("Thinking", lp->cb->userdata);
        }
    }
    if (lp->cb && lp->cb->on_reasoning_stream) {
        lp->cb->on_reasoning_stream(lp->reasoning_buf->str, lp->cb->userdata);
    }
}

static void live_on_content(const char *delta, size_t len, void *userdata) {
    LiveParse *lp = userdata;
    if (!lp->saw_content) {
        lp->saw_content = true;
        if (lp->cb && lp->cb->on_status) {
            lp->cb->on_status("Responding", lp->cb->userdata);
        }
    }
    g_string_append_len(lp->line_buf, delta, (gssize)len);
    char *nl;
    while ((nl = strchr(lp->line_buf->str, '\n')) != NULL) {
        size_t l = (size_t)(nl - lp->line_buf->str);
        g_autofree char *line = g_strndup(lp->line_buf->str, l);
        g_string_erase(lp->line_buf, 0, (gssize)(l + 1));
        if (l > 0 && line[l - 1] == '\r') {
            line[l - 1] = '\0';
        }
        live_handle_line(lp, line);
    }
    if (lp->in_say && lp->line_buf->len > 0 && lp->line_buf->str[0] != '&' &&
        lp->cb && lp->cb->on_say_stream) {
        g_autofree char *preview =
            lp->say_buf->len ? g_strdup_printf("%s\n%s", lp->say_buf->str, lp->line_buf->str)
                             : g_strdup(lp->line_buf->str);
        lp->cb->on_say_stream(preview, lp->cb->userdata);
    }
}

static bool live_should_cancel(void *userdata) {
    LiveParse *lp = userdata;
    return g_atomic_int_get(&lp->agent->cancel) != 0;
}

static void record_usage(Agent *a, const LlmUsage *u) {
    if (!u) {
        return;
    }
    if (u->prompt_tokens > 0) {
        a->stats.last_prompt_tokens = u->prompt_tokens;
        a->stats.last_cached_tokens = u->cached_tokens;
        a->stats.total_prompt_tokens += u->prompt_tokens;
        a->stats.total_cached_tokens += u->cached_tokens;
    }
    if (u->completion_tokens > 0) {
        a->stats.last_completion_tokens = u->completion_tokens;
        a->stats.total_completion_tokens += u->completion_tokens;
    }
    if (u->reasoning_tokens > 0) {
        a->stats.last_reasoning_tokens = u->reasoning_tokens;
        a->stats.total_reasoning_tokens += u->reasoning_tokens;
    }
}

static int estimate_history_tokens(const Agent *a) {
    if (a->stats.last_prompt_tokens > 0) {
        return a->stats.last_prompt_tokens + a->stats.last_completion_tokens;
    }
    size_t chars = 0;
    for (guint i = 0; i < a->history->len; i++) {
        const LlmMessage *m = a->history->pdata[i];
        chars += strlen(m->content ? m->content : "");
    }
    return (int)(chars / 4) + 128;
}

static bool should_auto_compact(const Agent *a) {
    if (!a->config || !a->epoch_started || a->history->len <= 8) {
        return false;
    }
    int win = a->config->context_window > 0 ? a->config->context_window : 128000;
    int reserve = MAX(16000, win * 15 / 100);
    int cur = a->stats.last_prompt_tokens;
    return cur > 0 && cur >= win - reserve;
}

static char *shorten_tail_content(const char *text) {
    if (!text) {
        return g_strdup("");
    }
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    int total = (int)g_strv_length(lines);
    if (total <= 50 && strlen(text) <= 4000) {
        return g_strdup(text);
    }
    GString *s = g_string_new(NULL);
    int head = MIN(20, total);
    for (int i = 0; i < head; i++) {
        g_string_append(s, lines[i]);
        g_string_append_c(s, '\n');
    }
    int omitted = MAX(0, total - 40);
    g_string_append_printf(s, "[shortened: %d lines]\n", omitted);
    for (int i = MAX(head, total - 20); i < total; i++) {
        g_string_append(s, lines[i]);
        if (i + 1 < total) {
            g_string_append_c(s, '\n');
        }
    }
    return g_string_free(s, false);
}

static char *extract_handover_body(const char *raw, const ProtocolProfile *prof) {
    if (!raw || !*raw) {
        return NULL;
    }
    Batch *b = protocol_parse_with_profile(raw, strlen(raw), COMPLETE, prof);
    char *found = NULL;
    for (guint i = 0; i < b->blocks->len; i++) {
        Block *blk = b->blocks->pdata[i];
        if (g_str_equal(blk->name, "handover") && blk->body->len > 40) {
            found = g_strdup(blk->body->str);
            break;
        }
    }
    batch_free(b);
    if (found) {
        return found;
    }
    // Accept plain markdown handover if the model wrote the sections directly without &handover.
    if (strstr(raw, "State") && (strstr(raw, "Code map") || strstr(raw, "In flight")) &&
        strlen(raw) > 80) {
        return g_strdup(raw);
    }
    return NULL;
}

bool agent_compact(Agent *a, const char *reason, const AgentCallbacks *cb, char **summary_out) {
    if (!a || !a->epoch_started || a->history->len <= 1) {
        if (summary_out) {
            *summary_out = g_strdup("Nothing to compact yet.");
        }
        return false;
    }
    int before_tokens = estimate_history_tokens(a);
    if (cb && cb->on_status) {
        cb->on_status("Compacting context", cb->userdata);
    }

    // Phase 1: warm-cache §compact appended to a shallow copy of current history (prefix untouched).
    g_autofree char *model_handover = NULL;
    if (config_is_connected(a->config)) {
        g_autoptr(GPtrArray) probe = g_ptr_array_new();
        for (guint i = 0; i < a->history->len; i++) {
            g_ptr_array_add(probe, a->history->pdata[i]);
        }
        static const char *compact_prompt =
            "§compact\n"
            "Context compaction requested. Write a dense English `&handover` block (max 1500 "
            "words) for a fresh context that has the same tools and no memory of this session, "
            "followed immediately by `&end`. Do not run any action commands.\n"
            "Include these 7 sections:\n"
            "1. State: user goal, what is done, what remains.\n"
            "2. Decisions: key choices, constraints, and preferences.\n"
            "3. Code map: created/edited files, key symbols, relationships.\n"
            "4. Facts: verified test/build results, commands, ports (mark guesses ASSUMPTION).\n"
            "5. Dead ends: what failed and bugs already fixed.\n"
            "6. In flight: exact next commands or pending edits.\n"
            "7. Open questions: anything still awaiting user input.\n";
        LlmMessage *req = llm_message_new("user", compact_prompt);
        g_ptr_array_add(probe, req);

        // Temporarily ensure &handover is enabled in profile for parsing.
        bool prev_handover = profile_has_command(a->profile, "handover");
        profile_set_command_enabled(a->profile, "handover", true);
        LlmCallbacks lcb = {.should_cancel = NULL, .userdata = NULL};
        LlmResponse *resp = llm_chat_stream(a->config, probe, a->cache_key, &lcb);
        if (resp && !resp->error && resp->content && *resp->content) {
            record_usage(a, &resp->usage);
            model_handover = extract_handover_body(resp->content, a->profile);
        }
        llm_response_free(resp);
        llm_message_free(req);
        if (!prev_handover) {
            profile_set_command_enabled(a->profile, "handover", false);
        }
    }

    // Snapshot verbatim tail (last 4 non-system/non-primer messages) before rebuilding epoch.
    guint prefix_end = (a->config && a->config->use_primer && a->history->len >= 7) ? 7 : 1;
    guint tail_start = a->history->len > prefix_end + 4 ? a->history->len - 4 : prefix_end;
    // Start tail on an assistant message if possible so user/assistant roles alternate cleanly
    // after the §handover user message.
    if (tail_start < a->history->len &&
        g_str_equal(((LlmMessage *)a->history->pdata[tail_start])->role, "user")) {
        tail_start++;
    }
    g_autoptr(GPtrArray) tail = g_ptr_array_new_with_free_func(llm_message_free);
    for (guint i = tail_start; i < a->history->len; i++) {
        LlmMessage *src = a->history->pdata[i];
        g_autofree char *short_body = shorten_tail_content(src->content);
        g_ptr_array_add(tail, llm_message_new(src->role, short_body));
    }

    // Phase 2: build new epoch.
    a->stats.epoch++;
    a->stats.compactions++;
    tool_context_reset_epoch(a->tools);
    g_free(a->cache_key);
    a->cache_key = make_cache_key(a->session, a->stats.epoch);
    init_epoch_prefix(a);

    GString *ho = g_string_new(NULL);
    g_autofree char *env = build_env_section(a);
    g_string_append(ho, env);
    g_autofree char *ctx = build_ctx_section(a);
    if (ctx) {
        g_string_append_printf(ho, "\n%s", ctx);
    }
    g_string_append_printf(ho, "\n§handover epoch=%d reason=%s\n", a->stats.epoch,
                           reason ? reason : "manual");

    // A. User requests (anchor first + up to last 5)
    g_string_append(ho, "\n## A. User requests\n");
    if (a->user_requests->len > 0) {
        g_autofree char *first = g_strndup(a->user_requests->pdata[0], 1500);
        g_string_append_printf(ho, "- Initial: %s\n", first);
        guint start = a->user_requests->len > 5 ? a->user_requests->len - 5 : 1;
        for (guint i = start; i < a->user_requests->len; i++) {
            g_autofree char *u = g_strndup(a->user_requests->pdata[i], 1500);
            g_string_append_printf(ho, "- Recent %u: %s\n", i, u);
        }
    }

    // B. Plan & C. Todo from authoritative SQLite state
    g_autofree char *plan = session_latest(a->session, "plan");
    if (plan && *plan) {
        g_string_append_printf(ho, "\n## B. Plan\n%s\n", plan);
    }
    g_autofree char *todo = session_latest(a->session, "todo");
    if (todo && *todo) {
        g_string_append_printf(ho, "\n## C. Todo\n%s\n", todo);
    }

    // D. Workspace git state
    char *st_argv[] = {"git", "status", "--short", NULL};
    char *df_argv[] = {"git", "diff", "--stat", NULL};
    g_autofree char *gst = run_git_short(a->session->path, st_argv);
    g_autofree char *gdf = run_git_short(a->session->path, df_argv);
    if ((gst && *gst) || (gdf && *gdf)) {
        g_string_append(ho, "\n## D. Workspace\n");
        if (gst && *gst) {
            g_string_append_printf(ho, "git status:\n%s\n", gst);
        }
        if (gdf && *gdf) {
            g_string_append_printf(ho, "git diff --stat:\n%s\n", gdf);
        }
    }

    // E. Last actions
    if (a->recent_actions->len > 0) {
        g_string_append(ho, "\n## E. Last actions\n");
        guint start = a->recent_actions->len > 10 ? a->recent_actions->len - 10 : 0;
        for (guint i = start; i < a->recent_actions->len; i++) {
            g_string_append_printf(ho, "- %s\n", (const char *)a->recent_actions->pdata[i]);
        }
    }

    // F. Handover from previous context (model or mechanical)
    if (model_handover && *model_handover) {
        g_string_append_printf(ho, "\n## F. Handover from previous context\n%s\n", model_handover);
    } else {
        g_string_append(ho, "\n## F. Handover (mechanical fallback)\n"
                            "Previous transcript was compacted mechanically; rely on the workspace "
                            "state, plan, todo, and recent tail below.\n");
    }

    // G. Recent &thoughts (if any)
    if (a->recent_thoughts->len > 0) {
        g_string_append(ho, "\n## G. Recent thoughts\n");
        guint start = a->recent_thoughts->len > 5 ? a->recent_thoughts->len - 5 : 0;
        for (guint i = start; i < a->recent_thoughts->len; i++) {
            g_autofree char *th = g_strndup(a->recent_thoughts->pdata[i], 800);
            g_string_append_printf(ho, "- %s\n", th);
        }
    }

    g_string_append(ho, "\n## H. Continue\n"
                        "Continue from this compacted epoch. Re-read any file with `&read` before "
                        "editing it since read caches reset on compaction.");

    append_message(a, "user", ho->str, NULL);
    g_string_free(ho, true);

    for (guint i = 0; i < tail->len; i++) {
        LlmMessage *m = tail->pdata[i];
        append_message(a, m->role, m->content, NULL);
    }

    a->stats.last_prompt_tokens = 0;
    a->stats.last_cached_tokens = 0;
    int after_tokens = estimate_history_tokens(a);
    g_autofree char *msg = g_strdup_printf(
        "Compacted to epoch %d (%s) · ~%d → ~%d tokens", a->stats.epoch,
        model_handover ? "handover" : "mechanical", before_tokens, after_tokens);
    session_compact_note(a->session, msg);
    if (cb && cb->on_step_done) {
        cb->on_step_done(cb->userdata);
    }
    if (summary_out) {
        *summary_out = g_steal_pointer(&msg);
    }
    return true;
}

static bool is_meta_command(const char *name) {
    return g_str_equal(name, "thoughts") || g_str_equal(name, "status") ||
           g_str_equal(name, "plan") || g_str_equal(name, "todo") ||
           g_str_equal(name, "say") || g_str_equal(name, "ask") ||
           g_str_equal(name, "handover") || g_str_equal(name, "report") ||
           g_str_equal(name, "end");
}

static AgentOutcome run_loop(Agent *a, const AgentCallbacks *cb) {
    int parse_errors = 0, empty_errors = 0, cut_errors = 0, nosay_errors = 0;

    // Unlimited turns (maxTurns: none) until done, ask, cancel, or loop guard.
    for (;;) {
        if (g_atomic_int_get(&a->cancel)) {
            return AGENT_CANCELLED;
        }
        if (should_auto_compact(a)) {
            agent_compact(a, "threshold", cb, NULL);
        }
        if (cb && cb->on_status) {
            cb->on_status("Thinking", cb->userdata);
        }

        LiveParse lp = {
            .agent = a,
            .cb = cb,
            .line_buf = g_string_new(NULL),
            .say_buf = g_string_new(NULL),
            .reasoning_buf = g_string_new(NULL),
        };
        LlmCallbacks lcb = {
            .on_reasoning = live_on_reasoning,
            .on_content = live_on_content,
            .should_cancel = live_should_cancel,
            .userdata = &lp,
        };

        LlmResponse *resp = llm_chat_stream(a->config, a->history, a->cache_key, &lcb);
        g_string_free(lp.line_buf, true);
        g_string_free(lp.say_buf, true);
        g_string_free(lp.reasoning_buf, true);

        if (!resp) {
            g_free(a->last_error);
            a->last_error = g_strdup("Unexpected null LLM response");
            return AGENT_ERROR;
        }
        if (resp->cancelled || g_atomic_int_get(&a->cancel)) {
            llm_response_free(resp);
            return AGENT_CANCELLED;
        }
        if (resp->error) {
            g_free(a->last_error);
            a->last_error = g_strdup(resp->error);
            llm_response_free(resp);
            return AGENT_ERROR;
        }

        record_usage(a, &resp->usage);
        a->stats.steps++;

        const char *raw = resp->content ? resp->content : "";
        const char *reasoning = resp->reasoning ? resp->reasoning : "";
        g_autofree char *trimmed = g_strstrip(g_strdup(raw));

        if (!*trimmed) {
            llm_response_free(resp);
            empty_errors++;
            if (empty_errors >= 3) {
                g_free(a->last_error);
                a->last_error = g_strdup("Model returned empty output repeatedly.");
                return AGENT_ERROR;
            }
            append_message(a, "user",
                           "§err empty: your message was empty. Send &say with your report, or "
                           "continue with commands, ending with &end.",
                           NULL);
            continue;
        }

        // Append verbatim assistant message (append-only KV cache discipline).
        append_message(a, "assistant", raw, NULL);

        Batch *batch = protocol_parse_with_profile(raw, strlen(raw), resp->finish, a->profile);
        Finish fin = resp->finish;

        // Lenient fallback: plain text without any &command or § treated as &say.
        if (batch->issue && g_str_equal(batch->issue, "parse") && !batch->only_end &&
            !strstr(raw, "§") && !strchr(raw, '&')) {
            batch_free(batch);
            g_autofree char *wrapped = g_strdup_printf("&say\n%s\n&end\n", trimmed);
            batch = protocol_parse_with_profile(wrapped, strlen(wrapped), COMPLETE, a->profile);
            bool accepted = false;
            session_commit_agent_turn(a->session, wrapped, batch, COMPLETE, reasoning, NULL,
                                      &accepted);
            batch_free(batch);
            llm_response_free(resp);
            if (cb && cb->on_step_done) {
                cb->on_step_done(cb->userdata);
            }
            return AGENT_DONE;
        }

        if (batch->only_end) {
            batch_free(batch);
            llm_response_free(resp);
            empty_errors++;
            if (empty_errors >= 3) {
                return AGENT_DONE;
            }
            append_message(a, "user",
                           "§err empty: message contained only &end. Send &say with your report, "
                           "or continue with commands, then &end.",
                           NULL);
            continue;
        }

        // Execute actions BEFORE committing SQLite transaction so we never hold the DB lock
        // while a command runs.
        g_autoptr(GPtrArray) tool_events = g_ptr_array_new_with_free_func(tool_event_free);
        g_autoptr(GString) reply = g_string_new(NULL);
        bool had_actions = false, has_say = false, has_ask = false;

        if (batch->issue && g_str_equal(batch->issue, "parse")) {
            parse_errors++;
            g_string_append_printf(reply, "§err parse: %s\n", batch->detail);
        } else {
            parse_errors = 0;
            if (batch->issue && g_str_equal(batch->issue, "cut")) {
                cut_errors++;
                g_string_append_printf(
                    reply,
                    "§err cut: %s. Only the harness writes § lines; stop generating immediately "
                    "after &end.\n",
                    batch->detail);
            }
            for (guint i = 0; i < batch->blocks->len; i++) {
                Block *blk = batch->blocks->pdata[i];
                if (g_str_equal(blk->name, "thoughts") && blk->body->len > 0) {
                    if (a->recent_thoughts->len >= 16) {
                        g_ptr_array_remove_index(a->recent_thoughts, 0);
                    }
                    g_ptr_array_add(a->recent_thoughts, g_strdup(blk->body->str));
                    continue;
                }
                if (g_str_equal(blk->name, "say")) {
                    if (blk->body->len > 0) {
                        has_say = true;
                    }
                    continue;
                }
                if (g_str_equal(blk->name, "ask")) {
                    has_ask = true;
                    if (!a->session->interactive) {
                        g_autofree char *first =
                            g_strndup(blk->body->str, strcspn(blk->body->str, "|\n"));
                        g_string_append_printf(reply, "§out ask\n%s: %s (auto)\n", blk->argument,
                                               g_strstrip(first));
                        had_actions = true;
                    }
                    break;
                }
                if (is_meta_command(blk->name)) {
                    continue;
                }
                had_actions = true;
                if (cb && cb->on_status) {
                    g_autofree char *st =
                        (blk->argument && *blk->argument)
                            ? g_strdup_printf("Running &%s %s", blk->name, blk->argument)
                            : g_strdup_printf("Running &%s", blk->name);
                    cb->on_status(st, cb->userdata);
                }
                const char *kind = "out";
                char *result = tool_execute(a->tools, blk, &kind);
                ToolEvent *te = g_new0(ToolEvent, 1);
                te->kind = g_strdup(kind);
                te->body = g_strdup(result);
                g_ptr_array_add(tool_events, te);

                // Track concise action log for §handover Section E.
                if (a->recent_actions->len >= 32) {
                    g_ptr_array_remove_index(a->recent_actions, 0);
                }
                g_ptr_array_add(a->recent_actions,
                                g_strdup_printf("step %d: &%s %s -> %s", a->stats.steps, blk->name,
                                                blk->argument ? blk->argument : "", kind));

                g_autofree char *esc = tools_escape_sigils(result);
                g_string_append_printf(reply, "§%s %s\n", kind, esc);
                g_free(result);

                if (g_str_equal(kind, "err")) {
                    if (i + 1 < batch->blocks->len) {
                        g_autoptr(GString) skipped = g_string_new(NULL);
                        for (guint j = i + 1; j < batch->blocks->len; j++) {
                            Block *nxt = batch->blocks->pdata[j];
                            if (!is_meta_command(nxt->name)) {
                                g_string_append_printf(skipped, "%s%s", skipped->len ? ", " : "",
                                                       nxt->name);
                            }
                        }
                        if (skipped->len) {
                            ToolEvent *ab = g_new0(ToolEvent, 1);
                            ab->kind = g_strdup("aborted");
                            ab->body = g_strdup(skipped->str);
                            g_ptr_array_add(tool_events, ab);
                            g_string_append_printf(reply, "§aborted %s\n", skipped->str);
                        }
                    }
                    break;
                }
            }
            if (batch->issue && g_str_equal(batch->issue, "truncated")) {
                had_actions = true;
                g_string_append_printf(
                    reply,
                    "§err truncated: output hit max_tokens (%s). All earlier commands in this "
                    "batch already ran (see §out above) — do not re-check them; resend only the "
                    "dropped command in a smaller batch.\n",
                    batch->detail);
            }
            if (batch->trailing_after_end) {
                g_string_append(
                    reply,
                    "§err trailing: text after &end was ignored. Stop generating immediately "
                    "after &end.\n");
            }
        }

        bool accepted = false;
        session_commit_agent_turn(a->session, raw, batch, fin, reasoning, tool_events, &accepted);
        bool had_issue = batch->issue != NULL;
        batch_free(batch);
        llm_response_free(resp);

        if (cb && cb->on_step_done) {
            cb->on_step_done(cb->userdata);
        }

        if (g_atomic_int_get(&a->cancel)) {
            return AGENT_CANCELLED;
        }
        if (has_ask && a->session->interactive) {
            return AGENT_WAITING_ASK;
        }
        if (parse_errors >= 3 || cut_errors >= 3) {
            g_free(a->last_error);
            a->last_error = g_strdup("Stopped after repeated protocol errors.");
            return AGENT_ERROR;
        }

        GPtrArray *images = tool_context_take_images(a->tools);
        if (reply->len > 0) {
            g_strchomp(reply->str);
            append_message(a, "user", reply->str, images);
            images = NULL;
        } else if (images) {
            g_ptr_array_unref(images);
        }

        if (!had_actions && !had_issue) {
            if (a->profile->enable_say && a->profile->require_final_say && !has_say &&
                nosay_errors < 1) {
                nosay_errors++;
                append_message(
                    a, "user",
                    "§err nosay: end your turn with &say containing a concise report for the "
                    "user, then &end.",
                    NULL);
                continue;
            }
            return AGENT_DONE;
        }
    }
}

AgentOutcome agent_run_user(Agent *a, const char *user_text, const AgentCallbacks *cb) {
    g_atomic_int_set(&a->cancel, 0);
    g_clear_pointer(&a->last_error, g_free);
    agent_sync_profile(a);

    if (!config_is_connected(a->config)) {
        g_free(a->last_error);
        a->last_error = g_strdup("Not connected. Run /connect to configure your OpenAI endpoint.");
        return AGENT_ERROR;
    }

    g_ptr_array_add(a->user_requests, g_strdup(user_text));
    g_autofree char *esc_user = tools_escape_sigils(user_text);

    if (!a->epoch_started) {
        a->epoch_started = true;
        g_autofree char *env = build_env_section(a);
        g_autofree char *ctx = build_ctx_section(a);
        g_autofree char *msg =
            ctx ? g_strdup_printf("%s\n%s\n§user\n%s", env, ctx, esc_user)
                : g_strdup_printf("%s\n§user\n%s", env, esc_user);
        append_message(a, "user", msg, NULL);
    } else {
        g_autofree char *msg = g_strdup_printf("§user\n%s", esc_user);
        append_message(a, "user", msg, NULL);
    }

    return run_loop(a, cb);
}

AgentOutcome agent_resume_ask(Agent *a, const char *question_title, const char *answer,
                              const AgentCallbacks *cb) {
    g_atomic_int_set(&a->cancel, 0);
    g_clear_pointer(&a->last_error, g_free);
    g_autofree char *esc = tools_escape_sigils(answer ? answer : "");
    g_autofree char *msg = g_strdup_printf("§out ask\n%s: %s", question_title ? question_title : "",
                                           esc);
    append_message(a, "user", msg, NULL);
    return run_loop(a, cb);
}
