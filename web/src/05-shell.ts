  // ---------- Sessions & Navigation ----------

  const NAV_GROUP_KEY = "colo.navGroups";

  function readNavGroups(): Record<string, any> {
    try {
      return JSON.parse(localStorage.getItem(NAV_GROUP_KEY) || "{}") || {};
    } catch (_: any) {
      return {};
    }
  }

  function initNavGroups() {
    const saved = readNavGroups();
    qsa(".nav-group").forEach((g) => {
      const collapsed = !!saved[g.dataset.group];
      g.classList.toggle("collapsed", collapsed);
      const h = qsel(g, ".nav-group-hdr");
      if (h) h.setAttribute("aria-expanded", collapsed ? "false" : "true");
    });
    qsa(".nav-group-hdr").forEach((h) => {
      h.addEventListener("click", () => {
        const g = h.closest(".nav-group");
        const collapsed = g.classList.toggle("collapsed");
        h.setAttribute("aria-expanded", collapsed ? "false" : "true");
        const st = readNavGroups();
        st[g.dataset.group] = collapsed;
        localStorage.setItem(NAV_GROUP_KEY, JSON.stringify(st));
      });
    });
  }

  function applySidebarCollapsed() {
    const shell = $("app");
    if (!shell) return;
    shell.classList.toggle("sidebar-collapsed", !!state.sidebarCollapsed);
    const btn = $("btn-sidebar-collapse");
    if (btn) btn.title = state.sidebarCollapsed ? "Expand sidebar" : "Collapse sidebar";
  }

  function setSidebarOpen(open: boolean) {
    $("sidebar").classList.toggle("open", open);
    const bd = $("sidebar-backdrop");
    if (bd) bd.hidden = !open;
  }

  // ---------- Studio tabs (Packs view) ----------

  function setStudioTab(name: string) {
    if (!["agents", "packs", "skills"].includes(name)) name = "packs";
    state.studioTab = name;
    localStorage.setItem("colo.studioTab", name);
    qsa("#studio-tabs .seg-btn").forEach((b) => {
      const on = b.dataset.tab === name;
      b.classList.toggle("active", on);
      b.setAttribute("aria-selected", on ? "true" : "false");
    });
    qsa("[data-studio]").forEach((el) => {
      el.hidden = el.dataset.studio !== name;
    });
  }

  function startDraftSession() {
    if (state.viewingSubagent) {
      closeSubagentChat(false);
    }
    clearChatError();
    state.loadSessionSeq = (state.loadSessionSeq || 0) + 1;
    state.openKeys.clear();
    state.draftSession = true;
    state.activeSession = null;
    if ($("ask-banner")) $("ask-banner").hidden = true;
    state.streamSay = "";
    state.streamReasoning = "";
    state.liveTools = [];
    state.liveThinkOpen = false;
    updateRedoAvailability();
    $("topbar-title").textContent = "New conversation";
    $("topbar-title").title = "New conversation";
    updateQueueUI(0, "");
    renderSessionsList();
    renderChat();
    renderInspector();
    switchViewNow("chat");
    $("composer-input").focus();
  }

  function switchViewNow(name: string) {
    const prev = state.view;
    if (name !== "chat" && state.composerFullscreen) setComposerFullscreen(false);
    state.view = name;
    qsa(".nav-item").forEach((b) => b.classList.toggle("active", b.dataset.view === name));
    qsa(".view").forEach((v) => v.classList.toggle("active", v.id === `view-${name}`));
    setSidebarOpen(false);
    if (name === "chat") $("composer-input").focus();
    if (name === "packs") {
      setStudioTab(state.studioTab || "packs");
      loadProfile().catch(() => {});
    }
    if (name === "mcp") loadMcpServers();
    if (name === "themes") renderThemesGallery();
    if (name === "mods" && typeof loadWebMods === "function") loadWebMods();
    if (name === "providers") loadProviders();
    if (name === "backend") renderBackendView();
    if (typeof coloNotifyViewChange === "function") coloNotifyViewChange(name, prev);
    updateColosseumArt();
  }

  function switchView(name: string, opts: SwitchViewOptions = {}) {
    if (name === state.view) {
      setSidebarOpen(false);
      return;
    }
    if (!opts.force && state.view === "providers" && getProvidersDirtyInfo().any) {
      confirmLeaveProviders(() => switchViewNow(name));
      return;
    }
    switchViewNow(name);
  }

  function renderSessionsList() {
    const q = $("session-search").value.trim().toLowerCase();
    const el = $("session-list");
    const items = state.sessions.filter((s) => !q || (s.title || `Session #${s.id}`).toLowerCase().includes(q));
    if (!items.length) {
      el.innerHTML = `<div class="session-empty">${q ? "No matching sessions" : "No sessions yet"}</div>`;
      return;
    }
    el.innerHTML = items
      .map((s) => {
        const title = s.title || `Session #${s.id}`;
        const justAdded = state.justAddedSessionId === s.id ? " just-added" : "";
        const viewingSub = state.viewingSubagent && state.viewingSubagent.sessionId === s.id;
        const isActive = s.active && !state.draftSession && !viewingSub;
        const subs: any[] =
          s.active && !state.draftSession && state.activeSession && state.activeSession.id === s.id &&
          Array.isArray(state.activeSession.subagents)
            ? state.activeSession.subagents
            : [];
        const subRowsHtml = subs
          .map((sub) => {
            const stCls = sub.state === "working" ? "working" : sub.state === "aborted" ? "aborted" : sub.state === "idle" ? "idle" : "freed";
            const subActive =
              viewingSub &&
              state.viewingSubagent!.name === sub.name &&
              (state.viewingSubagent!.round || 0) === (sub.review_round || 0);
            const dot =
              sub.state === "working"
                ? `<span class="spinner accent" aria-hidden="true"></span>`
                : `<span class="sub-dot ${stCls}" aria-hidden="true"></span>`;
            const badge = sub.review_round > 0 ? `R${sub.review_round}` : (sub.role || "");
            return `
              <button type="button" class="session-sub-row${subActive ? " active" : ""}" data-sub-open-nav="${esc(sub.name)}" data-sub-round="${sub.review_round || 0}" title="Open read-only chat for subagent ${esc(sub.name)}">
                ${dot}
                <span class="session-sub-name">${esc(sub.name)}</span>
                ${badge ? `<span class="session-sub-tag">${esc(badge)}</span>` : ""}
              </button>`;
          })
          .join("");
        return `
          <div class="session-row ${isActive ? "active" : ""}${justAdded}" data-sid="${s.id}" title="${esc(title)} (#${s.id})">
            <span class="session-rail-id">#${s.id}</span>
            <div class="session-info">
              <span class="session-title">${esc(title)}</span>
              <span class="session-meta">#${s.id} &middot; ${s.turns} turn${s.turns === 1 ? "" : "s"}</span>
            </div>
            <div class="session-acts">
              <button type="button" class="tiny-btn" data-act="rename" title="Rename"><svg viewBox="0 0 24 24" width="12" height="12" fill="none" stroke="currentColor" stroke-width="2"><path d="M12 20h9"/><path d="M16.5 3.5a2.1 2.1 0 0 1 3 3L7 19l-4 1 1-4Z"/></svg></button>
              <button type="button" class="tiny-btn danger" data-act="delete" title="Delete"><svg viewBox="0 0 24 24" width="12" height="12" fill="none" stroke="currentColor" stroke-width="2"><path d="M18 6 6 18M6 6l12 12"/></svg></button>
            </div>
          </div>${subRowsHtml ? `<div class="session-sub-list">${subRowsHtml}</div>` : ""}`;
      })
      .join("");
    state.justAddedSessionId = null;

    qselAll(el, ".session-sub-row").forEach((btn) => {
      btn.addEventListener("click", (ev: Event) => {
        ev.stopPropagation();
        const name = btn.dataset.subOpenNav || "";
        const round = Number(btn.dataset.subRound || 0);
        if (name) openSubagentChat(name, round);
      });
    });

    qselAll(el, ".session-row").forEach((row) => {
      const sid = Number(row.dataset.sid);
      row.addEventListener("click", async (ev: Event) => {
        const actBtn = tgt(ev).closest("[data-act]");
        if (actBtn) {
          ev.stopPropagation();
          if (actBtn.dataset.act === "rename") {
            const cur = state.sessions.find((x) => x.id === sid);
            const next = await uiPrompt("Rename Session", (cur && cur.title) || "", { okLabel: "Rename" });
            if (next && next.trim()) {
              try {
                await api(`/api/sessions/${sid}`, { method: "PATCH", body: { title: next.trim() } });
                await refreshAll();
              } catch (e: any) {
                toast(e.message, "err");
              }
            }
          } else if (actBtn.dataset.act === "delete") {
            if (await uiConfirm(`Delete session #${sid}?`, { danger: true, okLabel: "Delete" })) {
              try {
                await api(`/api/sessions/${sid}`, { method: "DELETE" });
                pruneActivityForSession(sid);
                await refreshAll();
              } catch (e: any) {
                toast(e.message, "err");
              }
            }
          }
          return;
        }
        if (state.viewingSubagent) {
          closeSubagentChat();
        }
        confirmLeaveProviders(async () => {
          if (state.activeSession && state.activeSession.id === sid) {
            setSidebarOpen(false);
            switchViewNow("chat");
            return;
          }
          try {
            await loadSession(sid);
            switchViewNow("chat");
          } catch (e: any) {
            toast(e.message, "err");
          }
        });
      });
    });
  }

