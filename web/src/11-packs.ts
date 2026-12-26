
  async function loadPacks() {
    const res = await api("/api/packs");
    state.packs = (res.packs || []).filter((p: any) => !p.is_agent);
    state.packsMeta = {
      packs_dir: res.packs_dir || "",
      workspace_packs_dir: res.workspace_packs_dir || "",
    };
    state.customAgents = res.agents || state.customAgents || [];
    state.customAgentsMeta = {
      agents_dir: res.agents_dir || state.customAgentsMeta.agents_dir || "",
      workspace_agents_dir: res.workspace_agents_dir || state.customAgentsMeta.workspace_agents_dir || "",
    };
    if (res.profile) {
      state.profile = res.profile;
    }
    renderCustomAgentsGrid();

    const enabledCount = state.packs.filter((p) => p.enabled).length;
    $("badge-packs").textContent = `${enabledCount}/${state.packs.length}`;

    renderPathRows("packs-paths", [
      { label: "Global", path: state.packsMeta.packs_dir },
      { label: "Workspace", path: state.packsMeta.workspace_packs_dir },
    ]);

    const builtins = state.packs.filter((p) => p.builtin);
    const customs = state.packs.filter((p) => !p.builtin);
    $("custom-packs-count").textContent = `${customs.length} custom pack${customs.length === 1 ? "" : "s"}`;

    const activeLabel = agentDisplayLabel(state.profile ? state.profile.agent : "coding");
    const renderCard = (pk: any) => {
      const forced = pk.forced || "";
      const isForced = forced === "on" || forced === "off";
      const forcedBadge =
        forced === "on"
          ? `<span class="forced-badge on" title="Forced ON by ${esc(activeLabel)}">forced on</span>`
          : forced === "off"
          ? `<span class="forced-badge off" title="Forced OFF by ${esc(activeLabel)}">forced off</span>`
          : "";
      const lockTip = isForced
        ? `Forced ${forced.toUpperCase()} by ${activeLabel}`
        : `Toggle ${pk.name} pack`;
      return `
      <div class="pack-card ${pk.enabled ? "enabled" : "disabled"}">
        <div class="pack-card-hdr">
          <div class="pack-title-row">
            <span class="pack-name">${esc(pk.name)}</span>
            <span class="pack-kind ${pk.builtin ? "" : "custom"}">${pk.builtin ? "built-in" : "custom"}</span>
            ${forcedBadge}
            ${pk.has_watcher ? `<span class="pack-kind">watch · ${pk.watch_interval_sec || 30}s</span>` : ""}
            ${(pk.skills && pk.skills.length) ? `<span class="pack-kind">${pk.skills.length} skill${pk.skills.length === 1 ? "" : "s"}</span>` : ""}
          </div>
          <label class="switch ${isForced ? "locked" : ""}" title="${esc(lockTip)}">
            <input type="checkbox" class="pack-toggle" data-pack="${esc(pk.name)}" ${pk.enabled ? "checked" : ""} ${isForced ? "disabled" : ""}>
            <span class="slider"></span>
          </label>
        </div>
        <p class="pack-desc">${esc(pk.description || "No description")}</p>
        <div class="cmd-chips">
          ${(pk.commands || [])
            .map((c: any) => {
              const isSubOnly = !!c.subagent_only;
              const isLocked = isForced;
              const cls = `cmd-chip ${c.enabled ? "" : "off"}${isSubOnly ? " subagent-only" : ""}${isLocked ? " locked" : ""}`;
              const tip = isLocked
                ? `${c.signature} — Forced ${forced.toUpperCase()} by ${activeLabel}`
                : isSubOnly
                ? `${c.signature} — Always enabled for subagents (depth ≥ 1); main agent replies with &say.`
                : `${c.signature} — ${c.description}${c.custom ? ` [${c.handler}]` : ""}`;
              const suffix = isSubOnly ? "·subagents" : c.custom ? `·${c.handler}` : "";
              return `<button type="button" class="${cls}" data-pack="${esc(pk.name)}" data-cmd="${esc(c.name)}" ${isSubOnly ? 'data-subagent-only="1"' : ""} ${isLocked ? "disabled" : ""} title="${esc(tip)}">&amp;${esc(c.name)}${esc(suffix)}</button>`;
            })
            .join("")}
        </div>
        ${
          !pk.builtin
            ? `<div class="pack-card-foot">
                <span class="muted-text" style="font-size:11px;font-family:var(--font-mono);overflow:hidden;text-overflow:ellipsis;white-space:nowrap;min-width:0" title="${esc(pk.source_path || "")}">${esc(pk.source_path || "in-memory")}</span>
                <div style="display:flex;gap:6px;flex-shrink:0">
                  ${pk.source_path ? `<button type="button" class="chip-btn edit-code-btn" style="white-space:nowrap" data-pack="${esc(pk.name)}">${pk.source_path.endsWith(".lua") ? "Edit Lua" : "Edit INI"}</button>` : ""}
                  ${!pk.source_path || !pk.source_path.endsWith(".lua") ? `<button type="button" class="chip-btn edit-pack-btn" style="white-space:nowrap" data-pack="${esc(pk.name)}">${pk.source_path ? "Form" : "Edit"}</button>` : ""}
                  <button type="button" class="chip-btn del-pack-btn" data-pack="${esc(pk.name)}" style="color:var(--removed);white-space:nowrap">Delete</button>
                </div>
              </div>`
            : ""
        }
      </div>`;
    };

    $("builtin-packs-grid").innerHTML = builtins.map(renderCard).join("");
    $("custom-packs-grid").innerHTML = customs.length
      ? customs.map(renderCard).join("")
      : `<div class="card"><p class="muted-text" style="margin:0">No custom packs yet. Drop a <code>.lua</code> / <code>.ini</code> pack file above, click <strong>Upload File…</strong>, or use <strong>AI Build Pack</strong> to generate one.</p></div>`;

    qsa(".pack-toggle").forEach((inp) => {
      inp.addEventListener("change", async () => {
        try {
          await api(`/api/packs/${encodeURIComponent(inp.dataset.pack)}`, {
            method: "PATCH",
            body: { enabled: inp.checked },
          });
          await loadPacks();
          if (!$("prompt-preview-card").hidden) await loadPromptPreview();
          toast(`Pack '${inp.dataset.pack}' ${inp.checked ? "enabled" : "disabled"}`);
        } catch (e: any) {
          toast(e.message, "err");
          await loadPacks();
        }
      });
    });

    qsa(".cmd-chip").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const pk = state.packs.find((p) => p.name === btn.dataset.pack);
        if (pk && pk.forced) {
          toast(`Pack '${pk.name}' is forced ${pk.forced.toUpperCase()} by ${activeLabel}.`);
          return;
        }
        if (btn.dataset.subagentOnly === "1") {
          toast("&report is always enabled for subagents (depth ≥ 1); the main agent uses &say.");
          return;
        }
        const nextEn = btn.classList.contains("off");
        try {
          await api(`/api/packs/${encodeURIComponent(btn.dataset.pack)}`, {
            method: "PATCH",
            body: { command: btn.dataset.cmd, enabled: nextEn },
          });
          await loadPacks();
          if (!$("prompt-preview-card").hidden) await loadPromptPreview();
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });

    qsa(".edit-code-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const pk = state.packs.find((x) => x.name === b.dataset.pack);
        if (!pk) return;
        try {
          const src = await api(`/api/packs/${encodeURIComponent(pk.name)}/source`);
          const isLua = !!src.is_lua || (pk.source_path && pk.source_path.endsWith(".lua"));
          openPackInstallModal({
            title: `Edit ${isLua ? "LuaJIT" : "INI"} Pack: ${pk.name}`,
            kind: "pack",
            filename: `${pk.name}.${isLua ? "lua" : "ini"}`,
            content: src.content || "",
            scope: pk.source_path && pk.source_path.includes(".colosseum") ? "workspace" : "global",
          });
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
    qsa(".edit-pack-btn").forEach((b) => {
      b.addEventListener("click", () => {
        const pk = state.packs.find((x) => x.name === b.dataset.pack);
        if (!pk) return;
        openPackModal(pk);
      });
    });
    qsa(".del-pack-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        if (!(await uiConfirm(`Delete custom pack '${b.dataset.pack}' from disk?`, { danger: true, okLabel: "Delete" }))) return;
        try {
          await api(`/api/packs/${encodeURIComponent(b.dataset.pack)}`, { method: "DELETE" });
          await Promise.all([loadProfile(), loadPacks()]);
          if (!$("prompt-preview-card").hidden) await loadPromptPreview();
          toast(`Deleted pack '${b.dataset.pack}'`);
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });

    renderPlaygroundPacks();
    loadSkills().catch(() => {});
  }

  function fmtBytes(n: any) {
    const b = Number(n || 0);
    if (b < 1024) return `${b} B`;
    if (b < 1024 * 1024) return `${(b / 1024).toFixed(1)} KB`;
    return `${(b / (1024 * 1024)).toFixed(1)} MB`;
  }

