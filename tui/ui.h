#pragma once
#include "agent.h"
#include "arena.h"
#include "config.h"
#include "gladius.h"
#include "llm.h"
#include "themes.h"
#include "updater.h"
#include <opentui.h>

#define MAX_PALETTE_MATCHES 64

typedef struct {
    GString *text;
    GByteArray *styles;
} RichText;
RichText *rich_text(const char *text, bool markdown);
RichText *rich_text_for(const char *text, const char *lang_or_path);
void rich_free(RichText *r);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(RichText, rich_free)

typedef enum {
    CHAT,
    TODO,
    ACTIVITY,
    DIFF,
    SESSIONS,
    THEMES,
    ASK,
    PROVIDERS,
    CONNECT,
    MODELS,
    EFFORT,
    SUBAGENTS,
    GLADIUS,
    PACKS,
    STUDIO,
    EDITOR,
    STATS,
    HELP,
    UPDATE
} Page;

typedef enum {
    HIT_OPEN_PAGE = 0,
    HIT_RUN_CMD,
    HIT_ACTIVITY,
    HIT_ASK,
    HIT_MODAL_PICK,
    HIT_MODAL_CLOSE,
    HIT_CONNECT_FIELD,
    HIT_CONNECT_PRESET,
    HIT_CONNECT_SAVE,
    HIT_PROVIDER_ADD,
    HIT_PROVIDER_EDIT,
    HIT_PROVIDER_MODELS,
    HIT_PROVIDER_DEL,
    HIT_SESSION_DEL,
    HIT_NOTICE_CLOSE,
    HIT_COMPOSER,
    HIT_SHOW_STATUS,
    HIT_MODELS_SWITCH_PROVIDER,
    HIT_DELETE_CONFIRM,
    HIT_CMD_TOGGLE,
    HIT_QUEUE_POP,
    HIT_QUEUE_CLEAR,
    HIT_SCROLL_BOTTOM,
    HIT_TOGGLE_REASONING,
    HIT_SUBAGENT_INSPECT,
    HIT_SUBAGENT_STOP,
    HIT_SUBAGENT_BACK,
    HIT_SUBAGENT_CHAT,
    HIT_SUBAGENT_CHAT_CLOSE,
    HIT_MODELS_REFRESH,
    HIT_GLADIUS_PREPARE,
    HIT_GLADIUS_PREPARE_CANCEL,
    HIT_GLADIUS_REFRESH,
    HIT_GLADIUS_PRUNE,
    HIT_GLADIUS_FRONTIER,
    HIT_GLADIUS_BATTLE,
    HIT_MODEL_SLOT,
    HIT_PACK_EXPAND,
    HIT_PACK_BACK,
    HIT_PACK_RELOAD,
    HIT_PROV_ROLE,
    HIT_PROV_EFFORT,
    HIT_PROV_UA,
    HIT_PROV_CTX,
    HIT_PROV_REASONING,
    HIT_PROV_AUTOTITLE,
    HIT_STUDIO_TAB,
    HIT_STUDIO_CARD,
    HIT_STUDIO_TOGGLE,
    HIT_STUDIO_CMDS,
    HIT_STUDIO_EDIT,
    HIT_STUDIO_DEL,
    HIT_STUDIO_DEL_CONFIRM,
    HIT_STUDIO_NEW,
    HIT_STUDIO_RELOAD,
    HIT_STUDIO_TEST_MCP,
    HIT_STUDIO_BACK,
    HIT_STUDIO_CMD_TOGGLE,
    HIT_EDITOR_SAVE,
    HIT_EDITOR_VALIDATE,
    HIT_EDITOR_AI_TOGGLE,
    HIT_EDITOR_FMT,
    HIT_EDITOR_SCOPE,
    HIT_EDITOR_FILENAME,
    HIT_EDITOR_LINE,
    HIT_EDITOR_AI_SEND,
    HIT_EDITOR_AI_STOP,
    HIT_EDITOR_AI_UNDO,
    HIT_EDITOR_AI_FOCUS,
    HIT_EDITOR_DISCARD_CONFIRM,
    HIT_EDITOR_CLOSE,
    HIT_UPDATE_APPLY,
    HIT_UPDATE_DISMISS,
    HIT_UPDATE_CHECK
} HitAction;

