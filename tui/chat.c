#include "ui.h"
#include <string.h>

static void free_entry(gpointer data) {
    ChatEntry *e = data;
    g_free(e->auto_status);
    g_free(e->counts);
    g_clear_pointer(&e->details, g_ptr_array_unref);
}

static void load_details(UI *u, ChatEntry *entry) {
    if (!entry->details) {
        entry->details = g_ptr_array_new_with_free_func((GDestroyNotify)g_ptr_array_unref);
    }
    for (guint i = entry->first; i < entry->end; i++) {
        Event *e = u->events->pdata[i];
        if (e->turn > entry->loaded_through &&
            (!strcmp(e->kind, "out") || !strcmp(e->kind, "err"))) {
            GPtrArray *turn = session_activity(u->session, e->turn);
            g_ptr_array_add(entry->details, turn);
            entry->loaded_through = e->turn;
        }
    }
}

static bool is_protocol_error_body(const char *body) {
    return body && (g_str_has_prefix(body, "parse:") || g_str_has_prefix(body, "cut:") ||
                    g_str_has_prefix(body, "truncated:") ||
                    g_str_has_prefix(body, "trailing:"));
}

static char *extract_first_token_after(const char *s, const char *prefix) {
    if (!s || !g_str_has_prefix(s, prefix)) {
        return NULL;
    }
    const char *p = s + strlen(prefix);
    while (*p == ' ') {
        p++;
    }
    if (!*p) {
        return NULL;
    }
    // Stop at ` lines=`, `:`, `,`, or whitespace.
    size_t len = 0;
    while (p[len] && p[len] != '\n' && p[len] != '\r') {
        if (p[len] == ':' && (p[len + 1] == ' ' || p[len + 1] == '\0')) {
            break;
        }
        if (g_str_has_prefix(p + len, " lines=") || g_str_has_prefix(p + len, " (")) {
            break;
        }
        len++;
    }
    g_autofree char *tok = g_strndup(p, len);
    g_strstrip(tok);
    if (!*tok) {
        return NULL;
    }
    // Shorten long absolute paths to last 2 segments for clean display.
    if (strlen(tok) > 38) {
        const char *slash = strrchr(tok, '/');
        if (slash && slash > tok) {
            const char *prev = slash - 1;
            while (prev > tok && *prev != '/') {
                prev--;
            }
            return g_strdup(*prev == '/' ? prev + 1 : prev);
        }
    }
    return g_steal_pointer(&tok);
}

