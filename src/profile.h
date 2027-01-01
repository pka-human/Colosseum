#pragma once
#include <glib.h>
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    CMD_GROUP_MEMO = 0,
    CMD_GROUP_STATUS,
    CMD_GROUP_TODO,
    CMD_GROUP_SAY,
    CMD_GROUP_ACTION,
    CMD_GROUP_ASK,
    CMD_GROUP_REPORT,
    CMD_GROUP_END
} CmdGroup;

typedef enum {
    PACK_CORE = 1u << 0,
    PACK_FS = 1u << 1,
    PACK_EXEC = 1u << 2,
    PACK_WEB = 1u << 3,
    PACK_VISION = 1u << 4,
    PACK_SUBAGENTS = 1u << 5,
    PACK_SKILLS = 1u << 6,
    PACK_MCP = 1u << 7,
    PACK_BROWSER = 1u << 8,
    PACK_ALL = 0x1ffu
} CmdPack;

typedef enum {
    CMD_HANDLER_NONE = 0,
    CMD_HANDLER_EXEC,
    CMD_HANDLER_WEBHOOK,
    CMD_HANDLER_EXTERNAL,
    CMD_HANDLER_LUA,
    CMD_HANDLER_EVENT
} CustomCommandHandler;

typedef enum { MEMO_OFF = 0, MEMO_OPTIONAL, MEMO_REQUIRED } MemoMode;
typedef enum { VISION_NATIVE = 0, VISION_PROXY, VISION_NONE } VisionMode;
typedef enum { PARSE_STRICT = 0, PARSE_LENIENT } ParseMode;

typedef enum {
    CMD_ROLE_ACTION = 0, // executable command (continues turn unless ends_turn_on_ok)
    CMD_ROLE_PASSIVE,    // host-observed metadata/note (&memo, &status, &todo, &say)
    CMD_ROLE_PAUSE,      // pauses turn waiting for host input (&ask or custom pause command)
    CMD_ROLE_TERMINAL,   // ends turn when not paired with unfinished actions (&final, &report, &done)
    CMD_ROLE_END         // frame delimiter (&end)
} CmdTurnRole;

typedef enum {
    CMD_EFFECT_NONE        = 0,
    CMD_EFFECT_READ        = 1u << 0,
    CMD_EFFECT_MUTATE      = 1u << 1,
    CMD_EFFECT_BASH        = 1u << 2,
    CMD_EFFECT_BG          = 1u << 3,
    CMD_EFFECT_ASYNC_SPAWN = 1u << 4,
    CMD_EFFECT_CLEANUP     = 1u << 5,
    CMD_EFFECT_EXEC_OTHER  = 1u << 6,
    CMD_EFFECT_NO_SUBAGENT = 1u << 7,
    CMD_EFFECT_SELF_AUTHOR = 1u << 8
} CmdEffectFlags;

typedef enum {
    TURN_END_AUTO = 0,     // profile default (require terminal if say+require_final_say or terminal cmds exist)
    TURN_END_TERMINAL_CMD, // turn only ends on CMD_ROLE_TERMINAL or successful ends_turn_on_ok action
    TURN_END_NO_ACTIONS,   // turn ends when batch has no ACTION commands (allows empty &end if allow_empty_end)
    TURN_END_SINGLE_STEP   // return AGENT_DONE after a single batch
} TurnEndPolicy;

typedef const char *(*CmdValidateFn)(char **argument, GString *body, bool lenient);

typedef struct {
    char *name;
    char *summary;
    char *body;
    char *pack_name;
} AddonSkill;