typedef struct {
    int x, y, w, arg;
    HitAction action;
    const char *cmd;
} Hit;

typedef struct {
    int y;
    int x_start;
    int x_end;
} SelectLine;

typedef struct {
    char *token; // e.g. "[Pasted ~12 lines]"
    char *text;  // full expanded text
} PastedChunk;

typedef struct {
    GPid pid;
    int fd;
    gint64 deadline;
    GString *bytes;
    char *text;
} DiffJob;

typedef struct {
    char *path;
    char *patch;
    int added;
    int removed;
} DiffFileInfo;
void diff_file_info_free(gpointer data);
GPtrArray *diff_parse_files(const char *text);
typedef struct TurnWork TurnWork;
typedef struct ModelFetchJob ModelFetchJob;
typedef struct TitleWork TitleWork;
typedef struct PrepareWork PrepareWork;
typedef struct GladiusInfoJob GladiusInfoJob;
typedef struct UpdateWork UpdateWork;
typedef struct StudioState StudioState;
typedef struct {
    const Event *message;
    const char *status;
    char *auto_status;
    bool explicit_status;
    bool has_error;
    int turn, loaded_through;
    guint first, end;
    char *counts;
    gint64 elapsed_us;
    GPtrArray *details;
} ChatEntry;
typedef struct {
    int x, y, w, h;
} Area;
typedef struct {
    Area area;
    int x1, y1, x2, y2;
    bool pressed, dragged;
} TextSelection;
typedef struct {
    char *path;
    ot_handle handle;
    uint32_t orig_w, orig_h;
    uint32_t thumb_w, thumb_h;
    guint64 seen_frame;
    bool failed;
} ImageCacheEntry;

typedef struct {
    char *path;
    int x, y, w, h;
    int vis_top, vis_bot, total_rows;
} VisibleImage;

