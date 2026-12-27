  function syncJumpBottom() {
    const sc = $("chat-scroll");
    const jump = $("btn-jump-bottom");
    if (!sc || !jump) return;
    const gap = sc.scrollHeight - sc.scrollTop - sc.clientHeight;
    const scrollable = sc.scrollHeight > sc.clientHeight + 2;
    state.stick = !scrollable || gap <= 24;
    jump.hidden = state.stick;
  }

  function scrollChatBottom(force = false) {
    const sc = $("chat-scroll");
    if (!sc) return;
    if (force) state.stick = true;
    if (!state.stick) {
      syncJumpBottom();
      return;
    }
    // Jump instantly: the CSS smooth scroll would fire intermediate scroll events whose
    // large bottom gap would flip `stick` off and stop following new content.
    const prev = sc.style.scrollBehavior;
    sc.style.scrollBehavior = "auto";
    sc.scrollTop = sc.scrollHeight;
    sc.style.scrollBehavior = prev;
    syncJumpBottom();
  }

  // Copy controls are icon-only: flash a check glyph and restore the original icon/title.
  function flashCopied(btn: any) {
    if (!btn) return;
    if (btn.dataset.copyTimer) clearTimeout(Number(btn.dataset.copyTimer));
    if (!btn.dataset.copyTitle) btn.dataset.copyTitle = btn.title || "Copy";
    btn.classList.add("copied");
    btn.innerHTML = ICON_CHECK;
    btn.title = "Copied";
    btn.setAttribute("aria-label", "Copied");
    const timer = setTimeout(() => {
      btn.classList.remove("copied");
      btn.innerHTML = ICON_COPY;
      btn.title = btn.dataset.copyTitle || "Copy";
      btn.setAttribute("aria-label", btn.dataset.copyTitle || "Copy");
      btn.dataset.copyTimer = "";
    }, 1400);
    btn.dataset.copyTimer = String(timer);
  }

  function initChatInteractions() {
    const sc = $("chat-scroll");
    const jump = $("btn-jump-bottom");
    sc.addEventListener("scroll", () => {
      syncJumpBottom();
      updateColosseumArt();
    });
    window.addEventListener("resize", syncJumpBottom);
    jump.addEventListener("click", () => {
      scrollChatBottom(true);
      jump.hidden = true;
    });

    // Remember which blocks the user expanded, and lazy-load full turn commands on status-block open.
    const syncWorkExpandBtn = (summary: HTMLDetailsElement | null) => {
      if (!summary) return;
      const btn = qsel(summary, "[data-work-toggle-all]");
      if (!btn) return;
      const blocks = qselAll(summary, "details.status-block");
      const allExpanded =
        summary.open && blocks.length > 0 && blocks.every((b: HTMLDetailsElement) => b.open);
      btn.textContent = allExpanded ? "Collapse all" : "Expand all";
    };

    sc.addEventListener(
      "toggle",
      (ev: Event) => {
        const d = tgt(ev);
        if (!(d instanceof HTMLDetailsElement) || !d.dataset.key) return;
        if (d.open) {
          addOpenKey(d.dataset.key);
          state.openKeys.delete(`closed:${d.dataset.key}`);
          if (d.classList.contains("status-block") && state.activeSession) {
            const turns = (d.dataset.turns || "").split(",").map(Number).filter(Boolean);
            const entry = state.statusEntries.get(d.dataset.key);
            const detailEl = qsel(d, ".sb-details");
            if (detailEl && entry) {
              detailEl.innerHTML = renderActivityDetails(state.activeSession.id, entry);
            }
            if (turns.length) ensureTurnsLoaded(state.activeSession.id, turns, d);
          }
        } else {
          state.openKeys.delete(d.dataset.key);
          if (d.classList.contains("act-cmd")) {
            addOpenKey(`closed:${d.dataset.key}`);
          }
        }
        if (d.classList.contains("work-summary")) {
          syncWorkExpandBtn(d);
        } else if (d.classList.contains("status-block")) {
          syncWorkExpandBtn(d.closest("details.work-summary"));
        }
        // Expanding/collapsing changes the content height: stay pinned to the bottom when the
        // user was already there, otherwise leave the reading position untouched.
        scrollChatBottom();
      },
      true
    );

    sc.addEventListener("click", (ev: Event) => {
      const copyCode = tgt(ev).closest(".copy-code-btn");
      if (copyCode) {
        const code = copyCode.closest(".code-block-wrap").querySelector("code");
        copyText(code ? code.textContent : "");
        flashCopied(copyCode);
        return;
      }
      const copyPanel = tgt(ev).closest("[data-copy-panel]");
      if (copyPanel) {
        ev.preventDefault();
        ev.stopPropagation();
        const panel = copyPanel.closest("[data-panel-copy]");
        copyText((panel && panel.dataset.panelCopy) || "");
        flashCopied(copyPanel);
        return;
      }
      const toggleAll = tgt(ev).closest("[data-work-toggle-all]");
      if (toggleAll) {
        ev.preventDefault();
        ev.stopPropagation();
        const summary = toggleAll.closest("details.work-summary");
        if (summary) {
          const blocks = qselAll(summary, "details.status-block");
          const allExpanded =
            summary.open && blocks.length > 0 && blocks.every((b: HTMLDetailsElement) => b.open);
          const shouldOpen = !allExpanded;
          if (shouldOpen) {
            summary.open = true;
            if (summary.dataset.key) addOpenKey(summary.dataset.key);
          }
          blocks.forEach((b: HTMLDetailsElement) => {
            b.open = shouldOpen;
            const k = b.dataset.key;
            if (k) {
              if (shouldOpen) {
                addOpenKey(k);
                state.openKeys.delete(`closed:${k}`);
                if (state.activeSession) {
                  const turns = (b.dataset.turns || "").split(",").map(Number).filter(Boolean);
                  const entry = state.statusEntries.get(k);
                  const detailEl = qsel(b, ".sb-details");
                  if (detailEl && entry) {
                    detailEl.innerHTML = renderActivityDetails(state.activeSession.id, entry);
                  }
                  if (turns.length) ensureTurnsLoaded(state.activeSession.id, turns, b);
                }
              } else {
                state.openKeys.delete(k);
              }
            }
          });
          syncWorkExpandBtn(summary);
          scrollChatBottom();
        }
        return;
      }
      const diffExpand = tgt(ev).closest("[data-diff-expand]");
      if (diffExpand) {
        ev.preventDefault();
        ev.stopPropagation();
        const grp = diffExpand.closest(".diff-fold-group");
        if (grp) {
          const hidden = qsel(grp, ".diff-fold-hidden");
          if (hidden) hidden.hidden = false;
          diffExpand.remove();
        }
        return;
      }
      const lookZoom = tgt(ev).closest("[data-look-zoom]");
      if (lookZoom) {
        ev.preventDefault();
        ev.stopPropagation();
        const src = lookZoom.dataset.lookSrc || "";
        const cap = lookZoom.dataset.lookCaption || "Image preview";
        const modal = $("image-lightbox-modal");
        const img = $("lightbox-img") as HTMLImageElement | null;
        if (modal && img && src && !lookZoom.classList.contains("is-missing")) {
          img.classList.remove("zoomed");
          $("lightbox-title").textContent = cap;
          $("lightbox-meta").textContent = "Loading…";
          img.onload = () => {
            $("lightbox-meta").textContent = `${img.naturalWidth} × ${img.naturalHeight} px · click image to zoom`;
          };
          img.onerror = () => {
            $("lightbox-meta").textContent = "Could not load image";
          };
          img.src = src;
          modal.hidden = false;
        }
        return;
      }
      const copyMsg = tgt(ev).closest("[data-copy-msg]");
      if (copyMsg) {
        const card = copyMsg.closest("[data-raw]");
        copyText((card && card.dataset.raw) || "");
        flashCopied(copyMsg);
        return;
      }
      const undoMsg = tgt(ev).closest("[data-undo-turn]");
      if (undoMsg) {
        const turn = Number(undoMsg.dataset.undoTurn || 0);
        undoSessionTurn(turn);
        return;
      }
      const copyThink = tgt(ev).closest("[data-copy-think]");
      if (copyThink) {
        const body = copyThink.closest(".think-body-wrap").querySelector(".think-body");
        copyText(body ? body.textContent : "");
        flashCopied(copyThink);
        return;
      }
      if (tgt(ev).closest("[data-live-step]")) {
        state.liveStepOpen = !state.liveStepOpen;
        renderLiveRegion();
        return;
      }
      if (tgt(ev).closest("[data-live-think]")) {
        state.liveThinkOpen = !state.liveThinkOpen;
        renderLiveRegion();
        return;
      }
      const subTog = tgt(ev).closest("[data-sub-toggle]");
      if (subTog) {
        const k = subTog.dataset.subToggle;
        if (state.openKeys.has(k)) state.openKeys.delete(k);
        else addOpenKey(k);
        renderLiveRegion();
        renderInspector();
        return;
      }
      const subOpen = tgt(ev).closest("[data-sub-open]");
      if (subOpen) {
        openSubagentChat(subOpen.dataset.subOpen, Number(subOpen.dataset.subRound || 0));
        return;
      }
      const subStop = tgt(ev).closest("[data-sub-stop]");
      if (subStop) {
        stopSubagentByName(subStop.dataset.subStop);
        return;
      }
      if (tgt(ev).closest("[data-sub-inspect]")) {
        openAgentsInspector();
        return;
      }
    });
  }

  async function undoSessionTurn(turn = 0, force = false) {
    if (!state.activeSession) return;
    if (state.status && state.status.busy) {
      toast("Cannot undo while a turn is running", "err");
      return;
    }
    try {
      const res = await api(`/api/sessions/${state.activeSession.id}/undo`, {
        method: "POST",
        body: { ...(turn > 0 ? { turn } : {}), ...(force ? { force: true } : {}) },
      });
      if (state.activeSession) {
        state.activeSession.redo_available = !!res.redo_available;
        pruneActivityForSession(state.activeSession.id, turn > 0 ? turn : 0);
      }
      await loadSession(state.activeSession.id);
      refreshDiff();
      if (res.prompt) {
        $("composer-input").value = res.prompt;
        $("composer-input").dispatchEvent(new Event("input"));
        $("composer-input").focus();
      }
      const base = `Undid ${res.turns_removed || 1} turn(s) (${res.files_restored || 0} file(s) restored)`;
      toast(res.notice ? `${base} · ${res.notice}` : base);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  function updateRedoAvailability() {
    const btn = $("btn-redo");
    if (!btn) return;
    const busy = !!(state.status && state.status.busy);
    const available = !!(state.activeSession && state.activeSession.redo_available);
    btn.hidden = !available || busy || state.draftSession;
  }

  async function redoSessionTurn() {
    if (!state.activeSession) return;
    if (state.status && state.status.busy) {
      toast("Cannot redo while a turn is running", "err");
      return;
    }
    const sid = state.activeSession.id;
    try {
      const res = await api(`/api/sessions/${sid}/redo`, { method: "POST" });
      if (state.activeSession && state.activeSession.id === sid) {
        state.activeSession.redo_available = !!res.redo_available;
      }
      await loadSession(sid);
      refreshDiff();
      toast(
        `Redid ${res.turns_restored || 1} turn(s) (${res.files_restored || 0} file(s) restored)`
      );
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  async function reconcileBusyState(force = false) {
    if (state.reconciling || !state.status || !state.status.busy) return;
    const now = Date.now();
    if (!force && (now - state.lastSseAt < 4000 || now - state.lastReconcileAt < 3500)) return;
    const reqSeq = state.loadSessionSeq || 0;
    const reqSid = state.activeSession ? state.activeSession.id : 0;
    state.reconciling = true;
    state.lastReconcileAt = now;
    try {
      const st = await api("/api/status");
      if (reqSeq !== (state.loadSessionSeq || 0)) return;
      const wasBusy = !!(state.status && state.status.busy);
      state.status = st;
      if (wasBusy && !st.busy) {
        state.streamSay = "";
        state.streamReasoning = "";
        state.liveTools = [];
        state.liveStepOpen = false;
        if (st.last_error) showChatError(st.last_error);
        updateBusyUI(false);
        await loadSessions();
        if (state.activeSession && state.activeSession.id === reqSid && !state.draftSession) {
          await loadSession(state.activeSession.id);
        }
      } else if (st.busy) {
        if (st.live_status) {
          updateBusyUI(true, st.live_status);
        }
        // Sync committed events AND streaming text if SSE missed updates while tab was throttled.
        if (state.activeSession && state.activeSession.id === reqSid && !state.draftSession) {
          const s = await api(`/api/sessions/${reqSid}`);
          if (reqSeq !== (state.loadSessionSeq || 0) || !state.activeSession || state.activeSession.id !== reqSid) return;
          if (!s.busy) {
            state.streamSay = "";
            state.streamReasoning = "";
            state.liveTools = [];
            state.liveStepOpen = false;
            state.liveStepSeq = Number(s.step_seq || 0);
            if (st.last_error) showChatError(st.last_error);
            updateBusyUI(false);
            state.activeSession = s;
            renderChat();
            renderInspector();
            await loadSessions();
          } else {
            const prevEvs = (state.activeSession && state.activeSession.events) || [];
            const nextEvs = s.events || [];
            const prevLastId = prevEvs.length ? prevEvs[prevEvs.length - 1].id : 0;
            const nextLastId = nextEvs.length ? nextEvs[nextEvs.length - 1].id : 0;
            const eventsChanged = prevEvs.length !== nextEvs.length || prevLastId !== nextLastId;
            const serverSeq = Number(s.step_seq || 0);
            if (serverSeq > state.liveStepSeq) {
              state.liveStepSeq = serverSeq;
              state.streamSay = s.stream_say || "";
              state.streamReasoning = s.stream_reasoning || "";
              state.liveTools = [];
              state.liveStepOpen = false;
            } else if (serverSeq === state.liveStepSeq) {
              state.streamSay = s.stream_say || "";
              state.streamReasoning = s.stream_reasoning || "";
            }
            if (eventsChanged) {
              state.activeSession = s;
              renderChat();
              renderInspector();
            } else {
              if (Array.isArray(s.subagents)) {
                state.activeSession.subagents = s.subagents;
                renderInspector();
              }
              renderLiveRegion();
            }
          }
        }
      }
    } catch (_: any) {
    } finally {
      state.reconciling = false;
    }
  }

  function tickBusyTimer() {
    const el = $("status-elapsed");
    if (!state.busySince) {
      el.textContent = "";
      return;
    }
    const s = Math.floor((Date.now() - state.busySince) / 1000);
    el.textContent = s < 60 ? `${s}s` : `${Math.floor(s / 60)}m ${String(s % 60).padStart(2, "0")}s`;
    if (Date.now() - state.lastSseAt >= 4500) {
      reconcileBusyState(false);
    }
  }

  // ---------- Inspector ----------

  function fmtCompact(n: any, decimals?: number): string {
    const v = Number(n) || 0;
    if (Math.abs(v) >= 1_000_000) {
      const d = decimals !== undefined ? decimals : v >= 10_000_000 ? 0 : 1;
      return `${(v / 1_000_000).toFixed(d)}M`;
    }
    if (Math.abs(v) >= 1_000) {
      const d = decimals !== undefined ? decimals : v >= 100_000 ? 0 : 1;
      return `${(v / 1_000).toFixed(d)}k`;
    }
    return String(v);
  }

  function fmtCompactPair(a: any, b: any): [string, string] {
    const va = Number(a) || 0;
    const vb = Number(b) || 0;
    const sa = fmtCompact(va);
    const sb = fmtCompact(vb);
    if (va !== vb && sa === sb && Math.abs(vb) >= 1_000) {
      return [fmtCompact(va, 2), fmtCompact(vb, 2)];
    }
    return [sa, sb];
  }

  function renderInspector() {
    const sess = state.activeSession;
    // Todo
    const todoRaw = (sess && sess.todo) || "";
    const todoEl = $("insp-todo");
    const todoLines = todoRaw.split("\n").map((l: string) => l.trim()).filter(Boolean);
    const todoCnt = $("tab-cnt-todo");
    if (!todoLines.length) {
      if (todoCnt) todoCnt.textContent = "";
      todoEl.innerHTML = `<p class="muted-text">No active checklist yet. Multi-step tasks appear here automatically via <code>&amp;todo</code>.</p>`;
    } else {
      const done = todoLines.filter((l: string) => l.startsWith("[x]")).length;
      const pct = Math.round((done * 100) / todoLines.length);
      if (todoCnt) todoCnt.textContent = `${done}/${todoLines.length}`;
      todoEl.innerHTML = `
        <div class="section-row"><strong>Progress</strong><span class="muted-text">${done}/${todoLines.length} (${pct}%)</span></div>
        <div class="todo-progress"><div class="todo-progress-fill" style="width:${pct}%"></div></div>
        ${todoLines
          .map((l: string) => {
            const isDone = l.startsWith("[x]");
            const isAct = l.startsWith("[~]");
            const mark = isDone ? "✓" : isAct ? "▶" : "○";
            const txt = l.replace(/^\[[ x~]\]\s*/, "");
            return `<div class="todo-row ${isDone ? "done" : isAct ? "active" : ""}"><span class="todo-mark">${mark}</span><span>${esc(txt)}</span></div>`;
          })
          .join("")}`;
    }

    // Plan
    const planRaw = (sess && sess.plan) || "";
    $("insp-plan").innerHTML = planRaw
      ? `<div class="msg-body">${renderMarkdown(planRaw)}</div>`
      : `<p class="muted-text">No active plan yet. Non-trivial tasks record their technical blueprint here via <code>&amp;plan</code>.</p>`;

    // Subagents
    const subs = (sess && sess.subagents) || [];
    const workingCount = subs.filter((s: any) => s.state === "working").length;
    const agCnt = $("tab-cnt-agents");
    if (agCnt) {
      agCnt.textContent = subs.length ? (workingCount ? `${workingCount}/${subs.length}` : String(subs.length)) : "";
      agCnt.classList.toggle("working", workingCount > 0);
    }
    const agPane = $("insp-agents");
    agPane.innerHTML = !subs.length
      ? `<p class="muted-text">No subagents spawned in this session.</p>`
      : subs.map((s: any) => subagentCardHtml(s, { compact: false })).join("");

    // Stats
    const st = (sess && sess.stats) || (!state.draftSession && state.status && state.status.stats) || {};
    const effCtx = (state.status && state.status.effective_context_window) || 128000;
    const ctxAuto = !state.status || state.status.context_window_auto !== false;
    const lastPrompt = st.last_prompt_tokens || 0;
    const ctxPct = effCtx > 0 && lastPrompt > 0 ? Math.min(100, Math.round((lastPrompt * 100) / effCtx)) : 0;
    const ctxTrigger = Math.floor((effCtx * 85) / 100);
    if ($("topbar-context-text")) {
      $("topbar-context-text").textContent = `ctx ${ctxPct}% · ${fmtCompact(effCtx)} window`;
      $("topbar-context-pill").title = `Context window: ${lastPrompt.toLocaleString()} / ${effCtx.toLocaleString()} tokens (${ctxPct}%, ${ctxAuto ? "auto" : "manual"}) · auto-compact at 85%`;
    }
    const cachePct = st.cache_hit_pct || 0;
    $("topbar-cache-text").textContent = `${cachePct}% cache`;
    $("topbar-cache-text").hidden = !cachePct;
    $("topbar-cache-sep").hidden = !cachePct;
    const [cachedLbl, promptLbl] = fmtCompactPair(st.total_cached_tokens, st.total_prompt_tokens);
    $("insp-stats").innerHTML = `
      <div class="stat-grid">
        <div class="stat-tile"><div class="stat-label">KV Cache Hit</div><div class="stat-val">${st.cache_hit_pct || 0}%</div><div class="stat-sub">${cachedLbl} cached / ${promptLbl} total</div></div>
        <div class="stat-tile"><div class="stat-label">Epoch / Steps</div><div class="stat-val">${st.epoch || 1} / ${st.steps || 0}</div><div class="stat-sub">${st.compactions || 0} compactions</div></div>
        <div class="stat-tile"><div class="stat-label">Context ${ctxPct}% · ${ctxAuto ? "auto" : "manual"}</div><div class="stat-val">${fmtCompact(lastPrompt)} / ${fmtCompact(effCtx)}</div><div class="stat-sub">${ctxPct}% used</div></div>
        <div class="stat-tile"><div class="stat-label">Auto-Compact</div><div class="stat-val">${st.compactions || 0}×</div><div class="stat-sub">85% · ~${fmtCompact(ctxTrigger)}</div></div>
        <div class="stat-tile"><div class="stat-label">Prompt Tokens (total)</div><div class="stat-val">${fmtCompact(st.total_prompt_tokens)}</div><div class="stat-sub">${(st.total_prompt_tokens || 0).toLocaleString()} exact · ${st.steps || 0} steps</div></div>
        <div class="stat-tile"><div class="stat-label">Cached Tokens (total)</div><div class="stat-val">${fmtCompact(st.total_cached_tokens)}</div><div class="stat-sub">${(st.total_cached_tokens || 0).toLocaleString()} exact</div></div>
        <div class="stat-tile"><div class="stat-label">Output Tokens</div><div class="stat-val">${fmtCompact(st.total_completion_tokens)}</div><div class="stat-sub">${(st.total_completion_tokens || 0).toLocaleString()} exact</div></div>
        <div class="stat-tile"><div class="stat-label">Reasoning Tokens</div><div class="stat-val">${fmtCompact(st.total_reasoning_tokens)}</div><div class="stat-sub">${(st.total_reasoning_tokens || 0).toLocaleString()} exact</div></div>
      </div>`;
  }

  async function refreshDiff() {
    if (!state.activeSession) return;
    try {
      const res = await api(`/api/sessions/${state.activeSession.id}/diff`);
      const el = $("diff-content");
      if (!res.diff && !res.status) {
        state.diffFiles = [];
        el.innerHTML = `<p class="muted-text">Working tree clean (or not a git repository).</p>`;
        return;
      }
      state.diffFiles = parseUnifiedDiff(res.diff || res.status || "");
      el.innerHTML = renderDiffFileList(state.diffFiles);
    } catch (e: any) {
      $("diff-content").innerHTML = `<p class="muted-text">${esc(e.message)}</p>`;
    }
  }

