#include "agent.h"
#include "config.h"
#include "gladius.h"
#include "ui.h"
#include <errno.h>
#include <getopt.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#ifndef COLOSSEUM_VERSION
#define COLOSSEUM_VERSION "1.2.0"
#endif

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
        if (!strcmp(kind, "thoughts") || !strcmp(kind, "reasoning")) {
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
                fputs("", stdout);
            } else {
                fwrite(p, 1, (size_t)(next - p), stdout);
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

static void headless_on_status(const char *st, void *ud) {
    bool verbose = *(bool *)ud;
    if (verbose && st && *st) {
        fprintf(stderr, "· %s...\n", st);
    }
}

static int run_headless(Session *s, ColoConfig *cfg, ProtocolProfile *prof, GPtrArray *prompts,
                        bool compact_between, bool verbose) {
    Agent *agent = agent_new(s, cfg, prof);
    AgentCallbacks cb = {.on_status = headless_on_status, .userdata = &verbose};
    int exit_code = 0;
    for (guint i = 0; i < prompts->len; i++) {
        const char *prompt = prompts->pdata[i];
        session_note(s, prompt);
        AgentOutcome out = agent_run_user(agent, prompt, &cb);
        g_autofree char *say = session_latest(s, "say");
        if (say && *say) {
            printf("%s\n", say);
        }
        if (verbose) {
            const AgentStats *st = &agent->stats;
            int hit_pct = st->total_prompt_tokens > 0
                              ? (int)((st->total_cached_tokens * 100) / st->total_prompt_tokens)
                              : 0;
            g_autofree char *reasoning = session_latest(s, "reasoning");
            fprintf(stderr,
                    "[turn %u] epoch=%d steps=%d in=%d out=%d cached=%d (total_in=%" G_GINT64_FORMAT
                    " total_cached=%" G_GINT64_FORMAT " %d%%) reasoning_chars=%zu\n",
                    i + 1, st->epoch, st->steps, st->last_prompt_tokens, st->last_completion_tokens,
                    st->last_cached_tokens, st->total_prompt_tokens, st->total_cached_tokens,
                    hit_pct, reasoning ? strlen(reasoning) : 0);
        }
        if (out == AGENT_ERROR) {
            fprintf(stderr, "colo: %s\n", agent->last_error ? agent->last_error : "agent error");
            exit_code = 1;
            break;
        }
        if (compact_between && i + 1 < prompts->len) {
            g_autofree char *csum = NULL;
            bool ok = agent_compact(agent, "manual", &cb, &csum);
            fprintf(stderr, "[compact] ok=%d %s\n", ok ? 1 : 0, csum ? csum : "");
        }
    }
    agent_free(agent);
    return exit_code;
}

static ProtocolProfile *build_profile_from_cli(const ColoConfig *cfg, bool for_print_prompt,
                                               const char *profile_path, const char *agent_name,
                                               const char *agent_role, const char *packs_csv,
                                               const char *enable_csv, const char *disable_csv,
                                               int thoughts_opt, int status_opt, int say_opt,
                                               char *err, size_t err_size) {
    ProtocolProfile *prof = for_print_prompt ? profile_new_default() : agent_default_profile(cfg);
    if (profile_path) {
        if (!profile_load_file(prof, profile_path, err, err_size)) {
            profile_free(prof);
            return NULL;
        }
    }
    profile_set_identity(prof, agent_name, agent_role);
    if (packs_csv) {
        bool ok = true;
        unsigned mask = profile_parse_pack_list(packs_csv, &ok);
        if (!ok) {
            snprintf(err, err_size, "unknown pack in --packs=%s", packs_csv);
            profile_free(prof);
            return NULL;
        }
        profile_set_packs(prof, mask);
    }
    if (thoughts_opt >= 0) {
        profile_set_thoughts(prof, (ThoughtsMode)thoughts_opt);
    }
    if (status_opt == 0) {
        profile_set_status(prof, false);
    }
    if (say_opt == 0) {
        profile_set_say(prof, false, false);
    }
    if (disable_csv) {
        g_auto(GStrv) parts = g_strsplit(disable_csv, ",", -1);
        for (char **it = parts; *it; it++) {
            char *s = g_strstrip(*it);
            if (*s) {
                profile_set_command_enabled(prof, s, false);
            }
        }
    }
    if (enable_csv) {
        g_auto(GStrv) parts = g_strsplit(enable_csv, ",", -1);
        for (char **it = parts; *it; it++) {
            char *s = g_strstrip(*it);
            if (*s) {
                profile_set_command_enabled(prof, s, true);
            }
        }
    }
    return prof;
}

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
    umask(0077);
    const char *root = ".", *file = NULL, *db = NULL;
    const char *profile_path = NULL, *agent_name = NULL, *agent_role = NULL;
    const char *packs_csv = NULL, *enable_csv = NULL, *disable_csv = NULL;
    const char *cli_url = NULL, *cli_key = NULL, *cli_model = NULL, *cli_effort = NULL;
    const char *cli_model_explore = NULL, *cli_model_work = NULL;
    const char *cli_model_review = NULL, *cli_model_title = NULL;
    const char *cli_gladius_bin = NULL, *cli_gladius_account = NULL;
    bool cli_gladius = false;
    bool motion = getenv("COLOSSEUM_REDUCED_MOTION") == NULL;
    Finish finish = COMPLETE;
    bool verbose = false, print_prompt = false, compact_between = false;
    int thoughts_opt = -1, status_opt = -1, say_opt = -1, auto_title_opt = -1;
    g_autoptr(GPtrArray) prompts = g_ptr_array_new();

    enum {
        OPT_PROFILE = 1000,
        OPT_NAME,
        OPT_ROLE,
        OPT_PACKS,
        OPT_ENABLE,
        OPT_DISABLE,
        OPT_NO_THOUGHTS,
        OPT_WITH_THOUGHTS,
        OPT_NO_STATUS,
        OPT_NO_SAY,
        OPT_NO_AUTO_TITLE,
        OPT_AUTO_TITLE,
        OPT_PRINT_PROMPT,
        OPT_BASE_URL,
        OPT_API_KEY,
        OPT_EFFORT,
        OPT_PROMPT,
        OPT_COMPACT_BETWEEN,
        OPT_GLADIUS,
        OPT_GLADIUS_BIN,
        OPT_GLADIUS_ACCOUNT,
        OPT_MODEL_EXPLORE,
        OPT_MODEL_WORK,
        OPT_MODEL_REVIEW,
        OPT_MODEL_TITLE
    };
    const struct option options[] = {
        {"root", 1, NULL, 'r'},
        {"replay", 1, NULL, 'p'},
        {"finish", 1, NULL, 'f'},
        {"memory", 0, NULL, 'm'},
        {"no-motion", 0, NULL, 'n'},
        {"help", 0, NULL, 'h'},
        {"version", 0, NULL, 'V'},
        {"verbose", 0, NULL, 'v'},
        {"model", 1, NULL, 'M'},
        {"model-explore", 1, NULL, OPT_MODEL_EXPLORE},
        {"model-work", 1, NULL, OPT_MODEL_WORK},
        {"model-review", 1, NULL, OPT_MODEL_REVIEW},
        {"model-title", 1, NULL, OPT_MODEL_TITLE},
        {"base-url", 1, NULL, OPT_BASE_URL},
        {"api-key", 1, NULL, OPT_API_KEY},
        {"effort", 1, NULL, OPT_EFFORT},
        {"prompt", 1, NULL, OPT_PROMPT},
        {"compact-between", 0, NULL, OPT_COMPACT_BETWEEN},
        {"gladius", 0, NULL, OPT_GLADIUS},
        {"gladius-bin", 1, NULL, OPT_GLADIUS_BIN},
        {"gladius-account", 1, NULL, OPT_GLADIUS_ACCOUNT},
        {"profile", 1, NULL, OPT_PROFILE},
        {"name", 1, NULL, OPT_NAME},
        {"role", 1, NULL, OPT_ROLE},
        {"packs", 1, NULL, OPT_PACKS},
        {"enable", 1, NULL, OPT_ENABLE},
        {"disable", 1, NULL, OPT_DISABLE},
        {"no-thoughts", 0, NULL, OPT_NO_THOUGHTS},
        {"with-thoughts", 0, NULL, OPT_WITH_THOUGHTS},
        {"no-status", 0, NULL, OPT_NO_STATUS},
        {"no-say", 0, NULL, OPT_NO_SAY},
        {"no-auto-title", 0, NULL, OPT_NO_AUTO_TITLE},
        {"auto-title", 0, NULL, OPT_AUTO_TITLE},
        {"print-prompt", 0, NULL, OPT_PRINT_PROMPT},
        {NULL, 0, NULL, 0}};
    int opt;
    while ((opt = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (opt) {
        case 'M':
            cli_model = optarg;
            break;
        case OPT_BASE_URL:
            cli_url = optarg;
            break;
        case OPT_API_KEY:
            cli_key = optarg;
            break;
        case OPT_EFFORT:
            cli_effort = optarg;
            break;
        case OPT_PROMPT:
            g_ptr_array_add(prompts, (gpointer)optarg);
            break;
        case OPT_COMPACT_BETWEEN:
            compact_between = true;
            break;
        case OPT_GLADIUS:
            cli_gladius = true;
            break;
        case OPT_GLADIUS_BIN:
            cli_gladius_bin = optarg;
            break;
        case OPT_GLADIUS_ACCOUNT:
            cli_gladius_account = optarg;
            break;
        case OPT_MODEL_EXPLORE:
            cli_model_explore = optarg;
            break;
        case OPT_MODEL_WORK:
            cli_model_work = optarg;
            break;
        case OPT_MODEL_REVIEW:
            cli_model_review = optarg;
            break;
        case OPT_MODEL_TITLE:
            cli_model_title = optarg;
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
        case OPT_PROFILE:
            profile_path = optarg;
            break;
        case OPT_NAME:
            agent_name = optarg;
            break;
        case OPT_ROLE:
            agent_role = optarg;
            break;
        case OPT_PACKS:
            packs_csv = optarg;
            break;
        case OPT_ENABLE:
            enable_csv = optarg;
            break;
        case OPT_DISABLE:
            disable_csv = optarg;
            break;
        case OPT_NO_THOUGHTS:
            thoughts_opt = THOUGHTS_OFF;
            break;
        case OPT_WITH_THOUGHTS:
            thoughts_opt = THOUGHTS_REQUIRED;
            break;
        case OPT_NO_STATUS:
            status_opt = 0;
            break;
        case OPT_NO_SAY:
            say_opt = 0;
            break;
        case OPT_NO_AUTO_TITLE:
            auto_title_opt = 0;
            break;
        case OPT_AUTO_TITLE:
            auto_title_opt = 1;
            break;
        case OPT_PRINT_PROMPT:
            print_prompt = true;
            break;
        case 'V':
            puts("Colosseum (colo) " COLOSSEUM_VERSION);
            return 0;
        case 'h':
            puts("Colosseum (colo) " COLOSSEUM_VERSION " · composable AI coding agent harness\n"
                 "colo [--root DIR] [--memory] [--no-motion] [--no-auto-title] [--version]\n"
                 "     [--base-url URL] [--api-key KEY] [--model ID] [--effort off|low|medium|high]\n"
                 "     [--model-explore ID] [--model-work ID] [--model-review ID] [--model-title ID]\n"
                 "     [--gladius] [--gladius-bin PATH] [--gladius-account ID]\n"
                 "colo --prompt TEXT [--prompt TEXT ...] [--compact-between] [--verbose]\n"
                 "colo --replay FILE|- [--verbose] [--finish complete|length|error|filter|unknown]\n"
                 "colo --print-prompt [--profile FILE] [--name NAME] [--role ROLE]\n"
                 "                    [--packs core,fs,exec,web,vision,subagents,skills|none]\n"
                 "                    [--enable CMD,...] [--disable CMD,...]\n"
                 "                    [--no-thoughts|--with-thoughts] [--no-status] [--no-say]\n\n"
                 "Inside the TUI: /connect sets endpoint & API key, /gladius connects Arena.ai,\n"
                 "/prepare prepares frontier chats, /model picks direct or prepared models,\n"
                 "/effort sets reasoning effort, /compact compacts context, Ctrl+Q quits.");
            return 0;
        default:
            return 2;
        }
    }
    if (optind != argc || (!file && !print_prompt && !prompts->len && (finish != COMPLETE || verbose))) {
        fputs("See --help for usage\n", stderr);
        return 2;
    }

    ColoConfig *cfg = config_load();
    if (cli_gladius) {
        ProviderConfig *gp = config_find_provider(cfg, "gladius");
        const char *gurl = cli_url ? cli_url : (gp && gp->base_url ? gp->base_url : "");
        const char *gkey = cli_key ? cli_key : (gp && gp->api_key ? gp->api_key : "");
        const char *gmod =
            cli_model ? cli_model : (gp && gp->model && *gp->model ? gp->model : "frontier");
        const char *gbin =
            cli_gladius_bin ? cli_gladius_bin : (gp && gp->gladius_bin ? gp->gladius_bin : "");
        const char *gacc = cli_gladius_account
                               ? cli_gladius_account
                               : (gp && gp->gladius_account ? gp->gladius_account : "");
        bool auto_start = (!gurl || !*gurl);
        config_upsert_gladius(cfg, "gladius", "Gladius (Arena.ai)", gurl, gkey, gmod, gbin, gacc,
                              auto_start);
        config_select_provider(cfg, "gladius");
    } else {
        if (cli_url) {
            config_set_base_url(cfg, cli_url);
        }
        if (cli_key) {
            config_set_api_key(cfg, cli_key);
        }
        if (cli_model) {
            config_set_model(cfg, cli_model);
        }
        if (cli_gladius_bin) {
            config_set_gladius_bin(cfg, cli_gladius_bin);
        }
        if (cli_gladius_account) {
            config_set_gladius_account(cfg, cli_gladius_account);
        }
    }
    if (cli_model_explore) {
        g_autofree char *merr = NULL;
        if (!config_set_slot_model(cfg, MODEL_SLOT_EXPLORE, cli_model_explore, &merr)) {
            fprintf(stderr, "colo: --model-explore: %s\n", merr ? merr : "invalid model");
            config_free(cfg);
            return 2;
        }
    }
    if (cli_model_work) {
        g_autofree char *merr = NULL;
        if (!config_set_slot_model(cfg, MODEL_SLOT_WORK, cli_model_work, &merr)) {
            fprintf(stderr, "colo: --model-work: %s\n", merr ? merr : "invalid model");
            config_free(cfg);
            return 2;
        }
    }
    if (cli_model_review) {
        g_autofree char *merr = NULL;
        if (!config_set_slot_model(cfg, MODEL_SLOT_REVIEW, cli_model_review, &merr)) {
            fprintf(stderr, "colo: --model-review: %s\n", merr ? merr : "invalid model");
            config_free(cfg);
            return 2;
        }
    }
    if (cli_model_title) {
        g_autofree char *merr = NULL;
        if (!config_set_slot_model(cfg, MODEL_SLOT_TITLE, cli_model_title, &merr)) {
            fprintf(stderr, "colo: --model-title: %s\n", merr ? merr : "invalid model");
            config_free(cfg);
            return 2;
        }
    }
    if (cli_effort && !config_set_effort(cfg, cli_effort)) {
        fputs("Unknown effort. Expected: off, low, medium, or high.\n", stderr);
        config_free(cfg);
        return 2;
    }
    if (thoughts_opt == THOUGHTS_REQUIRED) {
        cfg->thoughts_protocol = true;
    } else if (thoughts_opt == THOUGHTS_OFF) {
        cfg->thoughts_protocol = false;
    }
    if (auto_title_opt == 0) {
        cfg->auto_title = false;
    } else if (auto_title_opt == 1) {
        cfg->auto_title = true;
    }

    char perr[256] = {0};
    ProtocolProfile *prof = build_profile_from_cli(
        cfg, print_prompt, profile_path, agent_name, agent_role, packs_csv, enable_csv, disable_csv,
        thoughts_opt, status_opt, say_opt, perr, sizeof perr);
    if (!prof) {
        fprintf(stderr, "colo: profile error: %s\n", perr);
        config_free(cfg);
        return 2;
    }

    if (print_prompt) {
        g_autofree char *prompt = prompt_build(prof);
        fputs(prompt, stdout);
        profile_free(prof);
        config_free(cfg);
        return 0;
    }

    Session s;
    if (!session_open(&s, root, db)) {
        fprintf(stderr, "Colosseum: %s\n", s.error);
        session_close(&s);
        profile_free(prof);
        config_free(cfg);
        return 1;
    }

    int code = 0;
    if (file) {
        code = replay(&s, file, finish, verbose);
        profile_free(prof);
    } else if (prompts->len > 0) {
        code = run_headless(&s, cfg, prof, prompts, compact_between, verbose);
    } else {
        code = run_tui(&s, cfg, prof, motion);
    }
    session_close(&s);
    gladius_shutdown();
    config_free(cfg);
    return code;
}