typedef struct {
    ot_context *ctx;
    ot_handle session, buffer, scene_root;
    int w, h, px_w, px_h;
    int theme;
    ot_status error;
} Canvas;
typedef struct {
    Session *session;
    ColoConfig *config;
    Agent *agent;
    Canvas canvas;
    GString *input, *custom;
    GByteArray *paste;
    GPtrArray *pasted_chunks; // PastedChunk*
    guint paste_seq;
    size_t cursor, draft_cursor, custom_cursor;
    GPtrArray *events, *rows, *chat_rows, *sessions, *sidebar_rows;
    GArray *hits, *entries, *select_lines;
    GHashTable *image_cache;    // abs/resolved path -> ImageCacheEntry* (pruned every frame!)
    GArray *visible_images;     // VisibleImage for current frame only
    GPtrArray *chat_image_paths;// char* referenced by img_slot in current chat_rows
    guint64 frame_seq;
    int prev_chat_len;
    Area chat_area, side_area, modal_area, modal_box, ask_area, composer_area, notice_area;
    Area track;
    Area command_items;
    int command_first, command_pressed;
    int thumb_y, thumb_h, grab_offset;
    bool grabbing;
    TextSelection selected;
    gint64 last_click_time;
    int last_click_x, last_click_y, click_streak;
    gint64 copied_until;
    const char *copy_message;
    bool host_clipboard, clipboard_serving, clipboard_reading;
    ot_handle clipboard_op, clipboard_read_op;
    char *clipboard_text, *clipboard_next;
    char *todo, *status, *notice, *project, *draft, *title;
    char *live_say, *live_reasoning;
    Page page;
    GPtrArray *subagents;       // SubAgentSnapshot* (live + archived + session history)
    int subagent_detail_idx;    // -1 = list view, >= 0 = detail inspector index
    char *viewing_subagent_name;
    int viewing_subagent_round;
    SubAgentChatView *subagent_chat;
    int saved_main_chat_scroll;
    int saved_main_prev_chat_len;
    char *pack_detail_name;     // NULL = packs list view, non-NULL = inspecting pack's commands
    gint seen_swarm_seq;
    DiffJob diff;
    GPtrArray *diff_files; // DiffFileInfo* parsed from diff.text
    char *diff_file;       // selected path inside the DIFF modal
    TurnWork *work;
    TitleWork *title_work;
    int auto_titled_sid;
    GHashTable *expanded_cmds;  // GINT_TO_POINTER(cmd_key) -> toggled state inside expanded status
    GPtrArray *redo_entries;    // UndoEntry* for /redo right after /undo
    char *redo_prompt;
    bool waiting_ask;
    gint64 interrupt_until; // Double-Esc confirmation window
    // @ file mention autocomplete
    GPtrArray *workspace_files; // cached relative paths
    gint64 workspace_files_at;
    GPtrArray *mention_matches; // char*
    int mention_sel;
    size_t mention_start; // byte offset of '@' in u->input
    bool mention_dismissed;
    // /connect modal state (Name, Base URL, API Key, User-Agent)
    GString *connect_fields[4]; // 0: name, 1: base_url, 2: api_key, 3: user_agent
    size_t connect_cursor[4];
    int connect_focus;
    char *connect_edit_id; // NULL when adding new provider, else ProviderConfig.id
    char *pending_delete_provider;
    int prov_inline_edit; // 0=none, 1=global UA, 2=context window
    GString *prov_edit_buf;
    size_t prov_edit_cursor;
    StudioState *studio;
    // /model modal state
    ModelSlot model_slot;
    GString *model_filter;
    size_t model_filter_cursor;
    GPtrArray *fetched_models;  // LlmModelInfo*
    GPtrArray *filtered_models; // char* (ids shown in modal)
    ModelFetchJob *model_fetch;
    char *model_fetch_error;
    // Gladius dashboard & background prepare job state
    bool gladius_available;
    PrepareWork *prepare_work;
    char *prepare_status;
    GPtrArray *prepare_log; // char* recent prepare progress lines
    GladiusInfoJob *gladius_info_job;
    GladiusStatus *gladius_status;
    GPtrArray *gladius_accounts; // GladiusAccountInfo*
    char *gladius_info_error;
    // Auto-update background job & modal state
    UpdateWork *update_work;
    UpdateStatus update_status;
    bool update_prompt_shown;
    bool update_restart_now;
    // Hover marquee state for truncated labels
    guint64 marquee_key;
    gint64 marquee_since;
    bool marquee_active;
    // Question dock
    Event *question;
    int option, checked, ask_index, ask_total, reveal_turn;
    gint64 ask_start, reveal_start, closing;
    gint64 last_type, modal_opened, notice_opened, fade_start, anim_last;
    int fade_turn;
    double composer_lines, todo_progress;
    bool animating, editing_answer;
    bool pending_gladius_clear;
    GPtrArray *history;
    int history_index;
    char *history_draft;
    int conversation, anchor_turn, anchor_cmd, anchor_y, hover_x, hover_y;
    int chat_scroll, done_count, todo_count, chat_width, sidebar_width, active_task;
    int picked, saved_theme, pending_delete;
    int selection, scroll, max_scroll, layout_width;
    bool quit, dirty, motion, paste_too_large, art_moving, sidebar_moving;
    double art_amount, art_angle, sidebar_amount;
    gint64 art_last, palette_opened, title_start;
} UI;
typedef struct {
    const char *name, *description;
    bool arg;
} Command;
extern const Command commands[];
int palette(UI *u, int *matches);
int mention_candidates(UI *u);
void refresh(UI *u);
void chat_project(UI *u, bool same_conversation);
bool toggle_activity(UI *u, int turn, int screen_y);
void submit(UI *u);
void diff_start(DiffJob *d, const char *root);
bool diff_tick(DiffJob *d, gint64 now);
void diff_close(DiffJob *d);
void key_event(UI *u, ot_input_event e, const uint8_t *payload);
void paste_deliver(UI *u, const char *raw, size_t len);
void work_tick(UI *u, gint64 now);
void finish_work(UI *u);
void finish_title_work(UI *u);
void model_fetch_close(UI *u);
void prepare_work_close(UI *u);
void gladius_info_close(UI *u);
void update_check_start(UI *u, bool manual);
void update_apply_start(UI *u);
void update_work_close(UI *u);
void rebuild_filtered_models(UI *u);
void pasted_chunk_free(gpointer data);
bool selection_mouse(UI *u, ot_input_event e);
void selection_paint(UI *u);
void clipboard_copy_text(UI *u, const char *text);
void clipboard_paste_start(UI *u);
void clipboard_tick(UI *u);
void clipboard_close(UI *u);
void view(UI *u, gint64 now);
void exit_frame(UI *u, gint64 now);
void image_cache_clear(UI *u);
void image_cache_prune(UI *u);
bool image_draw_visible(UI *u, const ot_scene_frame_request *frame);
void amphitheatre(Canvas *c, int x, int y, int width, int height, double amount, double angle);
void rect(Canvas *c, int x, int y, int w, int h, int color);
void rect_rgb(Canvas *c, int x, int y, int w, int h, int rgb);
void label(Canvas *c, int x, int y, int w, int color, bool bold, const char *text);
void label_rgb(Canvas *c, int x, int y, int w, int rgb, bool bold, const char *text);
// Shared helpers exposed for tui/studio.c
void ui_add_hit(UI *u, int x, int y, int w, HitAction action, int arg, const char *cmd,
                bool hover_bg, bool modal_hit);
