  function showChatError(msg: string) {
    const bar = $("chat-error-banner");
    const txt = $("chat-error-text");
    if (!bar || !txt || !msg) return;
    txt.textContent = String(msg);
    bar.hidden = false;
  }

  function clearChatError() {
    const bar = $("chat-error-banner");
    const txt = $("chat-error-text");
    if (bar) bar.hidden = true;
    if (txt) txt.textContent = "";
  }

  function setConnState(online: boolean, title?: string) {
    const dot = $("conn-dot");
    if (!dot) return;
    dot.classList.toggle("offline", !online);
    if (title) dot.title = title;
  }

  function markSseAlive() {
    state.lastSseAt = Date.now();
    setConnState(true, "Connected");
  }

  function syncLiveStepSeq(stepSeq: any) {
    if (typeof stepSeq !== "number") return;
    if (stepSeq > state.liveStepSeq) {
      state.liveStepSeq = stepSeq;
      state.streamSay = "";
      state.streamReasoning = "";
      state.liveTools = [];
      state.liveStepOpen = false;
    }
  }

  function scheduleSseReconnect(delayMs = 2000) {
    if (state.sseReconnectTimer) return;
    state.sseReconnectTimer = setTimeout(() => {
      state.sseReconnectTimer = null;
      connectSSE();
    }, delayMs);
  }

  function parseSseJson(raw: any): any | null {
    try {
      const d = JSON.parse(raw || "{}");
      return d && typeof d === "object" ? d : null;
    } catch (_: any) {
      return null;
    }
  }

  function isForActiveSession(d: any): boolean {
    if (!d) return false;
    if (d.session_key) return false;
    if (state.draftSession) return false;
    if (!state.activeSession || !state.activeSession.id) return false;
    if (typeof d.session_id === "number" && d.session_id > 0 && d.session_id !== state.activeSession.id) {
      return false;
    }
    return true;
  }

  let watchdogInFlight = false;

  function ensureConnWatchdog() {
    if (state.connWatchdogStarted) return;
    state.connWatchdogStarted = true;
    if (!state.lastSseAt) state.lastSseAt = Date.now();
    window.addEventListener("online", () => connectSSE());
    window.addEventListener("offline", () => {
      state.wasOffline = true;
      setConnState(false, "Offline");
    });
    setInterval(async () => {
      if (state.restartingForUpdate || watchdogInFlight) return;
      const es = state.sse;
      const stale = !es || es.readyState === EventSource.CLOSED || Date.now() - state.lastSseAt > 35000;
      if (!stale) return;
      watchdogInFlight = true;
      try {
        const res = await fetch("/api/health", { cache: "no-store" });
        if (res.ok) {
          setConnState(true, "Connected");
          const curEs = state.sse;
          if (!curEs || curEs.readyState === EventSource.CLOSED || Date.now() - state.lastSseAt > 40000) {
            connectSSE();
          }
        } else {
          state.wasOffline = true;
          setConnState(false, "Reconnecting...");
        }
      } catch (_: any) {
        state.wasOffline = true;
        setConnState(false, "Disconnected");
      } finally {
        watchdogInFlight = false;
      }
    }, 5000);
  }

  function connectSSE() {
    ensureConnWatchdog();
    if (state.sseReconnectTimer) {
      clearTimeout(state.sseReconnectTimer);
      state.sseReconnectTimer = null;
    }
    if (state.sse) state.sse.close();
    const es = new EventSource("/api/events");
    state.sse = es;
    state.lastSseAt = Date.now();
    es.onopen = () => {
      if (state.sse !== es) return;
      markSseAlive();
    };
    es.addEventListener("connected", async () => {
      if (state.sse !== es) return;
      markSseAlive();
      if (state.wasOffline || (state.status && state.status.busy)) {
        state.wasOffline = false;
        try {
          await refreshStatus();
          if (state.activeSession && !state.draftSession) await loadSession(state.activeSession.id);
        } catch (_: any) {}
      }
    });
    es.addEventListener("ping", () => {
      if (state.sse !== es) return;
      markSseAlive();
    });
    es.onerror = () => {
      if (state.sse !== es) return;
      state.wasOffline = true;
      setConnState(false, "Reconnecting...");
      if (es.readyState === EventSource.CLOSED) {
        scheduleSseReconnect(2000);
      }
    };
    es.addEventListener("status", (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!isForActiveSession(d)) return;
      syncLiveStepSeq(d.step_seq);
      const txt = d.status || "Working...";
      if (state.status) state.status.live_status = txt;
      updateBusyUI(true, txt);
      renderLiveRegion();
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "status", data: d });
    });
    es.addEventListener("say", (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!isForActiveSession(d)) return;
      state.sseStreamSeq++;
      syncLiveStepSeq(d.step_seq);
      state.streamSay = d.text || "";
      renderLiveRegion();
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "say", data: d });
    });
    es.addEventListener("reasoning", (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!isForActiveSession(d)) return;
      state.sseStreamSeq++;
      syncLiveStepSeq(d.step_seq);
      state.streamReasoning = d.text || "";
      renderLiveRegion();
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "reasoning", data: d });
    });
    es.addEventListener("queue", (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!isForActiveSession(d)) return;
      updateQueueUI(d.queue_len || 0, d.queued_text || "");
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "queue", data: d });
    });
    es.addEventListener("todo", (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!isForActiveSession(d)) return;
      state.activeSession!.todo = d.todo || "";
      renderInspector();
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "todo", data: d });
    });
    es.addEventListener("subagents", (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!isForActiveSession(d)) return;
      state.activeSession!.subagents = Array.isArray(d.subagents) ? d.subagents : [];
      renderInspector();
      renderSessionsList();
      if (state.viewingSubagent) {
        scheduleSubagentChatRefresh();
      } else {
        renderLiveRegion();
      }
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "subagents", data: d });
    });
    es.addEventListener("tool_start", (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!isForActiveSession(d)) return;
      syncLiveStepSeq(d.step_seq);
      state.liveTools.push({ name: d.name, argument: d.argument, body: d.body || "", kind: "", output: "" });
      renderLiveRegion();
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "tool_start", data: d });
    });
    es.addEventListener("tool_result", (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!isForActiveSession(d)) return;
      syncLiveStepSeq(d.step_seq);
      const pending = [...state.liveTools].reverse().find((t) => t.name === d.name && !t.kind);
      if (pending) {
        pending.kind = d.kind;
        pending.output = d.output;
      } else {
        state.liveTools.push(d);
      }
      renderLiveRegion();
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "tool_result", data: d });
    });
    es.addEventListener("step_done", async (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!isForActiveSession(d)) return;
      pruneLiveOpenKeys();
      if (typeof d.queue_len === "number") {
        updateQueueUI(d.queue_len, d.queued_text || "");
      }
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "step_done", data: d });
      // Keep live region intact until loadSession commits the step to #chat-messages (zero &say vanish flicker!).
      if (state.activeSession) {
        try {
          await loadSession(state.activeSession.id, { fromStepDone: true });
        } catch (_: any) {}
      }
    });
    es.addEventListener("workspace", async () => {
      if (state.sse !== es) return;
      markSseAlive();
      state.activityCache.clear();
      state.openKeys.clear();
      state.mcpToolsCache.clear();
      onWorkspaceChangedForComposer();
      try {
        await refreshAll();
      } catch (_: any) {}
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "workspace", data: {} });
    });
    es.addEventListener("update", (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const u = parseSseJson(e.data);
      if (u) renderUpdateUI(u, false);
    });
    es.addEventListener("done", async (e) => {
      if (state.sse !== es) return;
      markSseAlive();
      const d = parseSseJson(e.data);
      if (!d || d.session_key) return;
      if (!isForActiveSession(d)) {
        try {
          await refreshStatus();
          await loadSessions();
        } catch (_: any) {}
        return;
      }
      pruneLiveOpenKeys();
      state.streamSay = "";
      state.streamReasoning = "";
      state.liveTools = [];
      state.liveStepOpen = false;
      updateBusyUI(false);
      updateQueueUI(0, "");
      if (d.outcome === "error" || d.error) {
        const errMsg = d.error || "Request failed";
        toast(errMsg, "err");
        showChatError(errMsg);
      }
      if (d.restored_prompt && typeof d.restored_prompt === "string") {
        const ta = $("composer-input");
        if (ta) {
          const cur = ta.value;
          ta.value = cur.trim() ? `${d.restored_prompt}\n${cur}` : d.restored_prompt;
          syncComposerHeight();
          updateMentionHighlight();
          syncComposerSendState();
          ta.focus();
        }
      }
      if (d.title && state.activeSession && state.activeSession.id === d.session_id) {
        state.activeSession.title = d.title;
        $("topbar-title").textContent = d.title;
      }
      try {
        await refreshStatus();
        await loadSessions();
        if (state.activeSession) {
          await loadSession(state.activeSession.id);
        }
      } catch (_: any) {}
      if (typeof coloModEmit === "function") coloModEmit("sse", { type: "done", data: d });
    });
  }

  document.addEventListener("visibilitychange", () => {
    if (!document.hidden) {
      if (!state.sse || state.sse.readyState === EventSource.CLOSED) {
        connectSSE();
      }
      if (state.status && state.status.busy) {
        reconcileBusyState(true);
      }
    }
  });

