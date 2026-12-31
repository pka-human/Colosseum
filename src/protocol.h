#pragma once
#include "profile.h"
#include <glib.h>
#include <stdbool.h>
#include <stddef.h>

#define MESSAGE_LIMIT (256 * 1024)

typedef enum { COMPLETE, LENGTH, STREAM_ERROR, FILTER, UNKNOWN } Finish;

typedef struct {
    const char *name;
    char *argument;
    GString *body;
    int line;
} Block;

typedef struct {
    GPtrArray *blocks;
    size_t kept_bytes;      // Raw transcript prefix, before a forged section.
    char *issue, *detail;   // Gate diagnostic; parse errors clear the entire batch.
    char *partial;          // Display only. Never becomes authoritative state.
    char *trailing_preview; // First non-empty line ignored after &end in lenient mode.
    bool trailing_after_end;
    bool mid_batch_end; // True when lenient mode recovered valid commands after an early &end.
    bool only_end;
    bool ended;
} Batch;

typedef struct {
    char *url;    // data:<mime>;base64,... or https://...
    char *detail; // "low", "high", or NULL
} ToolImage;

void tool_image_free(gpointer data);

Batch *protocol_parse(const char *data, size_t size, Finish finish);
Batch *protocol_parse_with_profile(const char *data, size_t size, Finish finish,
                                   const ProtocolProfile *profile);
bool protocol_line_starts_with_leaked_tool_markup(const char *line);
bool protocol_has_leaked_tool_markup(const char *raw);
void batch_free(Batch *batch);
const char *finish_name(Finish finish);
bool finish_parse(const char *s, Finish *finish);

// Escape protocol sigils at column 0 in tool/external output body.
char *tools_escape_sigils(const char *text);

// Helper: parse command header tokens respecting double quotes.
GPtrArray *tools_tokenize(const char *header);