bool ui_hovered(const UI *u, int x, int y, int w);
void ui_label_marquee(UI *u, int x, int y, int w, int color, bool bold, const char *text,
                      bool active, gint64 now);
void ui_editor_line(UI *u, int x, int y, int w, const char *text, size_t cursor);
void ui_open_page(UI *u, Page page);
void ui_notice(UI *u, const char *msg);
void ui_save_config_with_notice(UI *u, const char *msg);
void ui_edit_key(UI *u, GString *input, size_t *cursor, ot_input_event e, const uint8_t *payload);
void ui_open_models_slot(UI *u, ModelSlot slot);
void ui_persist_pack_and_cmd_toggles(UI *u);
void ui_insert_text(UI *u, GString *target, size_t *cursor, const char *text, size_t len);
// Studio tile hub & fullscreen code/AI editor (tui/studio.c)
void studio_init(UI *u);
void studio_free(UI *u);
void studio_open(UI *u, int tab);
void studio_open_editor_new(UI *u, int tab);
bool studio_is_busy(const UI *u);
bool studio_tick(UI *u, gint64 now);
void studio_render(UI *u, gint64 now);
void studio_key(UI *u, ot_input_event e, const uint8_t *payload);
void studio_paste(UI *u, const char *clean, size_t len);
void studio_scroll(UI *u, int delta);
bool studio_handle_hit(UI *u, Hit hit, ot_input_event e);
void editor_render(UI *u, gint64 now);
void editor_key(UI *u, ot_input_event e, const uint8_t *payload);
void editor_paste(UI *u, const char *clean, size_t len);
void editor_scroll(UI *u, int delta);
bool editor_handle_hit(UI *u, Hit hit, ot_input_event e);
int run_tui(Session *session, ColoConfig *config, ProtocolProfile *profile, bool motion);