static char *derive_single_label(const Event *e) {
    const char *b = e->body ? e->body : "";
    if (!strcmp(e->kind, "err")) {
        if (g_str_has_prefix(b, "parse:")) {
            return g_strdup("Protocol parse error");
        }
        if (g_str_has_prefix(b, "cut:")) {
            return g_strdup("Cut error (forged §)");
        }
        if (g_str_has_prefix(b, "truncated:")) {
            return g_strdup("Truncated output");
        }
        if (g_str_has_prefix(b, "wait cancelled")) {
            return g_strdup("Wait cancelled");
        }
        size_t slen = strlen(b);
        if (slen > 48) {
            slen = 48;
            while (slen > 0 && ((unsigned char)b[slen] & 0xc0) == 0x80) {
                slen--;
            }
        }
        g_autofree char *snip = g_strndup(b, slen);
        snip[strcspn(snip, "\r\n")] = '\0';
        return g_strdup_printf("Error: %s", snip);
    }
    if (g_str_has_prefix(b, "read ")) {
        g_autofree char *path = extract_first_token_after(b, "read ");
        return path ? g_strdup_printf("Read %s", path) : g_strdup("Read file");
    }
    if (g_str_has_prefix(b, "write ")) {
        g_autofree char *path = extract_first_token_after(b, "write ");
        return path ? g_strdup_printf("Write %s", path) : g_strdup("Write file");
    }
    if (g_str_has_prefix(b, "edit ")) {
        g_autofree char *path = extract_first_token_after(b, "edit ");
        return path ? g_strdup_printf("Edit %s", path) : g_strdup("Edit file");
    }
    if (g_str_has_prefix(b, "patch ")) {
        g_autofree char *path = extract_first_token_after(b, "patch ");
        return path ? g_strdup_printf("Patch %s", path) : g_strdup("Patch file");
    }
    if (g_str_has_prefix(b, "bash ")) {
        return g_strdup("Shell command");
    }
    if (g_str_has_prefix(b, "bg ") || g_str_has_prefix(b, "bglog ") ||
        g_str_has_prefix(b, "bgkill ")) {
        return g_strdup("Background job");
    }
    if (g_str_has_prefix(b, "look attached:") || g_str_has_prefix(b, "look ")) {
        if (strchr(b, ',')) {
            return g_strdup("Inspected images");
        }
        g_autofree char *img = extract_first_token_after(b, "look attached:");
        if (img) {
            g_autofree char *base = g_path_get_basename(img);
            return g_strdup_printf("Inspected %s", base);
        }
        return g_strdup("Inspected image");
    }
    if (g_str_has_prefix(b, "grep ")) {
        return g_strdup("Search workspace");
    }
    if (g_str_has_prefix(b, "find ")) {
        return g_strdup("Find files");
    }
    if (g_str_has_prefix(b, "sub ")) {
        g_autofree char *name = extract_first_token_after(b, "sub ");
        const char *rp = strstr(b, "role=");
        g_autofree char *role = NULL;
        if (rp) {
            rp += 5;
            size_t rl = strcspn(rp, ",) \t\r\n");
            if (rl > 0) {
                role = g_strndup(rp, rl);
            }
        }
        if (name && role) {
            return g_strdup_printf("Spawned %s subagent %s", role, name);
        }
        return name ? g_strdup_printf("Spawned subagent %s", name) : g_strdup("Spawned subagent");
    }
    if (g_str_has_prefix(b, "submsg ")) {
        g_autofree char *name = extract_first_token_after(b, "submsg ");
        return name ? g_strdup_printf("Messaged subagent %s", name)
                    : g_strdup("Messaged subagent");
    }
    if (g_str_has_prefix(b, "subfree:")) {
        return g_strdup("Freed subagent");
    }
    if (g_str_has_prefix(b, "wait:") || g_str_has_prefix(b, "wait ") ||
        g_str_has_prefix(b, "§from ")) {
        const char *fr = g_str_has_prefix(b, "§from ") ? b : strstr(b, "§from ");
        if (fr) {
            fr += strlen("§from ");
            size_t nl = strcspn(fr, " \t\r\n");
            g_autofree char *name = nl ? g_strndup(fr, nl) : NULL;
            const char *vp = strstr(fr, "verdict=");
            const char *sp = strstr(fr, "status=");
            const char *tp = strstr(fr, "turns=");
            g_autofree char *verdict = NULL;
            g_autofree char *status = NULL;
            g_autofree char *turns = NULL;
            if (vp) {
                vp += 8;
                size_t vl = strcspn(vp, " \t\r\n");
                if (vl > 0) {
                    verdict = g_strndup(vp, vl);
                }
            }
            if (sp) {
                sp += 7;
                size_t sl = strcspn(sp, " \t\r\n");
                if (sl > 0) {
                    status = g_strndup(sp, sl);
                }
            }
            if (tp) {
                tp += 6;
                size_t tl = strcspn(tp, " \t\r\n");
                if (tl > 0) {
                    turns = g_strndup(tp, tl);
                }
            }
            if (name) {
                const char *badge = verdict ? verdict : (status && !g_str_equal(status, "done") ? status : NULL);
                if (badge && turns) {
                    return g_strdup_printf("Subagent %s finished (%s · %s turns)", name, badge,
                                           turns);
                }
                if (badge) {
                    return g_strdup_printf("Subagent %s finished (%s)", name, badge);
                }
                if (turns) {
                    return g_strdup_printf("Subagent %s finished (%s turns)", name, turns);
                }
                return g_strdup_printf("Subagent %s finished", name);
            }
        }
        if (strstr(b, "interrupted")) {
            return g_strdup("Wait interrupted by message");
        }
        if (strstr(b, "timeout")) {
            return g_strdup("Wait timed out");
        }
        return g_strdup("Waited for subagent");
    }
    if (g_str_has_prefix(b, "web ")) {
        return g_strdup("Web search");
    }
    if (g_str_has_prefix(b, "fetch ")) {
        return g_strdup("Fetch page");
    }
    if (g_str_has_prefix(b, "skill ")) {
        g_autofree char *sk = extract_first_token_after(b, "skill ");
        return sk ? g_strdup_printf("Load skill %s", sk) : g_strdup("Load skill");
    }
    if (g_str_has_prefix(b, "digest ")) {
        g_autofree char *p = extract_first_token_after(b, "digest ");
        return p ? g_strdup_printf("Digest %s", p) : g_strdup("Digest file");
    }
    if (g_str_has_prefix(b, "mv ")) {
        return g_strdup("Move file");
    }
    if (g_str_has_prefix(b, "rm ")) {
        return g_strdup("Remove file");
    }
    return g_strdup("Tool action");
}

