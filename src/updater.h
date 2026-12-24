#pragma once
#include <glib.h>
#include <stdbool.h>

typedef enum {
    UPDATE_IDLE = 0,
    UPDATE_CHECKING,
    UPDATE_AVAILABLE,
    UPDATE_UP_TO_DATE,
    UPDATE_DOWNLOADING,
    UPDATE_VERIFYING,
    UPDATE_INSTALLING,
    UPDATE_RESTARTING,
    UPDATE_ERROR,
} UpdateState;

typedef struct {
    UpdateState state;
    char *current_version;
    char *latest_version;
    char *tag_name;
    char *release_notes;
    char *release_url;
    char *asset_name;
    char *asset_url;
    char *checksums_url;
    char *stage_dir;
    char *message;
    int progress_pct;
    bool dismissed;
    bool restart_ready;
} UpdateStatus;

typedef void (*UpdateProgressCb)(UpdateState state, int pct, const char *msg, void *userdata);

void updater_set_launch_args(int argc, char **argv);
void updater_cleanup_old_binaries(void);
char *updater_sanitize_exe_path(const char *path);
char *updater_self_exe_path(void);
const char *updater_platform_target(void);
const char *updater_state_name(UpdateState state);
bool updater_version_is_newer(const char *current, const char *candidate);
bool updater_auto_check_disabled(void);

bool updater_check_sync(UpdateStatus *out, char **err_out);
bool updater_prepare_sync(const UpdateStatus *info, UpdateProgressCb cb, void *userdata,
                          char **stage_dir_out, char **err_out);
bool updater_execute_restart(const char *stage_dir, bool strip_open, bool is_tui, char **err_out);

void update_status_clear(UpdateStatus *st);
UpdateStatus *update_status_copy(const UpdateStatus *src);
void update_status_free(UpdateStatus *st);

void updater_request_restart(const char *stage_dir, bool strip_open, bool is_tui);
bool updater_take_pending_restart(char **stage_dir_out, bool *strip_open_out, bool *is_tui_out);
