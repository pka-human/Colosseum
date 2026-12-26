  // ---------- Backend Hub ----------

  function renderBackendView() {
    const base = window.location.origin;
    $("api-base-badge").textContent = base;
    const snippets: Record<string, string> = {
      curl: `# 1. Start headless API-only server on any IP/port with auth token
colo serve --api-only --host 0.0.0.0 --port 8080 --token my-secret

# 2. Switch active agent (coding | chat | custom | <agent>)
curl -sS -X PATCH ${base}/api/profile \\
  -H "Authorization: Bearer my-secret" \\
  -H "Content-Type: application/json" \\
  -d '{"agent":"chat","system_prompt":"Be concise and factual."}'

# 3. Wake an autonomous agent with an external event
curl -sS -X POST ${base}/api/event \\
  -H "X-API-Key: my-secret" \\
  -H "Content-Type: application/json" \\
  -d '{"source":"webhook","message":"BTC crossed $70,000"}'

# 4. Run a stateless task with selected packs
curl -sS ${base}/api/run \\
  -H "Content-Type: application/json" \\
  -d '{"prompt":"Summarize README.md","packs":["core","fs"]}'`,

      python: `import requests

BASE = "${base}"

# Register a custom pack backed by your own webhook
requests.post(f"{BASE}/api/packs", json={
    "name": "crm",
    "description": "Customer support tools",
    "enabled": True,
    "commands": [{
        "name": "lookup_ticket",
        "signature": "&lookup_ticket <ticket-id>",
        "description": "Fetch support ticket details.",
        "handler": "webhook",
        "target": "http://127.0.0.1:9000/tools/lookup_ticket",
        "takes_header": True,
        "takes_body": False,
    }],
})

# Run Colosseum headlessly using only core + crm packs
res = requests.post(f"{BASE}/api/run", json={
    "prompt": "Check ticket #4201 and summarize status",
    "packs": ["core", "crm"],
}).json()
print(res["say"], res["stats"])`,

      js: `// Stream live events via SSE + send a message
const base = "${base}";
const es = new EventSource(\`\${base}/api/events\`);
es.addEventListener("status", (e) => console.log("status:", JSON.parse(e.data)));
es.addEventListener("say", (e) => console.log("say:", JSON.parse(e.data).text));
es.addEventListener("external_tool_call", async (e) => {
  const call = JSON.parse(e.data);
  await fetch(\`\${base}/api/tool-calls/\${call.call_id}\`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ ok: true, output: \`Handled \${call.command}(\${call.argument})\` }),
  });
});

// Or one-shot JSON call:
const r = await fetch(\`\${base}/api/run\`, {
  method: "POST",
  headers: { "Content-Type": "application/json" },
  body: JSON.stringify({ prompt: "List files", packs: ["core", "fs"] }),
}).then((x) => x.json());
console.log(r.say, r.stats);`,

      stdio: `# Zero-port embedded backend over stdin/stdout NDJSON pipes:
colo stdio --root . --packs core,fs

# Send JSON lines to stdin:
{"type": "packs"}
{"type": "pack_toggle", "pack": "web", "enabled": false}
{"type": "run", "prompt": "Check CMakeLists.txt version"}
{"type": "quit"}

# Or one-shot JSON CLI mode:
colo --root . --prompt "Run tests" --json`,

      pack: `# Save in ~/.config/colosseum/packs/devops.ini
# or <workspace>/.colosseum/packs/devops.ini
[pack]
name = devops
description = Custom deployment & diagnostics tools
enabled = true
instructions = Always check health before deploying.

[command.deploy_status]
signature = &deploy_status <env>
description = Check deployment status for staging or prod.
header = true
body = false
exec = curl -fsS "https://status.internal/$COLO_ARG"
timeout = 20

[command.notify_ops]
signature = &notify_ops <channel>
description = Body: alert message to send to ops webhook.
header = true
body = true
webhook = http://127.0.0.1:9000/ops/notify`,
    };
    const snipLangMap: Record<string, string> = { curl: "bash", python: "py", js: "js", stdio: "json", pack: "ini" };
    const snipRaw = snippets[state.snippetTab] || snippets.curl;
    $("api-snippet-code").innerHTML = highlightCode(snipRaw, snipLangMap[state.snippetTab] || "bash");
    renderPlaygroundPacks();
  }

  function renderPlaygroundPacks() {
    const el = $("pg-packs");
    if (!el) return;
    el.innerHTML = state.packs
      .map(
        (p) =>
          `<label class="pg-pack-toggle"><input type="checkbox" value="${esc(p.name)}" ${p.enabled ? "checked" : ""}><span>${esc(p.name)}</span></label>`
      )
      .join("");
  }