static char *derive_activity_label(GPtrArray *events, guint first, guint end, bool *has_err_out) {
    int n_out_err = 0, n_reads = 0, n_writes = 0, n_bash = 0, n_look = 0, n_sub = 0, n_wait = 0,
        n_err = 0;
    const Event *only_ev = NULL;
    const Event *wait_ev = NULL;
    for (guint i = first; i < end; i++) {
        const Event *e = events->pdata[i];
        bool is_out = !strcmp(e->kind, "out");
        bool is_err = !strcmp(e->kind, "err");
        if (!is_out && !is_err) {
            continue;
        }
        only_ev = e;
        n_out_err++;
        if (is_err) {
            n_err++;
        }
        const char *b = e->body ? e->body : "";
        if (g_str_has_prefix(b, "read ")) {
            n_reads++;
        } else if (g_str_has_prefix(b, "write ") || g_str_has_prefix(b, "edit ") ||
                   g_str_has_prefix(b, "patch ") || g_str_has_prefix(b, "mv ") ||
                   g_str_has_prefix(b, "rm ")) {
            n_writes++;
        } else if (g_str_has_prefix(b, "bash ") || g_str_has_prefix(b, "bg ")) {
            n_bash++;
        } else if (g_str_has_prefix(b, "look ")) {
            n_look++;
        } else if (g_str_has_prefix(b, "sub ") || g_str_has_prefix(b, "submsg ") ||
                   g_str_has_prefix(b, "subfree:")) {
            n_sub++;
        } else if (g_str_has_prefix(b, "wait:") || g_str_has_prefix(b, "wait ") ||
                   g_str_has_prefix(b, "§from ")) {
            n_wait++;
            wait_ev = e;
        }
    }
    if (has_err_out) {
        *has_err_out = (n_err > 0);
    }
    if (n_out_err == 1 && only_ev) {
        return derive_single_label(only_ev);
    }
    if (n_wait == 1 && wait_ev && n_err == 0 && n_out_err == n_sub + n_wait) {
        return derive_single_label(wait_ev);
    }
    if (n_out_err > 0 && n_err == n_out_err) {
        return g_strdup("Tool errors");
    }
    if (n_reads == n_out_err) {
        return g_strdup_printf("Read %d files", n_reads);
    }
    if (n_writes == n_out_err) {
        return g_strdup_printf("Edited %d files", n_writes);
    }
    if (n_bash == n_out_err) {
        return g_strdup_printf("Ran %d commands", n_bash);
    }
    if (n_look == n_out_err) {
        return g_strdup("Inspected images");
    }
    GString *s = g_string_new(NULL);
    if (n_wait) {
        g_string_append(s, "Wait");
    }
    if (n_sub) {
        g_string_append_printf(s, "%ssubagent", s->len ? " & " : "Subagent");
    }
    if (n_reads) {
        g_string_append_printf(s, "%sread", s->len ? " & " : "Read");
    }
    if (n_writes) {
        g_string_append_printf(s, "%sedit", s->len ? " & " : "Edit");
    }
    if (n_bash) {
        g_string_append_printf(s, "%sshell", s->len ? " & " : "Shell");
    }
    if (n_look) {
        g_string_append_printf(s, "%sinspect", s->len ? " & " : "Inspect");
    }
    if (!s->len) {
        g_string_assign(s, "Tool actions");
    }
    return g_string_free(s, false);
}

