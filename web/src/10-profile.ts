  // ---------- Agent Mode, Profile & Packs Studio ----------

  function modeDisplayLabel(mode: any) {
    if (!mode || mode === "agent-coding") return "Agent Coding";
    if (mode === "chat") return "Chat";
    if (mode === "custom") return "Custom";
    return mode;
  }

  function renderProfileStudio() {
    const prof = state.profile;
    if (!prof) return;
    const mode = prof.mode || "agent-coding";
    const isChat = !!prof.plain_chat;
    const isCoding = mode === "agent-coding";

    const hintEl = $("active-mode-hint");
    if (hintEl) {
      hintEl.textContent = isChat
        ? "Pure LLM Chat (no &-protocol, no packs)"
        : isCoding
        ? "Agent Coding (default coding harness)"
        : mode === "custom"
        ? "Custom (full manual control)"
        : `Persona: ${mode}`;
    }

    // Build ONLY built-in mode cards here — Personas live in their own separated section below.
    const grid = $("mode-cards-grid");
    if (grid) {
      const cards = [
        {
          id: "agent-coding",
          name: "Agent Coding",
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
          <button type="button" class="mode-card ${mode === c.id ? "active" : ""}" data-mode="${esc(c.id)}">
            <div class="mode-card-top">
              <span class="mode-card-name">${esc(c.name)}</span>
              <span class="mode-card-badge">${mode === c.id ? "active" : esc(c.badge)}</span>
            </div>
            <div class="mode-card-desc">${esc(c.desc)}</div>
          </button>`
        )
        .join("");
      qselAll(grid, ".mode-card").forEach((btn) => {
        btn.addEventListener("click", () => switchAgentMode(btn.dataset.mode));
      });
    }

    // Populate Identity & System Prompt editor
    const idRow = $("prof-identity-row");
    const protoOpts = $("prof-protocol-opts");
    const chatBanner = $("chat-mode-banner");
    const packsWrap = $("packs-lists-wrap");
    const isCustom = mode === "custom";
    const isPersonaMode = !isCoding && !isChat && !isCustom;
    state.builtinLocked = isCoding;
    const editorCard = $("profile-editor-card");
    if (editorCard) editorCard.hidden = !isCustom && !isChat;
    const lockBanner = $("builtin-mode-banner");
    if (lockBanner) {
      lockBanner.hidden = isCustom || isChat;
      if (!isCustom && !isChat) {
        const msg = isPersonaMode
          ? `Persona <strong>${esc(modeDisplayLabel(mode))}</strong> is active — it sets agent identity, prompt &amp; own skills, and locks only the packs it forces ON/OFF. Non-forced packs remain freely toggleable below.`
          : `<strong>Agent Coding</strong> is a built-in preset — built-in packs are fixed while custom packs can be toggled freely. Switch to <strong>Custom</strong> to edit everything.`;
        lockBanner.innerHTML = `<div class="banner-text">${msg}</div><button type="button" class="btn-ghost btn-sm" id="btn-switch-custom">Switch to Custom</button>`;
        const swBtn = qsel(lockBanner, "#btn-switch-custom");
        if (swBtn) swBtn.addEventListener("click", () => switchAgentMode("custom"));
      }
    }
    const builtinHint = $("builtin-packs-hint");
    if (builtinHint) {
      builtinHint.textContent = isCoding
        ? "Managed by Agent Coding (read-only)"
        : isPersonaMode
        ? `Packs forced by ${modeDisplayLabel(mode)} are locked; others can be toggled freely`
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

    if (prof.personas) {
      state.personas = prof.personas;
      renderPersonasGrid();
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

  function renderPersonasGrid() {
    const grid = $("personas-grid");
    if (!grid) return;
    const personas = state.personas || [];
    const activeMode = (state.profile && state.profile.mode) || "agent-coding";
    const cnt = $("personas-count");
    if (cnt) cnt.textContent = `${personas.length} persona${personas.length === 1 ? "" : "s"}`;

    renderPathRows("personas-paths", [
      { label: "Global", path: state.personasMeta.personas_dir },
      { label: "Workspace", path: state.personasMeta.workspace_personas_dir },
    ]);

    if (!personas.length) {
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">No custom personas yet. Drop a <code>.lua</code> / <code>.ini</code> persona file above, click <strong>Upload File…</strong>, or use <strong>AI Build Persona</strong> to create one with custom identity, skills, and forced pack rules.</p></div>`;
      return;
    }

    grid.innerHTML = personas
      .map((ps) => {
        const isActive = activeMode.toLowerCase() === (ps.name || "").toLowerCase();
        const forcedOn = [...new Set([...splitCsvNames(ps.force_enable_packs), ...splitCsvNames(ps.preset_packs).filter((x) => x !== "none")])];
        const forcedOff = splitCsvNames(ps.force_disable_packs);
        const skills = ps.skills || [];
        const cmds = ps.commands || [];
        const rulesHtml = [
          ...forcedOn.map((n) => `<span class="rule-chip on" title="Forced ON when persona is active">+${esc(n)}</span>`),
          ...forcedOff.map((n) => `<span class="rule-chip off" title="Forced OFF when persona is active">-${esc(n)}</span>`),
          ...skills.map((s: any) => `<span class="rule-chip skill" title="${esc(s.summary || "Persona skill")}">skill:${esc(s.name)}</span>`),
          ...cmds.map((c: any) => `<span class="rule-chip" title="${esc(c.description || c.signature)}">&amp;${esc(c.name)}</span>`),
        ].join("");
        return `
          <div class="pack-card persona-card ${isActive ? "active enabled" : ""}">
            <div class="pack-card-hdr">
              <div class="pack-title-row">
                <span class="pack-name">${esc(ps.agent_name || ps.name)}</span>
                <span class="pack-kind custom">${isActive ? "active" : "persona"}</span>
                ${ps.agent_name && ps.agent_name !== ps.name ? `<span class="pack-kind">${esc(ps.name)}</span>` : ""}
                ${ps.has_watcher ? `<span class="pack-kind">watch · ${ps.watch_interval_sec || 30}s</span>` : ""}
              </div>
              <button type="button" class="${isActive ? "btn-ghost btn-sm" : "btn-primary btn-sm"} persona-activate-btn" data-persona="${esc(ps.name)}">${isActive ? "Active" : "Activate"}</button>
            </div>
            <p class="pack-desc">${esc(ps.description || ps.role_description || "Custom agent persona")}</p>
            ${rulesHtml ? `<div class="persona-rules-row">${rulesHtml}</div>` : ""}
            <div class="pack-card-foot">
              <span class="muted-text" style="font-size:11px;font-family:var(--font-mono);overflow:hidden;text-overflow:ellipsis;white-space:nowrap;min-width:0" title="${esc(ps.source_path || "")}">${esc(ps.source_path || "in-memory")}</span>
              <div style="display:flex;gap:6px;flex-shrink:0">
                ${ps.source_path ? `<button type="button" class="chip-btn edit-persona-btn" style="white-space:nowrap" data-persona="${esc(ps.name)}">${ps.source_path.endsWith(".lua") ? "Edit Lua" : "Edit INI"}</button>` : ""}
                <button type="button" class="chip-btn del-persona-btn" data-persona="${esc(ps.name)}" style="color:var(--removed);white-space:nowrap">Delete</button>
              </div>
            </div>
          </div>`;
      })
      .join("");

    qselAll(grid, ".persona-activate-btn").forEach((b) => {
      b.addEventListener("click", () => {
        const name = b.dataset.persona;
        const cur = (state.profile && state.profile.mode) || "agent-coding";
        if (cur.toLowerCase() === name.toLowerCase()) {
          switchAgentMode("agent-coding");
        } else {
          switchAgentMode(name);
        }
      });
    });
    qselAll(grid, ".edit-persona-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const ps = (state.personas || []).find((x) => x.name === b.dataset.persona);
        if (!ps) return;
        try {
          const src = await api(`/api/personas/${encodeURIComponent(ps.name)}/source`);
          const isLua = !!src.is_lua || (ps.source_path && ps.source_path.endsWith(".lua"));
          openPackInstallModal({
            title: `Edit Persona: ${ps.name}`,
            kind: "persona",
            filename: `${ps.name}.${isLua ? "lua" : "ini"}`,
            content: src.content || "",
            scope: ps.source_path && ps.source_path.includes(".colosseum") ? "workspace" : "global",
          });
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
    qselAll(grid, ".del-persona-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const name = b.dataset.persona;
        if (!(await uiConfirm(`Delete persona '${name}' from disk?`, { danger: true, okLabel: "Delete" }))) return;
        try {
          await api(`/api/personas/${encodeURIComponent(name)}`, { method: "DELETE" });
          await Promise.all([loadProfile(), loadPacks()]);
          if (!$("prompt-preview-card").hidden) await loadPromptPreview();
          toast(`Deleted persona '${name}'`);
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
    const endpoint = kind === "persona" ? "/api/personas/install" : "/api/packs/install";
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

  async function switchAgentMode(mode: string) {
    try {
      const res = await api("/api/profile", { method: "PATCH", body: { mode } });
      state.profile = res.profile || null;
      renderProfileStudio();
      await loadPacks();
      if (!$("prompt-preview-card").hidden) await loadPromptPreview();
      toast(`Switched mode to ${modeDisplayLabel(mode)}`);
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
