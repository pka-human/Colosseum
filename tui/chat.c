#include "ui.h"
#include <string.h>

static void free_entry(gpointer data) {
    ChatEntry *e = data;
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

// Replies introduce a new paragraph. Subsequent tool-only turns belong to its
// current status until another status or reply appears, regardless of turn IDs.
void chat_project(UI *u, bool same_conversation) {
    g_autoptr(GArray) old = u->entries;
    u->entries = g_array_new(false, false, sizeof(ChatEntry));
    g_array_set_clear_func(u->entries, free_entry);
    ChatEntry *group = NULL;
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
                group = NULL;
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
                group = NULL;
                continue;
            }
            if (!status && strcmp(e->kind, "out") && strcmp(e->kind, "err")) {
                continue;
            }
            if (!group || (status && g_strcmp0(group->status, e->body))) {
                ChatEntry entry = {.status = status ? e->body : "Activity", .first = i};
                g_array_append_val(u->entries, entry);
                group = &g_array_index(u->entries, ChatEntry, u->entries->len - 1);
            }
            group->end = i + 1;
            if (status || timed_turn != e->turn) {
                group->elapsed_us += e->elapsed_us;
                timed_turn = e->turn;
            }
            if (!status && !group->turn) {
                group->turn = e->turn;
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
        } else if (!u->work) {
            load_details(u, e);
            u->reveal_turn = e->turn;
            u->reveal_start = g_get_monotonic_time();
        } else {
            return false;
        }
        u->anchor_turn = e->turn;
        u->anchor_y = screen_y;
        g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
        u->dirty = true;
        return true;
    }
    return false;
}
