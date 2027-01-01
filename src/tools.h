#pragma once
#include "protocol.h"
#include <glib.h>
#include <stdbool.h>

struct ColoConfig;
struct BrowserSession;

typedef char *(*ToolExternalFn)(const CommandSpec *spec, const char *argument, const char *body,
                                const char **kind, void *userdata);

// Optional bridge to the owning agent so Lua packs can wait on model/timer/subagent events.
// timeout_sec == 0 waits without a deadline; from_csv may be NULL.
typedef char *(*ToolWaitFn)(void *userdata, int timeout_sec, bool wait_all, const char *from_csv,
                            const char **kind);

// Optional cooperative yield predicate (true when a user/parent steering message is queued).
typedef bool (*ToolYieldFn)(void *userdata);

typedef struct {
    int root_fd;
    char *root_path;
    GHashTable *read_hashes;    // path_key -> sha256 hex (stale check, owned unless shared)
    GMutex *hash_lock;          // optional external mutex when sharing read_hashes with subagents
    bool owns_read_hashes;
    GHashTable *read_ranges;    // "path_key:lo-hi" -> ReadCacheEntry*
    GHashTable *bg_jobs;        // name -> BgJob*
    GPtrArray *pending_images;  // ToolImage* queued by &look for next user message
    GPtrArray *owns_globs;      // optional char* glob patterns for work subagent writes
    GPtrArray *changed_files;   // char* ("write path", "edit path", ...) tracked by harness
    GPtrArray *loaded_skills;   // char* loaded skill names in current epoch
    bool read_only;             // true for explore subagent (no writes, no bash)
    bool review_mode;           // true for review subagent (can only write .colosseum/tmp/)
    bool lua_sandbox_confined;  // confines &lua strictly to root_path and disables colo.exec
    const struct ColoConfig *llm_config; // optional LLM config for &digest / &fetch extraction
    int step;
    int bg_seq;
    int web_calls;
    int fetch_calls;
    int unchanged_hits;
    volatile gint *cancel_flag; // optional external cancellation flag
    void (*on_before_mutate)(const char *abs_path, void *userdata);
    void *mutate_userdata;
    ToolExternalFn on_external_tool;
    void *external_userdata;
    ToolWaitFn on_wait;
    void *wait_userdata;
    ToolYieldFn should_yield;
    void *yield_userdata;
    struct BrowserSession *browser;
    GHashTable *pack_states; // char* pack_key -> PackStateEntry*
} ToolContext;

void *tool_context_get_pack_state(ToolContext *tc, const char *key);
void tool_context_set_pack_state(ToolContext *tc, const char *key, void *state,
                                 GDestroyNotify destroy_fn, void (*reset_fn)(void *state));

ToolContext *tool_context_new(int root_fd, const char *root_path);
void tool_context_set_root(ToolContext *tc, int root_fd, const char *root_path);
void tool_context_close_browser(ToolContext *tc);
void tool_context_free(ToolContext *tc);
const char *tools_active_shell_desc(void);
void tool_context_reset_epoch(ToolContext *tc);
void tool_context_set_cancel(ToolContext *tc, volatile gint *cancel_flag);
void tool_context_set_mutate_hook(ToolContext *tc,
                                  void (*cb)(const char *abs_path, void *userdata),
                                  void *userdata);
void tool_context_set_external_hook(ToolContext *tc, ToolExternalFn fn, void *userdata);
void tool_context_set_wait_hook(ToolContext *tc, ToolWaitFn fn, void *userdata);
void tool_context_set_yield_hook(ToolContext *tc, ToolYieldFn fn, void *userdata);
void tool_context_set_llm(ToolContext *tc, const struct ColoConfig *cfg);
void tool_context_share_hashes(ToolContext *tc, GHashTable *shared_hashes, GMutex *lock);
void tool_context_set_owns(ToolContext *tc, const char *csv_globs);
bool tools_glob_match(const char *pattern, const char *path);
GPtrArray *tool_context_take_images(ToolContext *tc);
bool tool_context_attach_image(ToolContext *tc, const char *path_or_url, const char *detail,
                               char *err, size_t err_size);
