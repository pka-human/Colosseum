  // ---------- MCP Servers ----------

  async function loadMcpServers() {
    try {
      const res = await api("/api/mcp");
      state.mcpServers = res.servers || [];
      state.mcpMeta = { user_path: res.user_path || "", workspace_path: res.workspace_path || "" };
      const enabledN = state.mcpServers.filter((s) => s.enabled).length;
      const badge = $("badge-mcp");
      if (badge) badge.textContent = `${enabledN}/${state.mcpServers.length}`;
      renderPathRows("mcp-paths", [
        { label: "Global", path: state.mcpMeta.user_path },
        { label: "Workspace", path: state.mcpMeta.workspace_path },
      ]);
      renderMcpServers();
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  function renderMcpServers() {
    const grid = $("mcp-servers-grid");
    if (!grid) return;
    if (!state.mcpServers.length) {
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">No MCP servers configured yet. Click <strong>+ Add MCP Server</strong> or <strong>Import JSON</strong> to connect any <code>stdio</code> or <code>Streamable HTTP</code> MCP server. The agent invokes them via <code>&amp;mcp</code>.</p></div>`;
      return;
    }
    grid.innerHTML = state.mcpServers
      .map((s) => {
        const endpoint =
          s.transport === "http"
            ? s.url
            : `${s.command}${s.args && s.args.length ? " " + s.args.join(" ") : ""}`;
        const cached = state.mcpToolsCache.get(s.name);
        let toolsHtml = "";
        if (cached) {
          if (cached.error) {
            toolsHtml = `<div class="lua-test-out err">${esc(cached.error)}</div>`;
          } else {
            const tlist = cached.tools || [];
            toolsHtml = `<div class="mcp-tools-box">${
              tlist.length
                ? tlist
                    .map(
                      (t: any) => `
                  <div class="mcp-tool-item">
                    <div class="mcp-tool-head">
                      <span class="mcp-tool-name">${esc(t.name)}</span>
                      <span class="mcp-tool-schema" title="${esc(t.schema)}">${esc(t.schema)}</span>
                    </div>
                    ${t.description ? `<div class="mcp-tool-desc">${esc(t.description)}</div>` : ""}
                  </div>`
                    )
                    .join("")
                : `<span class="muted-text">Connected — server exposes 0 tools.</span>`
            }</div>`;
          }
        }
        return `
          <div class="pack-card ${s.enabled ? "enabled" : "disabled"}">
            <div class="pack-card-hdr">
              <div class="pack-title-row">
                <span class="pack-name">${esc(s.name)}</span>
                <span class="pack-kind custom">${esc(s.transport)}</span>
                <span class="pack-kind">${esc(s.scope || "global")}</span>
                ${s.connected ? `<span class="tool-badge ok">connected</span>` : ""}
              </div>
              <label class="switch" title="Enable or disable ${esc(s.name)}">
                <input type="checkbox" class="mcp-toggle" data-mcp="${esc(s.name)}" ${s.enabled ? "checked" : ""}>
                <span class="slider"></span>
              </label>
            </div>
            ${s.description ? `<p class="pack-desc">${esc(s.description)}</p>` : ""}
            <div class="provider-url" title="${esc(endpoint)}">${esc(endpoint)}</div>
            ${toolsHtml}
            <div class="pack-card-foot">
              <button type="button" class="chip-btn mcp-test-btn" data-mcp="${esc(s.name)}">Test &amp; List Tools</button>
              <div style="display:flex;gap:6px">
                <button type="button" class="chip-btn mcp-edit-btn" data-mcp="${esc(s.name)}">Edit</button>
                <button type="button" class="chip-btn mcp-del-btn" data-mcp="${esc(s.name)}" style="color:var(--removed)">Delete</button>
              </div>
            </div>
          </div>`;
      })
      .join("");

    qselAll(grid, ".mcp-toggle").forEach((inp) => {
      inp.addEventListener("change", async () => {
        try {
          await api(`/api/mcp/${encodeURIComponent(inp.dataset.mcp)}`, {
            method: "PATCH",
            body: { enabled: inp.checked },
          });
          await loadMcpServers();
          toast(`MCP server '${inp.dataset.mcp}' ${inp.checked ? "enabled" : "disabled"}`);
        } catch (e: any) {
          toast(e.message, "err");
          await loadMcpServers();
        }
      });
    });
    qselAll(grid, ".mcp-test-btn").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const name = btn.dataset.mcp;
        btn.disabled = true;
        btn.textContent = "Connecting...";
        try {
          const res = await api(`/api/mcp/${encodeURIComponent(name)}/test`, { method: "POST" });
          if (res.ok) {
            state.mcpToolsCache.set(name, { tools: res.tools || [] });
            toast(`${name}: discovered ${(res.tools || []).length} tool(s)`);
          } else {
            state.mcpToolsCache.set(name, { error: res.error || "Connection failed" });
            toast(res.error || "Connection failed", "err");
          }
          await loadMcpServers();
        } catch (e: any) {
          state.mcpToolsCache.set(name, { error: e.message });
          renderMcpServers();
          toast(e.message, "err");
        }
      });
    });
    qselAll(grid, ".mcp-edit-btn").forEach((btn) => {
      btn.addEventListener("click", () => {
        const s = state.mcpServers.find((x) => x.name === btn.dataset.mcp);
        if (s) openMcpModal(s);
      });
    });
    qselAll(grid, ".mcp-del-btn").forEach((btn) => {
      btn.addEventListener("click", async () => {
        if (!(await uiConfirm(`Delete MCP server '${btn.dataset.mcp}'?`, { danger: true, okLabel: "Delete" }))) return;
        try {
          await api(`/api/mcp/${encodeURIComponent(btn.dataset.mcp)}`, { method: "DELETE" });
          state.mcpToolsCache.delete(btn.dataset.mcp);
          await loadMcpServers();
          toast(`Deleted MCP server '${btn.dataset.mcp}'`);
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
  }

  function syncMcpTransportFields() {
    const isHttp = $("mcp-transport").value === "http";
    $("mcp-stdio-fields").hidden = isHttp;
    $("mcp-http-fields").hidden = !isHttp;
  }

  function openMcpModal(existing: McpServer | null = null) {
    state.editingMcpName = existing ? existing.name : null;
    $("mcp-modal-title").textContent = existing ? `Edit MCP Server: ${existing.name}` : "Add MCP Server";
    $("mcp-name").value = existing ? existing.name : "";
    $("mcp-name").readOnly = !!existing;
    $("mcp-transport").value = existing ? existing.transport || "stdio" : "stdio";
    $("mcp-desc").value = existing ? existing.description || "" : "";
    $("mcp-scope").value = existing ? existing.scope || "global" : "global";
    $("mcp-cmd").value = existing ? existing.command || "" : "";
    $("mcp-args").value = existing && existing.args ? existing.args.join("\n") : "";
    $("mcp-env").value =
      existing && existing.env
        ? Object.entries(existing.env)
            .map(([k, v]) => `${k}=${v}`)
            .join("\n")
        : "";
    $("mcp-url").value = existing ? existing.url || "" : "";
    $("mcp-headers").value =
      existing && existing.headers
        ? Object.entries(existing.headers)
            .map(([k, v]) => `${k}: ${v}`)
            .join("\n")
        : "";
    $("mcp-enabled").checked = existing ? !!existing.enabled : true;
    syncMcpTransportFields();
    $("mcp-modal").hidden = false;
  }

  // ---------- Workspace Directory Picker ----------

  let wsBrowseSeq = 0;

  async function browseWorkspaceDir(path = "") {
    const seq = ++wsBrowseSeq;
    const listEl = $("ws-dir-list");
    listEl.innerHTML = `<div class="session-empty">Loading directories...</div>`;
    try {
      const q = path ? `?path=${encodeURIComponent(path)}` : "";
      const res = await api(`/api/fs/list${q}`);
      if (seq !== wsBrowseSeq) return;
      state.wsBrowsePath = res.path || "";
      state.wsBrowseParent = res.parent || "";
      state.wsBrowseHome = res.home || "";
      $("ws-path-input").value = state.wsBrowsePath;
      $("ws-selected-label").textContent = state.wsBrowsePath;
      $("ws-selected-label").title = state.wsBrowsePath;
      $("btn-ws-up").disabled = !state.wsBrowseParent;

      const drivesEl = $("ws-drives");
      drivesEl.innerHTML = (res.drives || [])
        .map((d: any) => `<button type="button" class="chip-btn ws-drv-btn" data-path="${esc(d)}">${esc(d)}</button>`)
        .join("");
      qselAll(drivesEl, ".ws-drv-btn").forEach((b) => {
        b.addEventListener("click", () => browseWorkspaceDir(b.dataset.path));
      });

      const dirs = res.dirs || [];
      if (!dirs.length) {
        listEl.innerHTML = `<div class="session-empty">No subdirectories here — click Select Directory to use this folder.</div>`;
      } else {
        listEl.innerHTML = dirs
          .map(
            (d: any, idx: number) => `
            <button type="button" class="ws-dir-row" data-path="${esc(d.path)}" style="--i:${Math.min(idx, 12)}">
              <svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2"><path d="M22 19a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2z"/></svg>
              <span>${esc(d.name)}</span>
            </button>`
          )
          .join("");
        qselAll(listEl, ".ws-dir-row").forEach((b) => {
          b.addEventListener("click", () => browseWorkspaceDir(b.dataset.path));
        });
      }
    } catch (e: any) {
      if (seq !== wsBrowseSeq) return;
      listEl.innerHTML = `<div class="session-empty" style="color:var(--removed)">${esc(e.message)}</div>`;
    }
  }

  function openWorkspaceModal() {
    $("workspace-modal").hidden = false;
    browseWorkspaceDir((state.status && state.status.root) || "");
  }

  async function applyWorkspaceSwitch(targetPath: any) {
    const clean = String(targetPath || "").trim();
    if (!clean) return;
    try {
      await api("/api/workspace", { method: "POST", body: { path: clean } });
      $("workspace-modal").hidden = true;
      state.activityCache.clear();
      state.openKeys.clear();
      state.mcpToolsCache.clear();
      await refreshAll();
      switchViewNow("chat");
      toast(`Workspace switched to ${shortPath(clean, 44)}`);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