typedef struct {
    char *name;
    char *description;
    char *instructions; // Optional prompt instructions included when pack is enabled.
    char *source_path;  // Disk .ini/.lua file path for custom packs (NULL for builtins / in-memory).
    unsigned builtin_bit;
    bool builtin;
    bool enabled;
    // Optional Agent / Autonomous Addon metadata
    bool is_agent;
    char *agent_name;
    char *role_description;
    char *system_prompt;
    bool replace_system_prompt;
    bool has_scratch_override;
    bool scratch_enabled;
    char *preset_packs;        // Optional CSV of packs to keep on ("none" disables all builtins)
    char *force_enable_packs;  // Optional CSV of built-in or custom packs forced ON by agent
    char *force_disable_packs; // Optional CSV of built-in or custom packs forced OFF by agent
    char *preset_enable;       // Optional CSV of commands to force on
    char *preset_disable;      // Optional CSV of commands to force off
    int wake_interval_sec;
    char *wake_prompt;
    bool has_watcher;
    int watch_interval_sec;
    bool has_turn_end_override;
    TurnEndPolicy turn_end_policy;
    bool has_allow_empty_end_override;
    bool allow_empty_end;
    bool has_no_workspace_override;
    bool no_workspace;
    // Optional pack/agent prompt customization
    char *prompt_style;    // Optional extra bullet(s) injected into # Style when enabled
    char *prompt_section;  // Optional raw Markdown section injected after # Commands
    char *prompt_examples; // Active agent: replaces # Examples; custom pack: appends to # Examples
    bool has_lua_instructions;
    bool has_lua_prompt_style;
    bool has_lua_prompt_section;
    bool has_lua_prompt_example;
    bool has_lua_build_prompt;
} PackInfo;

typedef struct {
    char *name;
    char *signature;
    char *description;
    char *pack_name; // "core", "fs", ..., or custom pack name
    CmdGroup group;
    unsigned pack;
    bool enabled;
    bool takes_header;
    bool takes_body;
    bool custom;
    CustomCommandHandler handler_kind;
    char *handler_target; // shell command (exec) or URL (webhook)
    int timeout_sec;      // seconds; 0 = no limit; default 30
    CmdTurnRole turn_role;
    unsigned effect_flags;
    bool ends_turn_on_ok;
    bool singleton;
    bool raw_body;
    bool allow_order_flex;
    bool hoist_before_action;
    bool partial_preview;
    CmdValidateFn validate_fn;
} CommandSpec;

typedef struct {
    char *active_agent;          // "coding" (default), "chat", "custom", or custom agent name
    bool plain_chat;             // true = pure LLM chat (zero &-protocol, zero packs, custom prompt)
    char *agent_name;
    char *role_description;
    char *custom_system_prompt;  // Optional custom system prompt (appended or replacing defaults)
    bool replace_system_prompt;  // true = replace default coding harness opening/identity/style
    MemoMode memo;
    bool enable_status;
    bool enable_say;
    bool require_final_say;
    bool enable_todo;
    bool enable_ask;
    bool enable_scratch;
    VisionMode vision;
    ParseMode parse_mode;
    bool end_required;
    bool warn_trailing;
    TurnEndPolicy turn_end_policy;
    bool allow_empty_end;
    bool no_workspace;
    bool is_subagent;
    GPtrArray *commands;     // CommandSpec*
    GPtrArray *packs;        // PackInfo* (built-in + custom packs)
    GPtrArray *addon_skills; // AddonSkill* (bundled skills from installed addons)
} ProtocolProfile;

// Full customizable coding profile (memo=required, vision=native, scratch=on, lenient).
ProtocolProfile *profile_new_default(void);
// Strict local workbench profile matching the original v4 local grammar.
ProtocolProfile *profile_new_local(void);
// Minimal blank-slate profile (only &end enabled) for custom agents (support, trading, etc.).
ProtocolProfile *profile_new_minimal(const char *agent_name, const char *role_description);
// Deep copy of an existing profile (including custom packs and handlers).
ProtocolProfile *profile_clone(const ProtocolProfile *src);
void profile_free(ProtocolProfile *p);