bool tool_context_attach_image_bytes(ToolContext *tc, const unsigned char *bytes, size_t len,
                                     const char *hint_name_or_mime, const char *detail, char *err,
                                     size_t err_size);
// Poll background jobs for newly exited ones (returns array of char* messages, or NULL).
GPtrArray *tool_context_poll_bg_exits(ToolContext *tc);
bool tool_context_has_running_bg(ToolContext *tc);
bool tool_context_is_bg_running(ToolContext *tc, const char *name);
char *tool_context_describe_bg(ToolContext *tc);
char *tool_context_describe_bg_brief(ToolContext *tc);
char *tool_context_describe_registry(ToolContext *tc);
char *tool_context_describe_skills(ToolContext *tc);

// Execute one protocol action block. Sets *kind to "out" or "err", returns newly allocated
// result text (without leading "§out " / "§err " prefix, matching Session event format).
char *tool_execute(ToolContext *tc, const Block *block, const char **kind);
char *tool_execute_with_profile(ToolContext *tc, const ProtocolProfile *prof, const Block *block,
                                const char **kind);

// Structured metadata for an available skill (workspace, global, addon, or built-in).
typedef struct {
    char *name;        // slug used with &skill <name>
    char *description; // one-line summary (from YAML frontmatter description: or first heading)
    char *source;      // "workspace" | "global" | "addon" | "builtin"
    char *path;        // file path for workspace/global skills, pack name for addon, or ""
    char *pack_name;   // non-NULL for addon skills
    bool is_folder;    // true when loaded from <dir>/<slug>/SKILL.md
    gsize size_bytes;  // raw file/body size in bytes
} SkillInfo;

void skill_info_free(gpointer data);

// Collect all available skills (workspace > global > addon > built-in) in deterministic order.
// Returns GPtrArray* of SkillInfo* (never NULL; owns elements via skill_info_free).
GPtrArray *tools_collect_skills(const char *root_path, const ProtocolProfile *prof);

// List available skills from workspace/global skills dirs + addon skills + built-in skills.
char *tools_list_skills(const char *root_path);
char *tools_list_skills_for_profile(const char *root_path, const ProtocolProfile *prof);

// Install/save a Markdown skill file (supports Claude YAML frontmatter name:/description:)
// into global (<config>/colosseum/skills) or workspace (<root>/.colosseum/skills).
bool tools_install_skill_content(const char *filename, const char *content,
                                 const char *workspace_root_or_null, char **installed_name_out,
                                 char **installed_path_out, char *err, size_t err_size);
// Read raw source content of an installed global or workspace skill.
bool tools_read_skill_source(const char *root_path, const char *name, const char *scope_or_null,
                             char **content_out, char **path_out, char **source_out, char *err,
                             size_t err_size);
// Read raw Markdown source of any skill (workspace, global, addon-bundled, or built-in).
// Sets `*readonly_out` to true for built-in and addon-bundled skills, false for disk skills.
bool tools_read_skill_source_for_profile(const char *root_path, const ProtocolProfile *prof,
                                         const char *name, const char *scope_or_null,
                                         char **content_out, char **path_out, char **source_out,
                                         bool *readonly_out, char *err, size_t err_size);
// Delete an installed global or workspace skill (flat .md file or <slug>/SKILL.md folder).
bool tools_delete_skill(const char *root_path, const char *name, const char *scope_or_null,
                        char *err, size_t err_size);

// Remove stale Colosseum-owned temporary files/directories older than max_age_sec inside
// tmp_dir (defaults to g_get_tmp_dir() / 24h when called via tools_cleanup_stale_temp()).
// Returns the number of top-level/child entries removed.
int tools_cleanup_stale_temp_in_dir(const char *tmp_dir, gint64 max_age_sec);
void tools_cleanup_stale_temp(void);

// Remove stale files and empty subdirectories older than max_age_sec inside
// <workspace_root>/.colosseum/tmp/ (never touches .colosseum/sketchpad/ or other files).
// Returns the number of stale entries removed.
int tools_cleanup_stale_workspace_tmp_in_dir(const char *workspace_root, gint64 max_age_sec);
void tools_cleanup_stale_workspace_tmp(const char *workspace_root);
