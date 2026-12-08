#pragma once
#include <glib.h>
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    CMD_GROUP_THOUGHTS = 0,
    CMD_GROUP_STATUS,
    CMD_GROUP_PLAN,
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
    PACK_ALL = 0x7fu
} CmdPack;

typedef enum { THOUGHTS_OFF = 0, THOUGHTS_OPTIONAL, THOUGHTS_REQUIRED } ThoughtsMode;
typedef enum { VISION_NATIVE = 0, VISION_PROXY, VISION_NONE } VisionMode;
typedef enum { PARSE_STRICT = 0, PARSE_LENIENT } ParseMode;

typedef struct {
    char *name;
    char *signature;
    char *description;
    CmdGroup group;
    unsigned pack;
    bool enabled;
    bool takes_header;
    bool takes_body;
    bool custom;
} CommandSpec;

typedef struct {
    char *agent_name;
    char *role_description;
    ThoughtsMode thoughts;
    bool enable_status;
    bool enable_say;
    bool require_final_say;
    bool enable_plan;
    bool enable_todo;
    bool enable_ask;
    bool enable_scratch;
    VisionMode vision;
    ParseMode parse_mode;
    bool end_required;
    bool warn_trailing;
    GPtrArray *commands; // CommandSpec*
} ProtocolProfile;

// Full customizable coding profile (thoughts=off, vision=native, scratch=on, lenient).
ProtocolProfile *profile_new_default(void);
// Strict local workbench profile matching the original v4 local grammar.
ProtocolProfile *profile_new_local(void);
// Minimal blank-slate profile (only &end enabled) for custom agents (support, trading, etc.).
ProtocolProfile *profile_new_minimal(const char *agent_name, const char *role_description);
void profile_free(ProtocolProfile *p);

void profile_set_identity(ProtocolProfile *p, const char *name, const char *role);
void profile_set_packs(ProtocolProfile *p, unsigned pack_mask);
bool profile_set_command_enabled(ProtocolProfile *p, const char *name, bool enabled);
void profile_set_thoughts(ProtocolProfile *p, ThoughtsMode mode);
void profile_set_status(ProtocolProfile *p, bool enabled);
void profile_set_say(ProtocolProfile *p, bool enabled, bool require_final);
void profile_set_plan(ProtocolProfile *p, bool enabled);
void profile_set_todo(ProtocolProfile *p, bool enabled);
void profile_set_vision(ProtocolProfile *p, VisionMode mode);
void profile_add_custom_command(ProtocolProfile *p, const char *name, const char *signature,
                                const char *description, bool takes_header, bool takes_body);
const CommandSpec *profile_find_command(const ProtocolProfile *p, const char *name, size_t len);
bool profile_has_command(const ProtocolProfile *p, const char *name);
bool profile_has_pack_enabled(const ProtocolProfile *p, unsigned pack);
unsigned profile_parse_pack_list(const char *csv, bool *ok);

// Load overrides from an INI/GKeyFile profile (e.g. colo.conf).
bool profile_load_file(ProtocolProfile *p, const char *path, char *err, size_t err_size);

// Composable prompt builder (caller frees returned string with g_free).
char *prompt_build(const ProtocolProfile *p);