void profile_set_identity(ProtocolProfile *p, const char *name, const char *role);
void profile_set_system_prompt(ProtocolProfile *p, const char *prompt, bool replace);
bool profile_set_agent(ProtocolProfile *p, const char *agent_name);
void profile_set_packs(ProtocolProfile *p, unsigned pack_mask);
bool profile_set_pack_enabled(ProtocolProfile *p, const char *pack_name, bool enabled);
PackInfo *profile_find_pack(const ProtocolProfile *p, const char *pack_name);
bool profile_set_command_enabled(ProtocolProfile *p, const char *name, bool enabled);
void profile_set_memo(ProtocolProfile *p, MemoMode mode);
void profile_set_status(ProtocolProfile *p, bool enabled);
void profile_set_say(ProtocolProfile *p, bool enabled, bool require_final);
void profile_set_todo(ProtocolProfile *p, bool enabled);
void profile_set_vision(ProtocolProfile *p, VisionMode mode);

void profile_add_custom_command(ProtocolProfile *p, const char *name, const char *signature,
                                const char *description, bool takes_header, bool takes_body);
void profile_add_pack_command(ProtocolProfile *p, const char *pack_name, const char *name,
                              const char *signature, const char *description, bool takes_header,
                              bool takes_body, CustomCommandHandler handler_kind,
                              const char *handler_target, int timeout_sec, bool enabled);
void profile_set_command_control(ProtocolProfile *p, const char *name, CmdTurnRole turn_role,
                                 bool ends_turn_on_ok, bool singleton, bool raw_body,
                                 unsigned effect_flags);
void profile_set_turn_control(ProtocolProfile *p, TurnEndPolicy policy, bool allow_empty_end,
                              bool no_workspace);
void profile_set_pack_turn_control(PackInfo *pk, bool has_turn_end, TurnEndPolicy policy,
                                   bool has_allow_empty_end, bool allow_empty_end,
                                   bool has_no_workspace, bool no_workspace);
void profile_set_pack_prompt(PackInfo *pk, const char *prompt_style, const char *prompt_section,
                             const char *prompt_examples, bool has_lua_instructions,
                             bool has_lua_prompt_style, bool has_lua_prompt_section,
                             bool has_lua_prompt_example, bool has_lua_build_prompt);
const CommandSpec *profile_first_terminal_command(const ProtocolProfile *p);
bool profile_has_terminal_command(const ProtocolProfile *p);
bool profile_parse_turn_end(const char *s, TurnEndPolicy *out);
const char *profile_turn_end_name(TurnEndPolicy policy);
const char *profile_turn_role_name(CmdTurnRole role);
unsigned profile_parse_effect_flags(const char *csv);

// Create or update a custom pack metadata entry (creates if missing).
PackInfo *profile_upsert_custom_pack(ProtocolProfile *p, const char *name, const char *description,
                                     const char *instructions, bool enabled,
                                     const char *source_path);
// Configure agent / autonomous metadata on an existing custom pack.
void profile_set_pack_agent(PackInfo *pk, bool is_agent, const char *agent_name,
                            const char *role_description, const char *system_prompt,
                            bool replace_system_prompt, bool has_scratch_override,
                            bool scratch_enabled, const char *preset_packs,
                            const char *preset_enable, const char *preset_disable,
                            int wake_interval_sec, const char *wake_prompt, bool has_watcher,
                            int watch_interval_sec);
// Set explicit packs forced ON / forced OFF when this agent is active (built-in or custom CSV).
void profile_set_pack_forced_packs(PackInfo *pk, const char *force_enable_packs,
                                   const char *force_disable_packs);
// Returns +1 if active agent forces pack ON, -1 if forced OFF, 0 if user-toggleable.
int profile_pack_forced_state(const ProtocolProfile *p, const char *pack_name);
// True if path resides in an `agents/` directory or is named agent.lua / agent.ini.
bool profile_path_is_agent_dir(const char *path);
// Addon-bundled skills (automatically exposed in §env and loadable via &skill <name>).
// Supports the unified Claude SKILL.md format (YAML frontmatter with `name:` and `description:`).
void profile_add_addon_skill(ProtocolProfile *p, const char *pack_name, const char *name,
                             const char *summary, const char *body);
