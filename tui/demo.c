#include "ui.h"
#include <string.h>

// §11.1, replayed from display data only. Each result has its own arrival.
// Recorded seconds are independent of the accelerated presentation clock.
typedef struct {
    int step;
    const char *kind, *body;
} Sample;
static const Sample sample[] = {
    {1, "user",
     "Build a small service to receive webhooks. Verify the signature and show me that it works."},
    {2, "say",
     "I’ll check the workspace first. Two choices will determine the shape of the receiver."},
    {3, "status", "Inspecting the workspace"},
    {3, "todo",
     "[~] Confirm the contract\n[ ] Build the receiver\n[ ] Test signatures\n[ ] Verify a live "
     "request"},
    {4, "command", "&read ."},
    {4, "out", "read .: 0 items"},
    {5, "ask",
     "Which framework should receive the webhook?\nFastAPI + Uvicorn | Typed async endpoint\nFlask "
     "| Synchronous endpoint\nAiohttp | Async request handler"},
    {6, "ask",
     "How should requests be authenticated?\nHMAC-SHA256 | Sign the exact request bytes\nBearer "
     "token | Match a shared credential"},
    {7, "say",
     "I’ll use **FastAPI** and verify `X-Signature` against the raw body before accepting an "
     "event."},
    {8, "status", "Building and testing the receiver"},
    {8, "todo",
     "[x] Confirm the contract\n[~] Build the receiver\n[ ] Test signatures\n[ ] Verify a live "
     "request"},
    {9, "command",
     "&write app.py\nimport hashlib\nimport hmac\nimport os\nfrom fastapi import FastAPI, Header, "
     "HTTPException, Request\n\napp = FastAPI()\nsecret = "
     "os.environ['WEBHOOK_SECRET'].encode()\n\n@app.post('/webhook')\nasync def webhook(request: "
     "Request, x_signature: str = Header('')):\n    body = await request.body()\n    digest = "
     "hmac.new(secret, body, hashlib.sha256).hexdigest()\n    if not hmac.compare_digest(digest, "
     "x_signature):\n        raise HTTPException(401, 'bad signature')\n    return {'ok': True}"},
    {9, "out", "write app.py: receiver created"},
    {10, "todo",
     "[x] Confirm the contract\n[x] Build the receiver\n[~] Test signatures\n[ ] Verify a live "
     "request"},
    {10, "command",
     "&write test_app.py\nimport hashlib, hmac\nfrom fastapi.testclient import TestClient\nfrom "
     "app import app, secret\n\nclient = TestClient(app)\nbody = b'{\"event\":\"ping\"}'\n\ndef "
     "test_valid_signature():\n    sig = hmac.new(secret, body, hashlib.sha256).hexdigest()\n    "
     "assert client.post('/webhook', content=body, headers={'X-Signature': sig}).status_code == "
     "200\n\ndef test_bad_signature():\n    assert client.post('/webhook', content=body, "
     "headers={'X-Signature': 'nope'}).status_code == 401\n\ndef test_missing_signature():\n    "
     "assert client.post('/webhook', content=body).status_code == 401"},
    {10, "out", "write test_app.py: three signature cases created"},
    {11, "command", "&bash 90\npytest -q test_app.py"},
    {11, "out", "bash (exit 0, 6.1s):\n...  [100%]\n3 passed in 0.41s"},
    {12, "say",
     "All three signature tests pass. Next I’ll send a signed request to a running server."},
    {13, "status", "Verifying the live endpoint"},
    {13, "todo",
     "[x] Confirm the contract\n[x] Build the receiver\n[x] Test signatures\n[~] Verify a live "
     "request"},
    {14, "command", "&bg apisrv ready=\"Uvicorn running\"\nuvicorn app:app --port 8080"},
    {14, "out", "bg apisrv: ready (2.4s)"},
    {15, "command",
     "&bash 15\nbody='{\"event\":\"ping\"}'\nsig=$(printf %s \"$body\" | openssl dgst -sha256 "
     "-hmac \"$WEBHOOK_SECRET\" -r | cut -d' ' -f1)\ncurl -s -w '\\nHTTP %{http_code}\\n' -H "
     "\"X-Signature: $sig\" -d \"$body\" "
     "localhost:8080/webhook"},
    {15, "out", "bash (exit 0, 0.2s):\n{\"ok\":true}\nHTTP 200"},
    {16, "command", "&bgkill apisrv"},
    {16, "out", "bgkill apisrv: stopped"},
    {17, "todo",
     "[x] Confirm the contract\n[x] Build the receiver\n[x] Test signatures\n[x] Verify a live "
     "request"},
    {17, "say",
     "### Webhook receiver ready\n\n- **3 tests passed:** valid, invalid and missing "
     "signatures.\n- The live `POST /webhook` returned **HTTP 200**. The test server is "
     "stopped.\n\nSet `WEBHOOK_SECRET` and start the receiver:\n\n```sh\nuvicorn app:app --port "
     "8080\n```"},
};
static const int seconds[] = {0, 0, 2, 0, 3, 4, 5, 2, 0, 14, 12, 6, 2, 0, 3, 1, 1, 2};
const int demo_step_count = G_N_ELEMENTS(seconds) - 1;
char *demo_diff(int step) {
    GString *patch = g_string_new(NULL);
    for (guint i = 0; i < G_N_ELEMENTS(sample) && sample[i].step <= step; i++) {
        const Sample *s = &sample[i];
        if (strcmp(s->kind, "command") || !g_str_has_prefix(s->body, "&write ")) {
            continue;
        }
        const char *path = s->body + strlen("&write "), *nl = strchr(path, '\n');
        g_autofree char *name = g_strndup(path, nl - path);
        g_auto(GStrv) lines = g_strsplit(nl + 1, "\n", -1);
        g_string_append_printf(patch,
                               "diff --git a/%s b/%s\n--- /dev/null\n+++ b/%s\n@@ -0,0 +1,%u @@\n",
                               name, name, name, g_strv_length(lines));
        for (char **line = lines; *line; line++) {
            g_string_append_printf(patch, "+%s\n", *line);
        }
    }
    if (!patch->len) {
        g_string_assign(patch, "No sample edit yet.");
    }
    return g_string_free(patch, false);
}
const char *demo_latest(int step, const char *kind) {
    for (int i = G_N_ELEMENTS(sample) - 1; i >= 0; i--) {
        if (sample[i].step <= step && !strcmp(sample[i].kind, kind)) {
            return sample[i].body;
        }
    }
    return "";
}
GPtrArray *demo_events(int step, bool details) {
    GPtrArray *events = g_ptr_array_new_with_free_func(g_free);
    gint64 cycle = 0;
    int turn = 0;
    for (guint i = 0; i < G_N_ELEMENTS(sample); i++) {
        const Sample *s = sample + i;
        if (s->step > step) {
            break;
        }
        if (s->step != turn) {
            turn = s->step;
            cycle += seconds[turn] * G_USEC_PER_SEC;
        }
        if (details && s->step != step) {
            continue;
        }
        bool extra = !strcmp(s->kind, "command");
        if (details ? (!extra && strcmp(s->kind, "out")) : extra) {
            continue;
        }
        Event *e = g_new0(Event, 1);
        *e = (Event){.kind = (char *)s->kind,
                     .body = (char *)s->body,
                     .turn = turn,
                     .elapsed_us = seconds[turn] * G_USEC_PER_SEC,
                     .cycle_us = cycle,
                     .id = (int)i + 1};
        if (!strcmp(s->kind, "ask") && step > turn) {
            e->answer = turn == 5 ? "FastAPI + Uvicorn" : "HMAC-SHA256";
        }
        g_ptr_array_add(events, e);
        if (!strcmp(s->kind, "say")) {
            cycle = 0;
        }
    }
    return events;
}