// Replies introduce a new paragraph. Subsequent tool-only turns belong to its
// current status until another status, protocol error, or reply appears, regardless of turn IDs.
void chat_project(UI *u, bool same_conversation) {
    g_autoptr(GArray) old = u->entries;
    u->entries = g_array_new(false, false, sizeof(ChatEntry));
    g_array_set_clear_func(u->entries, free_entry);
    int group_idx = -1;
    for (guint first = 0; first < u->events->len;) {
        guint end = first;
        Event *head = u->events->pdata[first];
        while (end < u->events->len) {
            Event *e = u->events->pdata[end];
            if (e->turn != head->turn) {
                break;
            }
            if (!strcmp(e->kind, "say") || !strcmp(e->kind, "user") ||
                !strcmp(e->kind, "partial") || !strcmp(e->kind, "compact") ||
                !strcmp(e->kind, "thoughts") || !strcmp(e->kind, "reasoning")) {
                ChatEntry message = {.message = e};
                g_array_append_val(u->entries, message);
                group_idx = -1;
            }
            end++;
        }
        int timed_turn = 0;
        for (guint i = first; i < end; i++) {
            Event *e = u->events->pdata[i];
            bool status = !strcmp(e->kind, "status");
            if (!strcmp(e->kind, "ask")) {
                if (e->answer || u->question == e) {
                    ChatEntry message = {.message = e};
                    g_array_append_val(u->entries, message);
                }
                group_idx = -1;
                continue;
            }
            if (!status && strcmp(e->kind, "out") && strcmp(e->kind, "err")) {
                continue;
            }
            bool proto_err = !strcmp(e->kind, "err") && is_protocol_error_body(e->body);
            ChatEntry *group =
                group_idx >= 0 ? &g_array_index(u->entries, ChatEntry, (guint)group_idx) : NULL;
            if (!group || proto_err || (status && g_strcmp0(group->status, e->body))) {
                ChatEntry entry = {.status = status ? e->body : NULL,
                                   .explicit_status = status,
                                   .first = i};
                g_array_append_val(u->entries, entry);
                group_idx = (int)u->entries->len - 1;
                group = &g_array_index(u->entries, ChatEntry, (guint)group_idx);
            }
            group->end = i + 1;
            if (status || timed_turn != e->turn) {
                group->elapsed_us += e->elapsed_us;
                timed_turn = e->turn;
            }
            if (!status && !group->turn) {
                group->turn = e->turn;
            }
            if (proto_err) {
                group_idx = -1;
            }
        }
        first = end;
    }
    guint previous = 0;
    for (guint i = 0; i < u->entries->len; i++) {
        ChatEntry *e = &g_array_index(u->entries, ChatEntry, i);
        if (!e->turn) {
            continue;
        }
        if (!e->explicit_status) {
            e->auto_status = derive_activity_label(u->events, e->first, e->end, &e->has_error);
            e->status = e->auto_status;
        } else {
            for (guint k = e->first; k < e->end; k++) {
                Event *ev = u->events->pdata[k];
                if (!strcmp(ev->kind, "err")) {
                    e->has_error = true;
                    break;
                }
            }
        }
        e->counts = activity_summary(u->events, e->first, e->end, true);
        if (!same_conversation || !old) {
            continue;
        }
        while (previous < old->len) {
            ChatEntry *prior = &g_array_index(old, ChatEntry, previous);
            if (prior->turn > e->turn) {
                break;
            }
            previous++;
            if (prior->turn == e->turn && prior->details) {
                e->details = g_steal_pointer(&prior->details);
                e->loaded_through = prior->loaded_through;
                load_details(u, e);
                break;
            }
        }
    }
}

bool toggle_activity(UI *u, int turn, int screen_y) {
    for (guint i = u->entries->len; i > 0; i--) {
        ChatEntry *e = &g_array_index(u->entries, ChatEntry, i - 1);
        if (!e->turn || (turn && turn != e->turn)) {
            continue;
        }
        if (e->details) {
            g_clear_pointer(&e->details, g_ptr_array_unref);
            e->loaded_through = 0;
        } else {
            load_details(u, e);
            u->reveal_turn = e->turn;
            u->reveal_start = g_get_monotonic_time();
        }
        if (u->chat_scroll == 0) {
            // Was pinned to the bottom: keep following the growing activity/details.
            u->anchor_turn = 0;
            u->anchor_cmd = 0;
            u->chat_scroll = 0;
        } else {
            u->anchor_turn = e->turn;
            u->anchor_cmd = 0;
            u->anchor_y = screen_y;
        }
        g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
        u->dirty = true;
        return true;
    }
    return false;
}