void profile_clear_pack_skills(ProtocolProfile *p, const char *pack_name);
const AddonSkill *profile_find_addon_skill(const ProtocolProfile *p, const char *name);
// Validate a skill slug (1..64 chars, starts with alphanumeric, [a-zA-Z0-9._-], no "..").
bool profile_valid_skill_name(const char *name);
// Parse unified Claude SKILL.md YAML frontmatter (`name:`, `description:`) or plain Markdown heading.
// Returns pointer into `raw` for the clean Markdown body (frontmatter stripped when present).
const char *profile_parse_skill_markdown(const char *raw, char **name_out, char **desc_out);
// Remove all commands belonging to a custom pack (used before replacing its commands).
void profile_clear_pack_commands(ProtocolProfile *p, const char *pack_name);
// Delete a custom pack from the profile (and optionally unlink its .ini file).
bool profile_delete_custom_pack(ProtocolProfile *p, const char *pack_name, bool delete_file,
                                char *err, size_t err_size);

const CommandSpec *profile_find_command(const ProtocolProfile *p, const char *name, size_t len);
bool profile_has_command(const ProtocolProfile *p, const char *name);
bool profile_has_pack_enabled(const ProtocolProfile *p, unsigned pack);
unsigned profile_parse_pack_list(const char *csv, bool *ok);
const char *profile_handler_name(CustomCommandHandler kind);
bool profile_valid_slug(const char *name);

// Standard pack, agent & skill directories:
//   $XDG_CONFIG_HOME/colosseum/packs      and <root>/.colosseum/packs
//   $XDG_CONFIG_HOME/colosseum/agents     and <root>/.colosseum/agents
//   $XDG_CONFIG_HOME/colosseum/skills     and <root>/.colosseum/skills
char *profile_packs_dir(void);
char *profile_workspace_packs_dir(const char *workspace_root);
char *profile_agents_dir(void);
char *profile_workspace_agents_dir(const char *workspace_root);
char *profile_skills_dir(void);
char *profile_workspace_skills_dir(const char *workspace_root);

// Load a single custom pack .ini file ([pack] + [command.<name>]).
bool profile_load_pack_file(ProtocolProfile *p, const char *path, char *err, size_t err_size);
// Save an existing custom pack from the profile to disk (path or default packs dir if NULL).
bool profile_save_pack_file(ProtocolProfile *p, const char *pack_name, const char *path,
                            char *err, size_t err_size);
// Scan a directory for *.ini, *.lua, and addon folders (<dir>/pack.lua|pack.ini|agent.lua|agent.ini) and load them.
int profile_load_packs_dir(ProtocolProfile *p, const char *dir);
// Load packs and agents from global config dirs and optional workspace .colosseum dirs.
void profile_load_default_packs(ProtocolProfile *p, const char *workspace_root);
// Install a pack addon from a local .lua/.ini file, directory, or http(s) URL into global or workspace packs dir.
bool profile_install_pack_addon(ProtocolProfile *p, const char *source_path_or_url,
                                const char *workspace_root_or_null, char **installed_name_out,
                                char *err, size_t err_size);
// Install a pack addon directly from uploaded filename + file text content (used by WebUI).
bool profile_install_pack_content(ProtocolProfile *p, const char *filename, const char *content,
                                  const char *workspace_root_or_null, char **installed_name_out,
                                  char *err, size_t err_size);
// Install a pack manifest and reject agent manifests (agent self-authoring path). Forces
// packs/ destination and never activates an agent.
bool profile_install_pack_only_content(ProtocolProfile *p, const char *filename, const char *content,
                                       const char *workspace_root_or_null,
                                       char **installed_name_out, char *err, size_t err_size);
// Install a custom agent directly from uploaded filename + file text content into agents/ dir.
bool profile_install_agent_content(ProtocolProfile *p, const char *filename, const char *content,
                                   const char *workspace_root_or_null, char **installed_name_out,
                                   char *err, size_t err_size);
// Install a custom agent from a local .lua/.ini file, directory, or http(s) URL into agents/ dir.
bool profile_install_agent_addon(ProtocolProfile *p, const char *source_path_or_url,
                                 const char *workspace_root_or_null, char **installed_name_out,
                                 char *err, size_t err_size);

