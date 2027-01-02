  // ---------- Status & SSE ----------

  function updateBusyUI(busy: any, statusText = "") {
    if (state.status) state.status.busy = busy;
    if (busy && !state.busySince) {
      state.busySince = Date.now();
      clearInterval(state.busyTimer!);
      state.busyTimer = setInterval(tickBusyTimer, 1000);
    } else if (!busy) {
      state.busySince = 0;
      clearInterval(state.busyTimer!);
      state.busyTimer = null;
    }
    tickBusyTimer();
    if (!state.viewingSubagent) {
      $("status-strip").hidden = !busy;
    }
    if (statusText) {
      $("status-strip-text").textContent = statusText;
      $("status-strip-text").title = statusText;
    }
    syncComposerSendState();
    updateRedoAvailability();
  }

  function syncEffortOptions(levels: any, current: any) {
    const fallback = ["off", "low", "medium", "high"];
    const list: string[] = Array.isArray(levels) && levels.length
      ? levels.map((v: any) => String(v || "").toLowerCase()).filter(Boolean)
      : fallback;
    const eff = String(current || "medium").toLowerCase();
    if (eff && !list.includes(eff)) list.push(eff);
    ["topbar-effort", "cfg-effort"].forEach((id) => {
      const sel = $(id);
      if (!sel) return;
      const curVals = Array.from(sel.options || []).map((o: any) => o.value);
      if (curVals.length !== list.length || curVals.some((v: string, i: number) => v !== list[i])) {
        sel.innerHTML = list
          .map((lvl) => `<option value="${esc(lvl)}">${esc(lvl)}</option>`)
          .join("");
      }
      sel.value = list.includes(eff) ? eff : (list.includes("medium") ? "medium" : list[0]);
    });
  }

  async function refreshStatus() {
    const st = await api("/api/status");
    state.status = st;
    syncGladiusAvailability();
    if (!state.bootId && st.boot_id) state.bootId = st.boot_id;
    const verBtn = $("brand-ver");
    if (verBtn && !verBtn.classList.contains("has-update")) {
      verBtn.textContent = `v${st.version}`;
    }
    $("workspace-path").textContent = shortPath(st.root || ".", 26);
    $("workspace-pill").title = st.root || ".";
    syncEffortOptions(st.effort_levels, st.effort || "medium");
    $("provider-dot").className = `dot ${st.connected ? "" : "warn"}`;
    $("topbar-model-label").textContent = st.connected
      ? `${st.provider_name || st.provider_kind} · ${st.model}`
      : "Connect provider...";
    if (st.theme) {
      state.activeThemeIdx = st.theme.index;
      applyTheme(st.theme);
    }
    if (st.profile) {
      state.profile = st.profile;
      renderProfileStudio();
    }
    updateBusyUI(!!st.busy, st.live_status || "Working...");
    updateQueueUI(st.queue_len || 0, st.queued_text || "");
    refreshAiBuilderModelBadge();
    if (typeof coloModEmit === "function") coloModEmit("status:update", st);
  }

  const ICON_SEND_BTN =
    `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2.2"><line x1="22" y1="2" x2="11" y2="13"/><polygon points="22 2 15 22 11 13 2 9 22 2"/></svg>`;
  const ICON_STOP_BTN =
    `<svg viewBox="0 0 24 24" width="13" height="13" fill="currentColor" aria-hidden="true"><rect x="5" y="5" width="14" height="14" rx="2.5"/></svg>`;

  function syncComposerSendState() {
    const ta = $("composer-input");
    const btn = $("btn-send");
    if (!ta || !btn) return;
    const busy = !!(state.status && state.status.busy);
    const hasDraft = !!ta.value.trim() || state.attachments.length > 0;
    if (busy && !hasDraft) {
      btn.type = "button";
      btn.dataset.mode = "stop";
      btn.classList.remove("btn-primary");
      btn.classList.add("btn-danger");
      btn.disabled = false;
      btn.title = "Stop active turn";
      btn.innerHTML = `${ICON_STOP_BTN}<span>Stop</span>`;
    } else if (busy && hasDraft) {
      btn.type = "submit";
      btn.dataset.mode = "steer";
      btn.classList.remove("btn-danger");
      btn.classList.add("btn-primary");
      btn.disabled = false;
      btn.title = "Send steering message (clear text to stop)";
      btn.innerHTML = `<span>Send</span>${ICON_SEND_BTN}`;
    } else {
      btn.type = "submit";
      btn.dataset.mode = "send";
      btn.classList.remove("btn-danger");
      btn.classList.add("btn-primary");
      btn.disabled = !hasDraft;
      btn.title = "Send message";
      btn.innerHTML = `<span>Send</span>${ICON_SEND_BTN}`;
    }
    ta.placeholder = busy
      ? "Agent is running — type to steer mid-turn (or click Stop)..."
      : "Ask Colosseum anything… · / commands · @ tag files · paste / drop images";
  }

  function updateQueueUI(qlen: any, qtext = "") {
    state.queueLen = Math.max(0, Number(qlen) || 0);
    state.queuedText = state.queueLen > 0 ? String(qtext || "") : "";
    const bar = $("queue-bar");
    const prev = $("queue-preview");
    const pill = bar ? bar.querySelector(".queue-pill") : null;
    if (bar) {
      bar.hidden = state.queueLen <= 0;
    }
    if (pill) {
      pill.textContent = state.queueLen > 1 ? `Queued (${state.queueLen})` : "Queued";
    }
    if (prev) {
      const flat = state.queuedText.replace(/\s+/g, " ").trim();
      prev.textContent = flat || "Queued steering message";
    }
    syncComposerSendState();
  }

  async function popQueuedToInput() {
    if (!state.activeSession) return;
    try {
      const res = await api(`/api/sessions/${state.activeSession.id}/queue`, { method: "DELETE" });
      updateQueueUI(res.queue_len || 0, "");
      const text = (res.text || "").trim();
      if (text) {
        const ta = $("composer-input");
        if (ta) {
          const cur = ta.value.trim();
          ta.value = cur ? `${text}\n${cur}` : text;
          syncComposerHeight();
          updateMentionHighlight();
          ta.focus();
          ta.setSelectionRange(ta.value.length, ta.value.length);
        }
        syncComposerSendState();
        toast("Returned queued message to input");
      }
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  async function loadSessions() {
    try {
      const sl = await api("/api/sessions");
      state.sessions = sl.sessions || [];
      renderSessionsList();
    } catch (_: any) {}
  }

  async function loadSession(sid: number, opts: LoadSessionOptions = {}) {
    const wasDraft = state.draftSession;
    state.draftSession = false;
    const seq = ++state.loadSessionSeq;
    const sseBefore = state.sseStreamSeq;
    const switched = !state.activeSession || state.activeSession.id !== sid;
    const s = await api(`/api/sessions/${sid}`);
    if (seq !== state.loadSessionSeq) return;
    state.activeSession = s;
    if (wasDraft) renderSessionsList();
    // Atomic swap on step_done (or session switch / idle): use step_seq so prior steps never freeze.
    const serverSeq = Number(s.step_seq || 0);
    if (switched || !s.busy) {
      state.streamSay = "";
      state.streamReasoning = "";
      state.liveTools = [];
      state.liveStepSeq = serverSeq;
      if (switched) {
        clearChatError();
        state.openKeys.clear();
        state.liveThinkOpen = false;
        state.stick = true;
      }
    } else if (serverSeq > state.liveStepSeq) {
      state.liveStepSeq = serverSeq;
      state.streamSay = s.stream_say || "";
      state.streamReasoning = s.stream_reasoning || "";
      state.liveTools = [];
      state.liveStepOpen = false;
    } else if (state.sseStreamSeq === sseBefore) {
      state.streamSay = s.stream_say || "";
      state.streamReasoning = s.stream_reasoning || "";
      if (opts.fromStepDone) {
        state.liveTools = [];
      }
    }
    if (state.status) {
      state.status.live_status = s.live_status || "";
    }
    updateBusyUI(!!s.busy, s.live_status || "Working...");
    if (typeof s.queue_len === "number") {
      updateQueueUI(s.queue_len, s.queued_text || "");
    }
    if (state.viewingSubagent && state.viewingSubagent.sessionId !== sid) {
      closeSubagentChat(false);
    }
    if (!state.viewingSubagent) {
      $("topbar-title").textContent = s.title || `Session #${s.id}`;
      $("topbar-title").title = s.title || `Session #${s.id}`;
    }
    renderChat();
    renderInspector();
    if (switched || opts.forceScroll) scrollChatBottom(true);
    else scrollChatBottom();
    // Refresh sidebar session list asynchronously so it never delays rendering committed chat turns.
    loadSessions();
    if (typeof coloModEmit === "function") coloModEmit("session:change", state.activeSession);
  }

  async function refreshAll() {
    await refreshStatus();
    const [themesRes, sessRes] = await Promise.all([api("/api/themes"), api("/api/sessions")]);
    state.themes = themesRes.themes || [];
    state.themesMeta = {
      themes_dir: themesRes.themes_dir || "",
      workspace_themes_dir: themesRes.workspace_themes_dir || "",
    };
    state.activeThemeIdx = themesRes.active || 0;
    $("badge-themes").textContent = String(state.themes.length);
    if (state.themes[state.activeThemeIdx]) applyTheme(state.themes[state.activeThemeIdx]);
    state.sessions = sessRes.sessions || [];
    await Promise.all([loadProfile(), loadPacks(), loadMcpServers(), loadProviders()]);
    await loadSession(sessRes.active_id || (state.sessions[0] && state.sessions[0].id) || 1);
  }

  // ---------- Auto-Update & Seamless Page Reload ----------

  function waitForServerRestartAndReload(prevBootId: any, prevVersion: any) {
    if (state.restartingForUpdate) return;
    state.restartingForUpdate = true;
    const fill = $("update-progress-fill");
    const txt = $("update-progress-text");
    if (fill) fill.style.width = "100%";
    if (txt) txt.textContent = "Restarting Colosseum… Page will reload automatically.";

    let attempts = 0;
    const poll = async () => {
      attempts++;
      try {
        const res = await fetch("/api/status", { cache: "no-store" });
        if (res.ok) {
          const data = await res.json();
          if (
            (data.boot_id && prevBootId && data.boot_id !== prevBootId) ||
            (data.version && prevVersion && data.version !== prevVersion)
          ) {
            if (txt) txt.textContent = `Updated to v${data.version} — reloading…`;
            setTimeout(() => window.location.reload(), 250);
            return;
          }
        }
      } catch (_: any) {
        // Expected while old process exits and new binary binds the port.
      }
      if (attempts < 120) {
        setTimeout(poll, 500);
      } else {
        state.restartingForUpdate = false;
        if (txt) txt.textContent = "Server is taking longer than expected — click reload manually.";
      }
    };
    setTimeout(poll, 800);
  }

  function renderUpdateUI(u: any, forceOpen = false) {
    if (!u) return;
    state.updateInfo = u;
    const verBtn = $("brand-ver");
    if (verBtn) {
      if (u.state === "available" && u.latest_version) {
        verBtn.classList.add("has-update");
        verBtn.textContent = `↑ v${u.latest_version}`;
        verBtn.title = `Update available: v${u.latest_version} — click to update`;
      } else {
        verBtn.classList.remove("has-update");
        verBtn.textContent = `v${u.current_version || (state.status && state.status.version) || ""}`;
        verBtn.title = "Check for updates";
      }
    }

    const modal = $("update-modal");
    if (!modal) return;
    const inProgress = ["downloading", "verifying", "installing", "restarting"].includes(u.state);
    if (forceOpen || (u.state === "available" && !u.dismissed && !state.updateModalShown)) {
      state.updateModalShown = true;
      modal.hidden = false;
    }

    const titleEl = $("update-modal-title");
    const verBar = $("update-version-bar");
    const curEl = $("update-ver-cur");
    const newEl = $("update-ver-new");
    const linkEl = $("update-release-link");
    const progWrap = $("update-progress-wrap");
    const progFill = $("update-progress-fill");
    const progText = $("update-progress-text");
    const notesEl = $("update-notes");
    const btnApply = $("btn-update-apply");
    const btnLater = $("btn-update-later");
    const btnCheck = $("btn-update-check");

    if (curEl) curEl.textContent = `v${u.current_version || ""}`;
    if (newEl) newEl.textContent = u.latest_version ? `v${u.latest_version}` : "latest";
    if (linkEl) {
      const safeReleaseUrl = sanitizeHref(u.release_url);
      linkEl.href = safeReleaseUrl || "https://github.com/pka-human/Colosseum/releases";
      linkEl.hidden = !safeReleaseUrl;
    }

    if (u.state === "available" || inProgress) {
      titleEl.textContent = inProgress ? "Updating Colosseum…" : "New Version Available";
      verBar.hidden = false;
      progWrap.hidden = !inProgress;
      if (inProgress) {
        progFill.style.width = `${Math.max(5, Math.min(100, u.progress_pct || 0))}%`;
        progText.textContent = u.message || "Updating…";
      }
      notesEl.innerHTML = u.release_notes
        ? renderMarkdown(u.release_notes)
        : `<p class="muted-text">Colosseum v${esc(u.latest_version || "")} is ready to download and install.</p>`;
      btnApply.hidden = false;
      btnApply.disabled = inProgress || !u.can_auto_update;
      btnApply.textContent = inProgress ? "Updating…" : "Update & Restart";
      btnLater.hidden = inProgress;
      btnLater.textContent = "Not now";
      btnCheck.hidden = true;
      if (u.state === "restarting") {
        waitForServerRestartAndReload(state.bootId, u.current_version);
      }
    } else if (u.state === "checking") {
      titleEl.textContent = "Checking for Updates…";
      verBar.hidden = true;
      progWrap.hidden = false;
      progFill.style.width = "35%";
      progText.textContent = "Querying GitHub Releases…";
      notesEl.innerHTML = `<p class="muted-text">Checking for newer releases of Colosseum.</p>`;
      btnApply.hidden = true;
      btnLater.hidden = false;
      btnLater.textContent = "Close";
      btnCheck.hidden = true;
    } else if (u.state === "up_to_date") {
      titleEl.textContent = "Colosseum is Up to Date";
      verBar.hidden = true;
      progWrap.hidden = true;
      notesEl.innerHTML = `<p>You are running the latest version (<strong>v${esc(u.current_version || "")}</strong>).</p>`;
      btnApply.hidden = true;
      btnLater.hidden = false;
      btnLater.textContent = "Close";
      btnCheck.hidden = false;
    } else if (u.state === "error") {
      titleEl.textContent = "Update Check Failed";
      verBar.hidden = true;
      progWrap.hidden = true;
      notesEl.innerHTML = `<p style="color:var(--removed)">${esc(u.message || "Could not check for updates.")}</p>`;
      btnApply.hidden = true;
      btnLater.hidden = false;
      btnLater.textContent = "Close";
      btnCheck.hidden = false;
    }
  }

  async function loadUpdateStatus(forceOpen = false) {
    try {
      const u = await api("/api/update");
      renderUpdateUI(u, forceOpen);
    } catch (_: any) {}
  }

