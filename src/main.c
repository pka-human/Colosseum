#include "ui.h"
#include <errno.h>
#include <getopt.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static int replay(Session *s, const char *path, Finish finish, bool verbose) {
    FILE *file = !strcmp(path, "-") ? stdin : fopen(path, "rb");
    if (!file) {
        perror(path);
        return 1;
    }
    g_autofree char *raw = g_malloc(MESSAGE_LIMIT + 1);
    size_t len = fread(raw, 1, MESSAGE_LIMIT + 1, file);
    bool error = ferror(file);
    if (file != stdin) {
        fclose(file);
    }
    if (error || len > MESSAGE_LIMIT) {
        fputs("Cannot read message or input exceeds 256 KiB\n", stderr);
        return 1;
    }
    bool accepted;
    if (!session_apply(s, raw, len, finish, &accepted)) {
        fprintf(stderr, "%s\n", s->error);
        return 1;
    }
    g_autoptr(GPtrArray) events = session_turn_events(s);
    for (guint i = 0; i < events->len; i++) {
        Event *e = events->pdata[i];
        const char *kind = e->kind, *body = e->body;
        if (!strcmp(kind, "thoughts")) {
            continue;
        }
        bool section = !strcmp(kind, "err") || !strcmp(kind, "aborted") || !strcmp(kind, "out");
        if (!verbose && strcmp(kind, "say") && strcmp(kind, "status") && strcmp(kind, "partial")) {
            continue;
        }
        if (!strcmp(kind, "partial")) {
            fputs("[incomplete] ", stdout);
            if (!verbose && *body == '&' && strchr(body, ' ')) {
                body = strchr(body, ' ') + 1;
            }
        } else if (verbose) {
            printf("%s%s ", section ? "§" : "&", kind);
        }
        for (const char *p = body; *p;) {
            const char *next = g_utf8_next_char(p);
            if (g_unichar_iscntrl(g_utf8_get_char(p)) && *p != '\n' && *p != '\t') {
                fputs("�", stdout);
            } else {
                fwrite(p, 1, next - p, stdout);
            }
            p = next;
        }
        puts(!verbose && !strcmp(kind, "status") ? "..." : "");
    }
    if (!verbose) {
        g_autofree char *summary = activity_summary(events, 0, events->len, false);
        if (summary) {
            printf("- %s\n", summary);
        }
    }
    return accepted ? 0 : 2;
}
int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
    umask(0077);
    const char *root = ".", *file = NULL, *db = NULL;
    const char *model = g_getenv("COLOSSEUM_MODEL");
    bool motion = getenv("COLOSSEUM_REDUCED_MOTION") == NULL;
    Finish finish = COMPLETE;
    bool verbose = false;
    const struct option options[] = {
        {"root", 1, NULL, 'r'},    {"replay", 1, NULL, 'p'},    {"finish", 1, NULL, 'f'},
        {"memory", 0, NULL, 'm'},  {"no-motion", 0, NULL, 'n'}, {"help", 0, NULL, 'h'},
        {"verbose", 0, NULL, 'v'}, {"model", 1, NULL, 'M'},     {NULL, 0, NULL, 0}};
    int opt;
    while ((opt = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (opt) {
        case 'M':
            model = optarg;
            break;
        case 'r':
            root = optarg;
            break;
        case 'p':
            file = optarg;
            break;
        case 'm':
            db = ":memory:";
            break;
        case 'v':
            verbose = true;
            break;
        case 'n':
            motion = false;
            break;
        case 'f':
            if (!finish_parse(optarg, &finish)) {
                fputs("Unknown finish reason\n", stderr);
                return 2;
            }
            break;
        case 'h':
            puts("Colosseum 0.1 · local harness\ncolosseum [--root DIR] [--memory] "
                 "[--no-motion] [--model SOURCE_NAME]\ncolosseum --replay FILE|- [--verbose] "
                 "[--finish "
                 "complete|length|error|filter|unknown]\n\nInside the TUI: / opens commands, /demo "
                 "replays a sample coding session, Ctrl+Q quits.");
            return 0;
        default:
            return 2;
        }
    }
    if (optind != argc || (!file && (finish != COMPLETE || verbose))) {
        fputs("See --help for usage\n", stderr);
        return 2;
    }
    Session s;
    if (!session_open(&s, root, db)) {
        fprintf(stderr, "Colosseum: %s\n", s.error);
        session_close(&s);
        return 1;
    }
    g_autofree char *source = g_utf8_make_valid(model && *model ? model : "offline", -1);
    int code = file ? replay(&s, file, finish, verbose) : run_tui(&s, motion, source);
    session_close(&s);
    return code;
}
