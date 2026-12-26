  // ---------- Agents, Profile & Packs Studio ----------

  function agentDisplayLabel(agent: any) {
    if (!agent || agent === "coding") return "Coding";
    if (agent === "chat") return "Chat";
    if (agent === "custom") return "Custom";
    return agent;
  }

  function renderProfileStudio() {
    const prof = state.profile;
    if (!prof) return;
    const activeAgent = prof.agent || "coding";
    const isChat = !!prof.plain_chat;
    const isCoding = activeAgent === "coding";

    const hintEl = $("active-agent-hint");
    if (hintEl) {
      hintEl.textContent = isChat
        ? "Pure LLM Chat (no &-protocol, no packs)"
        : isCoding
        ? "Coding (default full-tools preset)"
        : activeAgent === "custom"
        ? "Custom (full manual control)"
        : `Agent: ${activeAgent}`;
    }

    // Built-in agent cards — custom agents render below in the same Agents tab.
    const grid = $("builtin-agents-grid");
    if (grid) {
      const cards = [
        {
          id: "coding",
          name: "Coding",
          badge: "default",
          desc: "Standard coding agent with & protocol, filesystem, shell, web, vision, subagents & MCP.",
        },
        {
          id: "chat",
          name: "Chat",
          badge: "plain LLM",
          desc: "Pure conversation with any system prompt — zero packs and zero &-protocol overhead.",
        },
        {
          id: "custom",
          name: "Custom",
          badge: "manual",
          desc: "Unlock full manual control over packs, individual commands, identity & system prompt.",
        },
      ];
      grid.innerHTML = cards
        .map(
          (c) => `
          <button type="button" class="mode-card ${activeAgent === c.id ? "active" : ""}" data-agent="${esc(c.id)}">
            <div class="mode-card-top">
              <span class="mode-card-name">${esc(c.name)}</span>
              <span class="mode-card-badge">${activeAgent === c.id ? "active" : esc(c.badge)}</span>
            </div>
            <div class="mode-card-desc">${esc(c.desc)}</div>
          </button>`
        )
        .join("");
      qselAll(grid, ".mode-card").forEach((btn) => {
        btn.addEventListener("click", () => switchActiveAgent(btn.dataset.agent));
      });
    }

    // Populate Identity & System Prompt editor
    const idRow = $("prof-identity-row");
    const protoOpts = $("prof-protocol-opts");
    const chatBanner = $("chat-mode-banner");
    const packsWrap = $("packs-lists-wrap");
    const isCustom = activeAgent === "custom";
    const isCustomAgent = !isCoding && !isChat && !isCustom;
    state.builtinLocked = isCoding;
    const editorCard = $("profile-editor-card");
    if (editorCard) editorCard.hidden = !isCustom && !isChat;
    const lockBanner = $("builtin-mode-banner");
    if (lockBanner) {
      lockBanner.hidden = isCustom || isChat;
      if (!isCustom && !isChat) {
        const msg = isCustomAgent
          ? `Agent <strong>${esc(agentDisplayLabel(activeAgent))}</strong> is active — it sets identity, prompt &amp; own skills, and locks only the packs it forces ON/OFF. Non-forced packs remain freely toggleable in Packs.`
          : `<strong>Coding</strong> is a built-in agent — built-in packs are fixed while custom packs can be toggled freely. Switch to <strong>Custom</strong> to edit everything.`;
        lockBanner.innerHTML = `<div class="banner-text">${msg}</div><button type="button" class="btn-ghost btn-sm" id="btn-switch-custom">Switch to Custom</button>`;
        const swBtn = qsel(lockBanner, "#btn-switch-custom");
        if (swBtn) swBtn.addEventListener("click", () => switchActiveAgent("custom"));
      }
    }
    const builtinHint = $("builtin-packs-hint");
    if (builtinHint) {
      builtinHint.textContent = isCoding
        ? "Managed by Coding agent (read-only)"
        : isCustomAgent
        ? `Packs forced by ${agentDisplayLabel(activeAgent)} are locked; others can be toggled freely`
        : "Toggle any pack or individual &command below";
    }
    if (idRow) idRow.hidden = isChat;
    if (protoOpts) protoOpts.hidden = isChat;
    if (chatBanner) chatBanner.hidden = !isChat;
    if (packsWrap) packsWrap.hidden = isChat;

    const pTitle = $("profile-editor-title");
    const pSub = $("profile-editor-sub");
    const pLbl = $("prof-prompt-label");
    if (pTitle) pTitle.textContent = isChat ? "Chat System Prompt" : "Identity & System Prompt";
    if (pSub) {
      pSub.textContent = isChat
        ? "Sent directly as the model's system message (leave empty for no system prompt)."
        : "Full control over agent identity, custom system prompt, and core protocol commands.";
    }
    if (pLbl) pLbl.textContent = isChat ? "System Prompt (sent verbatim)" : "Custom System Prompt";

    if ($("prof-agent-name")) $("prof-agent-name").value = prof.agent_name || "";
    if ($("prof-agent-role")) $("prof-agent-role").value = prof.role_description || "";
    if ($("prof-system-prompt")) $("prof-system-prompt").value = prof.system_prompt || "";
    if ($("prof-replace-prompt")) $("prof-replace-prompt").checked = !!prof.replace_system_prompt;

    if (prof.agents) {
      state.customAgents = prof.agents;
      renderCustomAgentsGrid();
    }
  }

  function renderPathRows(containerId: string, rows: Array<{ label: string; path: string }>) {
    const box = $(containerId);
    if (!box) return;
    box.innerHTML = rows
      .filter((r: { label: string; path: string }) => r.path)
      .map(
        (r: { label: string; path: string }) =>
          `<div class="path-row"><span class="path-key">${esc(r.label)}</span><code class="path-val" title="Click to copy" data-copy-path="${esc(r.path)}">${esc(r.path)}</code></div>`
      )
      .join("");
    qselAll(box, "[data-copy-path]").forEach((el) => {
      el.addEventListener("click", async () => {
        const ok = await copyText(el.dataset.copyPath || "");
        toast(ok ? "Path copied" : "Failed to copy path", ok ? "ok" : "err");
      });
    });
  }

  function splitCsvNames(s: any) {
    return String(s || "")
      .split(",")
      .map((x) => x.trim())
      .filter(Boolean);
  }

  function renderCustomAgentsGrid() {
    const grid = $("studio-agents-grid");
    if (!grid) return;
    const agents = state.customAgents || [];
    const activeAgent = (state.profile && state.profile.agent) || "coding";
    const cnt = $("studio-agents-count");
    if (cnt) cnt.textContent = `${agents.length} agent${agents.length === 1 ? "" : "s"}`;

    renderPathRows("studio-agents-paths", [
      { label: "Global", path: state.customAgentsMeta.agents_dir },
      { label: "Workspace", path: state.customAgentsMeta.workspace_agents_dir },
    ]);

    if (!agents.length) {
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">No custom agents yet. Drop a <code>.lua</code> / <code>.ini</code> agent file above, click <strong>Upload File…</strong>, or use <strong>AI Build Agent</strong> to create one with custom identity, turn control, skills, and forced pack rules.</p></div>`;
      return;
    }

    grid.innerHTML = agents
      .map((ag) => {
        const isActive = activeAgent.toLowerCase() === (ag.name || "").toLowerCase();
        const forcedOn = [...new Set([...splitCsvNames(ag.force_enable_packs), ...splitCsvNames(ag.preset_packs).filter((x) => x !== "none")])];
        const forcedOff = splitCsvNames(ag.force_disable_packs);
        const skills = ag.skills || [];
        const cmds = ag.commands || [];
        const rulesHtml = [
          ...forcedOn.map((n) => `<span class="rule-chip on" title="Forced ON when agent is active">+${esc(n)}</span>`),
          ...forcedOff.map((n) => `<span class="rule-chip off" title="Forced OFF when agent is active">-${esc(n)}</span>`),
          ...skills.map((s: any) => `<span class="rule-chip skill" title="${esc(s.summary || "Agent skill")}">skill:${esc(s.name)}</span>`),
          ...cmds.map((c: any) => `<span class="rule-chip" title="${esc(c.description || c.signature)}">&amp;${esc(c.name)}</span>`),
        ].join("");
        return `
          <div class="pack-card agent-card ${isActive ? "active enabled" : ""}">
            <div class="pack-card-hdr">
              <div class="pack-title-row">
                <span class="pack-name">${esc(ag.agent_name || ag.name)}</span>
                <span class="pack-kind custom">${isActive ? "active" : "agent"}</span>
                ${ag.agent_name && ag.agent_name !== ag.name ? `<span class="pack-kind">${esc(ag.name)}</span>` : ""}
                ${ag.has_watcher ? `<span class="pack-kind">watch · ${ag.watch_interval_sec || 30}s</span>` : ""}
              </div>
              <button type="button" class="${isActive ? "btn-ghost btn-sm" : "btn-primary btn-sm"} agent-activate-btn" data-agent="${esc(ag.name)}">${isActive ? "Active" : "Activate"}</button>
            </div>
            <p class="pack-desc">${esc(ag.description || ag.role_description || "Custom agent")}</p>
            ${rulesHtml ? `<div class="agent-rules-row">${rulesHtml}</div>` : ""}
            <div class="pack-card-foot">
              <span class="muted-text" style="font-size:11px;font-family:var(--font-mono);overflow:hidden;text-overflow:ellipsis;white-space:nowrap;min-width:0" title="${esc(ag.source_path || "")}">${esc(ag.source_path || "in-memory")}</span>
              <div style="display:flex;gap:6px;flex-shrink:0">
                ${ag.source_path ? `<button type="button" class="chip-btn edit-agent-btn" style="white-space:nowrap" data-agent="${esc(ag.name)}">${ag.source_path.endsWith(".lua") ? "Edit Lua" : "Edit INI"}</button>` : ""}
                <button type="button" class="chip-btn del-agent-btn" data-agent="${esc(ag.name)}" style="color:var(--removed);white-space:nowrap">Delete</button>
              </div>
            </div>
          </div>`;
      })
      .join("");

    qselAll(grid, ".agent-activate-btn").forEach((b) => {
      b.addEventListener("click", () => {
        const name = b.dataset.agent;
        const cur = (state.profile && state.profile.agent) || "coding";
        if (cur.toLowerCase() === name.toLowerCase()) {
          switchActiveAgent("coding");
        } else {
          switchActiveAgent(name);
        }
      });
    });
    qselAll(grid, ".edit-agent-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const ag = (state.customAgents || []).find((x) => x.name === b.dataset.agent);
        if (!ag) return;
        try {
          const src = await api(`/api/agents/${encodeURIComponent(ag.name)}/source`);
          const isLua = !!src.is_lua || (ag.source_path && ag.source_path.endsWith(".lua"));
          openPackInstallModal({
            title: `Edit Agent: ${ag.name}`,
            kind: "agent",
            filename: `${ag.name}.${isLua ? "lua" : "ini"}`,
            content: src.content || "",
            scope: ag.source_path && ag.source_path.includes(".colosseum") ? "workspace" : "global",
          });
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
    qselAll(grid, ".del-agent-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const name = b.dataset.agent;
        if (!(await uiConfirm(`Delete agent '${name}' from disk?`, { danger: true, okLabel: "Delete" }))) return;
        try {
          await api(`/api/agents/${encodeURIComponent(name)}`, { method: "DELETE" });
          await Promise.all([loadProfile(), loadPacks()]);
          if (!$("prompt-preview-card").hidden) await loadPromptPreview();
          toast(`Deleted agent '${name}'`);
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
  }

  async function uploadAddonFiles(fileList: FileList | File[] | null, kind = "pack") {
    const files = Array.from(fileList || []).filter((f) => /\.(lua|ini)$/i.test(f.name));
    if (!files.length) {
      toast("Select or drop .lua or .ini files", "err");
      return;
    }
    const endpoint = kind === "agent" ? "/api/agents/install" : "/api/packs/install";
    const installed = [];
    const errors = [];
    for (const file of files) {
      try {
        const content = await file.text();
        const res = await api(endpoint, {
          method: "POST",
          body: { filename: file.name, content, scope: "global" },
        });
        installed.push(res.name || file.name);
      } catch (err: any) {
        errors.push(`${file.name}: ${err.message}`);
      }
    }
    await Promise.all([loadProfile(), loadPacks()]);
    if (!$("prompt-preview-card").hidden) await loadPromptPreview();
    if (installed.length) {
      toast(`Installed ${kind}${installed.length > 1 ? "s" : ""}: ${installed.join(", ")}`);
    }
    if (errors.length) {
      toast(errors.join(" · "), "err");
    }
  }

  async function loadProfile() {
    try {
      const res = await api("/api/profile");
      state.profile = res.profile || null;
      renderProfileStudio();
      if (state.packs && state.packs.length) await loadPacks();
    } catch (_: any) {}
  }

  async function switchActiveAgent(agent: string) {
    try {
      const res = await api("/api/profile", { method: "PATCH", body: { agent } });
      state.profile = res.profile || null;
      renderProfileStudio();
      await loadPacks();
      if (!$("prompt-preview-card").hidden) await loadPromptPreview();
      toast(`Switched agent to ${agentDisplayLabel(agent)}`);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  async function saveProfileEditor() {
    if (!state.profile) return;
    const isChat = !!state.profile.plain_chat;
    const body: Record<string, any> = {
      system_prompt: $("prof-system-prompt").value,
    };
    if (!isChat) {
      body.agent_name = $("prof-agent-name").value.trim();
      body.role_description = $("prof-agent-role").value.trim();
      body.replace_system_prompt = $("prof-replace-prompt").checked;
    }
    try {
      const res = await api("/api/profile", { method: "PATCH", body });
      state.profile = res.profile || null;
      renderProfileStudio();
      await loadPacks();
      if (!$("prompt-preview-card").hidden) await loadPromptPreview();
      toast("Profile & system prompt saved");
    } catch (e: any) {
      toast(e.message, "err");
    }
  }
