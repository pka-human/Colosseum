  function connectSSE() {
    if (state.sse) state.sse.close();
    const es = new EventSource("/api/events");
    state.sse = es;
    es.addEventListener("connected", async () => {
      state.lastSseAt = Date.now();
      $("conn-dot").classList.remove("offline");
      $("conn-dot").title = "Connected";
      if (state.wasOffline || (state.status && state.status.busy)) {
        state.wasOffline = false;
        try {
          await refreshStatus();
          if (state.activeSession) await loadSession(state.activeSession.id);
        } catch (_: any) {}
      }
    });
    es.onerror = () => {
      state.wasOffline = true;
      $("conn-dot").classList.add("offline");
      $("conn-dot").title = "Reconnecting...";
    };
    es.addEventListener("status", (e) => {
      state.lastSseAt = Date.now();
      const d = JSON.parse(e.data);
      const txt = d.status || "Working...";
      if (state.status) state.status.live_status = txt;
      updateBusyUI(true, txt);
      renderLiveRegion();
    });
    es.addEventListener("say", (e) => {
      state.lastSseAt = Date.now();
      state.sseStreamSeq++;
      const d = JSON.parse(e.data);
      state.streamSay = d.text || "";
      renderLiveRegion();
    });
    es.addEventListener("reasoning", (e) => {
      state.lastSseAt = Date.now();
      state.sseStreamSeq++;
      const d = JSON.parse(e.data);
      state.streamReasoning = d.text || "";
      renderLiveRegion();
    });
    es.addEventListener("queue", (e) => {
      state.lastSseAt = Date.now();
      try {
        const d = JSON.parse(e.data);
        updateQueueUI(d.queue_len || 0, d.queued_text || "");
      } catch (_: any) {}
    });
    es.addEventListener("plan", (e) => {
      state.lastSseAt = Date.now();
      const d = JSON.parse(e.data);
      if (state.activeSession) {
        state.activeSession.plan = d.plan || "";
        renderInspector();
      }
    });
    es.addEventListener("todo", (e) => {
      state.lastSseAt = Date.now();
      const d = JSON.parse(e.data);
      if (state.activeSession) {
        state.activeSession.todo = d.todo || "";
        renderInspector();
      }
    });
    es.addEventListener("subagents", (e) => {
      state.lastSseAt = Date.now();
      const d = JSON.parse(e.data);
      if (!state.activeSession) return;
      if (d.session_id && state.activeSession.id && d.session_id !== state.activeSession.id) return;
      state.activeSession.subagents = Array.isArray(d.subagents) ? d.subagents : [];
      renderInspector();
      renderSessionsList();
      if (state.viewingSubagent) {
        scheduleSubagentChatRefresh();
      } else {
        renderLiveRegion();
      }
    });
    es.addEventListener("tool_start", (e) => {
      state.lastSseAt = Date.now();
      const d = JSON.parse(e.data);
      state.liveTools.push({ name: d.name, argument: d.argument, body: d.body || "", kind: "", output: "" });
      renderLiveRegion();
    });
    es.addEventListener("tool_result", (e) => {
      state.lastSseAt = Date.now();
      const d = JSON.parse(e.data);
      const last = state.liveTools[state.liveTools.length - 1];
      if (last && last.name === d.name && !last.output) {
        last.kind = d.kind;
        last.output = d.output;
      } else {
        state.liveTools.push(d);
      }
      renderLiveRegion();
    });
    es.addEventListener("step_done", async (e) => {
      state.lastSseAt = Date.now();
      try {
        const d = JSON.parse(e.data || "{}");
        if (typeof d.queue_len === "number") {
          updateQueueUI(d.queue_len, d.queued_text || "");
        }
      } catch (_: any) {}
      // Keep live region intact until loadSession commits the step to #chat-messages (zero &say vanish flicker!).
      if (state.activeSession) {
        await loadSession(state.activeSession.id, { fromStepDone: true });
      }
    });
    es.addEventListener("workspace", async () => {
      state.lastSseAt = Date.now();
      state.activityCache.clear();
      state.openKeys.clear();
      state.mcpToolsCache.clear();
      onWorkspaceChangedForComposer();
      await refreshAll();
    });
    es.addEventListener("update", (e) => {
      state.lastSseAt = Date.now();
      try {
        const u = JSON.parse(e.data);
        renderUpdateUI(u, false);
      } catch (_: any) {}
    });
    es.addEventListener("done", async (e) => {
      state.lastSseAt = Date.now();
      const d = JSON.parse(e.data);
      state.streamSay = "";
      state.streamReasoning = "";
      state.liveTools = [];
      state.liveStepOpen = false;
      updateBusyUI(false);
      updateQueueUI(0, "");
      if (d.error) toast(d.error, "err");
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
      await refreshStatus();
      await loadSessions();
      if (state.activeSession) {
        await loadSession(state.activeSession.id);
      }
    });
  }

  document.addEventListener("visibilitychange", () => {
    if (!document.hidden && state.status && state.status.busy) {
      reconcileBusyState(true);
    }
  });