// Load overrides from an INI/GKeyFile profile (e.g. colo.conf).
bool profile_load_file(ProtocolProfile *p, const char *path, char *err, size_t err_size);

// Built-in pack and command registration (keeps colo-core independent of concrete C packs).
typedef struct {
    const char *name;
    const char *description;
    unsigned bit;
} ColoBuiltinPackDef;

typedef struct {
    const char *name;
    const char *signature;
    const char *description;
    CmdGroup group;
    unsigned pack;
    const char *pack_name;
    bool takes_header;
    bool takes_body;
    CmdTurnRole turn_role;
    unsigned effect_flags;
    bool ends_turn_on_ok;
    bool singleton;
    bool raw_body;
    bool allow_order_flex;
    bool hoist_before_action;
    bool partial_preview;
    CmdValidateFn validate_fn;
} ColoBuiltinCmdDef;

void profile_register_builtin_pack(const ColoBuiltinPackDef *pack,
                                   const ColoBuiltinCmdDef *cmds, size_t cmd_count);

// Optional Lua pack loader hook registered by colo-packs (NULL in bare colo-core).
typedef bool (*ProfileLuaLoadFn)(ProtocolProfile *p, const char *path, char *err, size_t err_size);
typedef bool (*ProfileLuaSetEnabledFn)(const char *path, bool enabled);
void profile_register_lua_loader(ProfileLuaLoadFn load_fn, ProfileLuaSetEnabledFn set_enabled_fn);

// Lua-free prompt composition structures & optional Lua prompt hooks (registered by colo-packs).
typedef struct {
    const char *opening;
    const char *identity;
    const char *format_rules;
    const char *protocol_rules;
    const char *protocol;      // format_rules + protocol_rules
    const char *commands;
    const char *sections;
    const char *examples;
    const char *end_of_message;
    const char *default_prompt;
    GHashTable *pack_sections; // const char* pack_name -> char* section text
} PromptParts;

typedef enum {
    LUA_PROMPT_INSTRUCTIONS = 0,
    LUA_PROMPT_STYLE,
    LUA_PROMPT_SECTION,
    LUA_PROMPT_EXAMPLE
} LuaPackPromptField;

typedef char *(*ProfileLuaPackPromptFn)(const ProtocolProfile *p, const PackInfo *pk,
                                        LuaPackPromptField field);
typedef char *(*ProfileLuaBuildPromptFn)(const ProtocolProfile *p, const PackInfo *agent_pk,
                                         const PromptParts *parts);

void profile_register_lua_prompt_hooks(ProfileLuaPackPromptFn pack_prompt_fn,
                                       ProfileLuaBuildPromptFn build_prompt_fn);
char *profile_eval_lua_pack_prompt(const ProtocolProfile *p, const PackInfo *pk,
                                   LuaPackPromptField field);
char *profile_eval_lua_build_prompt(const ProtocolProfile *p, const PackInfo *agent_pk,
                                    const PromptParts *parts);

// Pack prompt-hook registry so prompt.c stays free of hardcoded pack/tool branches.
typedef enum {
    PROMPT_SLOT_MESSAGE_FORMAT = 0,
    PROMPT_SLOT_COMM_STYLE,
    PROMPT_SLOT_PROTOCOL_ABORT,
    PROMPT_SLOT_SECTION,
    PROMPT_SLOT_EXAMPLE_KICKOFF,
    PROMPT_SLOT_EXAMPLE_FINAL
} PromptHookSlot;

typedef char *(*PackPromptHookFn)(const ProtocolProfile *p, PromptHookSlot slot, void *userdata);
void profile_register_pack_prompt_hook(const char *pack_name, PackPromptHookFn fn, void *userdata);
bool profile_collect_pack_prompt_hooks(const ProtocolProfile *p, PromptHookSlot slot, GString *out,
                                       GHashTable *by_pack_out);
bool profile_append_pack_prompt_hooks(const ProtocolProfile *p, PromptHookSlot slot, GString *out);

// Composable prompt builder (caller frees returned string with g_free).
char *prompt_build(const ProtocolProfile *p);
