  function getPackEditorLang() {
    const fn = ($("pi-filename").value || "").trim().toLowerCase();
    return fn.endsWith(".ini") || fn.endsWith(".cfg") || fn.endsWith(".conf") ? "ini" : "lua";
  }

  function setEditorKind(kind: any) {
    state.editorKind = kind === "agent" ? "agent" : "pack";
    const kb = $("pi-kind-badge");
    if (kb) kb.textContent = state.editorKind === "agent" ? "AGENT" : "PACK";
    qsa("#pi-kind-toggle .seg-btn").forEach((b) => {
      b.classList.toggle("active", b.dataset.kind === state.editorKind);
    });
    const saveBtn = $("btn-pi-save");
    if (saveBtn) {
      saveBtn.textContent = state.editorKind === "agent" ? "Save Agent" : "Save & Enable Pack";
    }
  }

  function setEditorFullscreen(on: any) {
    state.editorFullscreen = !!on;
    const dlg = $("pack-editor-dialog");
    const bd = $("pack-install-modal");
    const btn = $("btn-pi-fullscreen");
    if (dlg) dlg.classList.toggle("fullscreen", state.editorFullscreen);
    if (bd) bd.classList.toggle("editor-fullscreen", state.editorFullscreen);
    if (btn) {
      btn.classList.toggle("active", state.editorFullscreen);
      btn.textContent = state.editorFullscreen ? "⤡ Exit Fullscreen" : "⛶ Fullscreen";
    }
    requestAnimationFrame(syncPackEditorView);
  }

  function refreshAiBuilderModelBadge() {
    const st = state.status;
    const text =
      st && st.connected && st.model
        ? `${st.provider_name || st.provider_kind || "provider"} · ${st.model}`
        : "Not connected — configure a provider first";
    for (const id of ["pi-ai-model-badge", "sk-ai-model-badge", "mod-ai-model-badge"]) {
      const el = $(id);
      if (el) el.textContent = text;
    }
  }

  function setAiBuilderOpen(on: any) {
    state.aiBuilderOpen = !!on;
    const pane = $("pi-ai-pane");
    const btn = $("btn-pi-ai-toggle");
    setDockPane(pane, state.aiBuilderOpen);
    if (btn) btn.classList.toggle("active", state.aiBuilderOpen);
    refreshAiBuilderModelBadge();
    if (state.aiBuilderOpen && $("pi-ai-prompt")) {
      requestAnimationFrame(() => $("pi-ai-prompt").focus());
    }
  }

  function setEditorValStatus(kind: string, msg: string) {
    const el = $("pi-val-status");
    if (!el) return;
    if (!msg) {
      el.hidden = true;
      el.textContent = "";
      el.title = "";
      el.className = "editor-val-badge";
      return;
    }
    el.hidden = false;
    el.className = `editor-val-badge ${kind}`;
    el.textContent = msg;
    el.title = msg;
  }

  function updateAiBuilderUndoBtn() {
    const btn = $("btn-pi-ai-undo");
    if (!btn) return;
    const n = (state.aiBuilderUndoStack || []).length;
    btn.hidden = n === 0;
    btn.disabled = !!state.aiBuilderBusy;
    const lbl = n > 0 ? `Undo last AI turn (${n})` : "Undo AI edit";
    btn.title = lbl;
    btn.setAttribute("aria-label", lbl);
  }

  function undoAiPackBuilderTurn(targetIdx?: number) {
    if (state.aiBuilderBusy) {
      toast("Stop AI build before undoing", "err");
      return;
    }
    let snap: any = null;
    if (typeof targetIdx === "number") {
      const msg = (state.aiBuilderHistory || [])[targetIdx];
      snap = msg && msg.undoSnap ? msg.undoSnap : null;
    } else if (state.aiBuilderUndoStack && state.aiBuilderUndoStack.length > 0) {
      snap = state.aiBuilderUndoStack.pop();
    }
    if (!snap) return;
    $("pi-content").value = snap.code ?? "";
    if (typeof snap.filename === "string") $("pi-filename").value = snap.filename;
    if (snap.kind) setEditorKind(snap.kind);
    const keepLen = Math.min(state.aiBuilderHistory.length, snap.historyIdx);
    state.aiBuilderHistory.length = Math.max(0, keepLen);
    state.aiBuilderUndoStack = (state.aiBuilderUndoStack || []).filter(
      (s: any) => s.historyIdx < snap.historyIdx
    );
    state.aiBuilderPendingAsk = null;
    const promptEl = $("pi-ai-prompt");
    if (promptEl && snap.prompt && (typeof targetIdx === "number" || !promptEl.value.trim())) {
      promptEl.value = snap.prompt;
      promptEl.focus();
    }
    setEditorValStatus("", "");
    syncPackEditorView();
    updateAiBuilderUndoBtn();
    renderAiBuilderLog();
    toast("Undid AI turn");
  }

  function aiBuilderMsgCopyText(m: any): string {
    const parts: string[] = [];
    if (m.text) parts.push(String(m.text));
    if (m.ask && m.ask.question) {
      const cleanQ = String(m.ask.question).replace(/\s+\[?multi\]?\s*$/i, "");
      parts.push(cleanQ);
      if (m.ask.body) parts.push(String(m.ask.body));
    }
    return parts.join("\n\n");
  }

  function wireAiBuilderLogStick(log: HTMLElement) {
    if (log.dataset.stickWired) return;
    log.dataset.stickWired = "1";
    log.dataset.stick = "1";
    log.addEventListener("scroll", () => {
      const gap = log.scrollHeight - log.scrollTop - log.clientHeight;
      log.dataset.stick = gap <= 24 ? "1" : "0";
    });
    log.addEventListener("click", (ev: Event) => {
      const copyCode = tgt(ev).closest(".copy-code-btn");
      if (copyCode) {
        const code = copyCode.closest(".code-block-wrap")?.querySelector("code");
        copyText(code ? code.textContent : "");
        flashCopied(copyCode);
      }
    });
  }

  function isAiBuilderLogSticky(log: HTMLElement) {
    wireAiBuilderLogStick(log);
    const gap = log.scrollHeight - log.scrollTop - log.clientHeight;
    return log.dataset.stick !== "0" && gap <= 24;
  }

  function renderAiBuilderLog(forceScroll = false) {
    const log = $("pi-ai-log");
    const empty = $("pi-ai-empty");
    if (!log) return;
    wireAiBuilderLogStick(log);
    if (forceScroll) log.dataset.stick = "1";
    const shouldStick = forceScroll || isAiBuilderLogSticky(log);
    const items = state.aiBuilderHistory || [];
    const hasLive = !!state.aiBuilderLive;
    if (!items.length && !hasLive) {
      if (empty) empty.hidden = false;
      qselAll(log, ".editor-ai-msg, .editor-ai-live").forEach((n) => n.remove());
      return;
    }
    if (empty) empty.hidden = true;
    const liveEl = qsel(log, ".editor-ai-live");
    qselAll(log, ".editor-ai-msg").forEach((n) => n.remove());
    for (let idx = 0; idx < items.length; idx++) {
      const m = items[idx];
      const div = document.createElement("div");
      div.className = `editor-ai-msg ${m.role === "user" ? "user" : m.isErr ? "ai err" : m.ask ? "ai ask" : "ai"}`;
      if (m.meta) {
        const meta = document.createElement("div");
        meta.className = "editor-ai-meta";
        meta.innerHTML = m.meta;
        div.appendChild(meta);
      }
      if (m.text) {
        const body = document.createElement("div");
        if (m.role === "assistant" && !m.isErr) {
          body.className = "msg-body";
          body.innerHTML = renderMarkdown(m.text || "");
        } else {
          body.textContent = m.text || "";
        }
        div.appendChild(body);
      }
      if (m.ask && m.ask.question) {
        const isActiveAsk =
          !m.askAnswered &&
          state.aiBuilderPendingAsk &&
          state.aiBuilderPendingAsk === m.ask &&
          !state.aiBuilderBusy;
        const isMulti =
          /\s\[multi\]\s*$/i.test(m.ask.question) || /\smulti\s*$/i.test(m.ask.question);
        const cleanQ = m.ask.question.replace(/\s+\[?multi\]?\s*$/i, "");
        const opts = (m.ask.body || "")
          .split("\n")
          .map((l: string) => l.trim())
          .filter(Boolean);
        const askWrap = document.createElement("div");
        askWrap.className = "editor-ai-ask";
        askWrap.innerHTML = `
          <div class="editor-ai-ask-q"><strong>Question:</strong> ${esc(cleanQ)}${isMulti ? ` <span class="muted-text">(multi)</span>` : ""}</div>
          <div class="editor-ai-ask-opts">
            ${opts
              .map((line: string) => {
                const [lbl, desc] = line.split("|").map((x: string) => x.trim());
                return `<button type="button" class="ask-opt-btn editor-ai-ask-btn" data-ai-ans="${esc(lbl)}" ${isActiveAsk ? "" : "disabled"}>${isMulti ? `<span class="ask-chk" aria-hidden="true">○</span> ` : ""}<strong>${esc(lbl)}</strong>${desc ? ` <span class="muted-text">— ${esc(desc)}</span>` : ""}</button>`;
              })
              .join("")}
          </div>
          ${isMulti && isActiveAsk ? `<div style="margin-top:6px"><button type="button" class="btn-primary btn-sm" data-ai-ask-submit disabled>Submit selection</button></div>` : ""}
          ${isActiveAsk ? `<div class="muted-text" style="font-size:11px;margin-top:5px">Pick an option above or type a custom reply below.</div>` : ""}`;
        if (isActiveAsk) {
          const selected = new Set<string>();
          const submitMulti = qsel(askWrap, "[data-ai-ask-submit]");
          qselAll(askWrap, "[data-ai-ans]").forEach((b) => {
            b.addEventListener("click", () => {
              const ans = b.dataset.aiAns || "";
              if (isMulti) {
                if (selected.has(ans)) {
                  selected.delete(ans);
                  b.classList.remove("selected");
                  const chk = qsel(b, ".ask-chk");
                  if (chk) chk.textContent = "○";
                } else {
                  selected.add(ans);
                  b.classList.add("selected");
                  const chk = qsel(b, ".ask-chk");
                  if (chk) chk.textContent = "✓";
                }
                if (submitMulti) submitMulti.disabled = selected.size === 0;
              } else {
                m.askAnswered = true;
                state.aiBuilderPendingAsk = null;
                runAiPackBuilder(ans);
              }
            });
          });
          if (submitMulti) {
            submitMulti.addEventListener("click", () => {
              if (!selected.size) return;
              m.askAnswered = true;
              state.aiBuilderPendingAsk = null;
              runAiPackBuilder(Array.from(selected).join(", "));
            });
          }
        }
        div.appendChild(askWrap);
      }
      const copyRaw = aiBuilderMsgCopyText(m);
      const canUndo = !state.aiBuilderBusy && !!m.undoSnap;
      if (copyRaw || canUndo) {
        const foot = document.createElement("div");
        foot.className = "editor-ai-msg-foot";
        const actions = document.createElement("div");
        actions.className = "editor-ai-msg-actions";
        if (canUndo) {
          const uBtn = document.createElement("button");
          uBtn.type = "button";
          uBtn.className = "tiny-copy-btn";
          uBtn.title =
            m.role === "user"
              ? "Undo from this message (restores editor draft & puts prompt back)"
              : "Undo this AI turn and restore previous editor draft";
          uBtn.setAttribute("aria-label", uBtn.title);
          uBtn.innerHTML = ICON_UNDO;
          const undoTargetIdx = idx;
          uBtn.addEventListener("click", () => undoAiPackBuilderTurn(undoTargetIdx));
          actions.appendChild(uBtn);
        }
        if (copyRaw) {
          const cBtn = document.createElement("button");
          cBtn.type = "button";
          cBtn.className = "tiny-copy-btn";
          cBtn.title = "Copy message";
          cBtn.setAttribute("aria-label", "Copy message");
          cBtn.innerHTML = ICON_COPY;
          cBtn.addEventListener("click", () => {
            copyText(copyRaw);
            flashCopied(cBtn);
          });
          actions.appendChild(cBtn);
        }
        foot.appendChild(actions);
        div.appendChild(foot);
      }
      if (liveEl) {
        log.insertBefore(div, liveEl);
      } else {
        log.appendChild(div);
      }
    }
    renderAiBuilderLiveCard(shouldStick);
    if (shouldStick) log.scrollTop = log.scrollHeight;
  }

  function renderAiBuilderLiveCard(forceStick: boolean | null = null) {
    const log = $("pi-ai-log");
    if (!log) return;
    const shouldStick = forceStick !== null ? forceStick : isAiBuilderLogSticky(log);
    const live = state.aiBuilderLive;
    let card = qsel(log, ".editor-ai-live");
    if (!live) {
      if (card) card.remove();
      return;
    }
    const empty = $("pi-ai-empty");
    if (empty) empty.hidden = true;
    if (!card) {
      card = document.createElement("div");
      card.className = "editor-ai-live";
      card.innerHTML = `
        <div class="editor-ai-live-head">
          <span class="spinner accent" aria-hidden="true"></span>
          <span class="sb-label shimmer" data-ai-live-status></span>
          <span class="editor-ai-live-meta" data-ai-live-meta></span>
        </div>
        <div class="think think-live editor-ai-think" data-ai-live-think hidden>
          <button type="button" class="think-head" data-ai-think-toggle>
            <span class="step-dot run" data-ai-think-dot aria-hidden="true"></span>
            <span class="think-title shimmer" data-ai-think-title>Reasoning</span>
            <span class="think-meta" data-ai-think-meta></span>
            <span class="think-mode-hint" data-ai-think-hint></span>
            <span class="chev" aria-hidden="true"></span>
          </button>
          <div class="think-window" data-ai-think-win></div>
        </div>
        <div class="editor-ai-tools" data-ai-live-tools hidden></div>
        <div class="editor-ai-live-say msg-body" data-ai-live-say hidden></div>`;
      const tgl = qsel(card, "[data-ai-think-toggle]");
      if (tgl) {
        tgl.addEventListener("click", () => {
          state.aiBuilderThinkOpen = !state.aiBuilderThinkOpen;
          renderAiBuilderLiveCard();
        });
      }
      log.appendChild(card);
    }

    const stEl = qsel(card, "[data-ai-live-status]");
    const metaEl = qsel(card, "[data-ai-live-meta]");
    const lbl = live.status || (live.reasoning ? "Thinking" : "Building");
    const fullLbl = /(\.\.\.|…)$/.test(lbl) ? lbl : `${lbl}…`;
    if (stEl && stEl.textContent !== fullLbl) stEl.textContent = fullLbl;

    const secs = ((Date.now() - live.startedAt) / 1000).toFixed(1);
    const metaParts = [];
    if (live.step > 0) metaParts.push(`step ${live.step}`);
    metaParts.push(`${secs}s`);
    const metaStr = metaParts.join(" · ");
    if (metaEl && metaEl.textContent !== metaStr) metaEl.textContent = metaStr;

    const footerSt = $("pi-ai-status");
    if (footerSt) {
      const fTxt = `${fullLbl} (${metaStr})`;
      if (footerSt.textContent !== fTxt) footerSt.textContent = fTxt;
    }

    const thinkBox = qsel(card, "[data-ai-live-think]");
    const hasThink = !!(live.reasoning && live.reasoning.trim());
    if (thinkBox) {
      thinkBox.hidden = !hasThink;
      if (hasThink) {
        const thinkDone = !!(
          (live.say && live.say.trim()) ||
          (live.tools && live.tools.length > 0) ||
          (live.status && !/^(Thinking|Connecting)/i.test(live.status))
        );
        thinkBox.classList.toggle("open", !!state.aiBuilderThinkOpen);
        thinkBox.classList.toggle("done", thinkDone);
        const tDot = qsel(card, "[data-ai-think-dot]");
        const tTitle = qsel(card, "[data-ai-think-title]");
        if (tDot) tDot.className = thinkDone ? "step-dot ok" : "step-dot run";
        if (tTitle) tTitle.classList.toggle("shimmer", !thinkDone);
        const tMeta = qsel(card, "[data-ai-think-meta]");
        const tHint = qsel(card, "[data-ai-think-hint]");
        const tWin = qsel(card, "[data-ai-think-win]");
        const cm = `${fmtChars(live.reasoning.length)} chars`;
        const hi = state.aiBuilderThinkOpen ? "fold" : "expand";
        if (tMeta && tMeta.textContent !== cm) tMeta.textContent = cm;
        if (tHint && tHint.textContent !== hi) tHint.textContent = hi;
        if (tWin && tWin.textContent !== live.reasoning) {
          const atBottom =
            !state.aiBuilderThinkOpen ||
            tWin.scrollHeight - tWin.scrollTop - tWin.clientHeight <= 24;
          tWin.textContent = live.reasoning;
          if (atBottom) tWin.scrollTop = tWin.scrollHeight;
        }
      }
    }

    const toolsEl = qsel(card, "[data-ai-live-tools]");
    if (toolsEl) {
      const tools = live.tools || [];
      toolsEl.hidden = !tools.length;
      const sig = tools.map((t: any) => `${t.name}|${t.arg}|${t.state}|${t.note}`).join(";");
      if (toolsEl.dataset.sig !== sig) {
        toolsEl.dataset.sig = sig;
        toolsEl.innerHTML = tools
          .map((t: any) => {
            const cls = t.state === "ok" ? "ok" : t.state === "err" ? "err" : "run";
            const icon =
              t.state === "ok"
                ? "✓"
                : t.state === "err"
                ? "✗"
                : `<span class="step-dot run" aria-hidden="true"></span>`;
            return `<div class="editor-ai-tool ${cls}">${icon} <code>&amp;${esc(t.name)}${t.arg ? ` ${esc(t.arg)}` : ""}</code>${t.note ? ` <span class="muted-text">${esc(t.note)}</span>` : ""}</div>`;
          })
          .join("");
      }
    }

    const sayEl = qsel(card, "[data-ai-live-say]");
    if (sayEl) {
      const hasSay = !!(live.say && live.say.trim());
      sayEl.hidden = !hasSay;
      if (hasSay) {
        const sSig = `${live.say.length}:${live.say.slice(-16)}`;
        if (sayEl.dataset.sig !== sSig) {
          sayEl.dataset.sig = sSig;
          sayEl.innerHTML = renderMarkdown(live.say);
        }
      }
    }

    if (shouldStick) log.scrollTop = log.scrollHeight;
  }

  function stopAiBuilderRun() {
    state.aiBuilderRunSeq++;
    if (state.aiBuilderAbort) {
      try {
        state.aiBuilderAbort.abort();
      } catch (_: any) {}
      state.aiBuilderAbort = null;
    }
  }

  async function validatePackEditor() {
    const content = $("pi-content").value;
    const filename = $("pi-filename").value.trim() || "addon.lua";
    if (!content.trim()) {
      setEditorValStatus("err", "Editor is empty");
      return false;
    }
    setEditorValStatus("", "Validating…");
    try {
      const res = await api("/api/packs/validate", {
        method: "POST",
        body: { filename, content, kind: state.editorKind },
      });
      if (res.valid) {
        const cmds = (res.commands || []).length;
        const sks = (res.skills || []).length;
        const kindTag = res.is_agent ? "agent" : "pack";
        setEditorValStatus(
          "ok",
          `✓ Valid ${kindTag} '${res.name}' (${cmds} cmd${cmds === 1 ? "" : "s"}${sks ? `, ${sks} skill${sks === 1 ? "" : "s"}` : ""})`
        );
        return true;
      }
      setEditorValStatus("err", `✗ ${res.error || "Invalid"}`);
      return false;
    } catch (e: any) {
      setEditorValStatus("err", `✗ ${e.message}`);
      return false;
    }
  }

  async function runAiPackBuilder(overridePrompt: string | null = null) {
    if (state.aiBuilderBusy) {
      stopAiBuilderRun();
      return;
    }
    const promptEl = $("pi-ai-prompt");
    const rawPrompt =
      typeof overridePrompt === "string"
        ? overridePrompt.trim()
        : (promptEl && promptEl.value.trim()) || "";
    const prompt = rawPrompt;
    if (!prompt) {
      toast("Describe the Lua pack or agent you want to build", "err");
      if (promptEl) promptEl.focus();
      return;
    }
    if (!state.status || !state.status.connected) {
      toast("Connect a provider & model first in Providers & Models", "err");
      return;
    }

    // Clear any pending ask when the user replies via text box or option button
    if (state.aiBuilderPendingAsk) {
      state.aiBuilderHistory.forEach((h) => {
        if (h.ask === state.aiBuilderPendingAsk) h.askAnswered = true;
      });
      state.aiBuilderPendingAsk = null;
    }

    state.aiBuilderBusy = true;
    const runSeq = ++state.aiBuilderRunSeq;
    const controller = new AbortController();
    state.aiBuilderAbort = controller;
    const sendBtn = $("btn-pi-ai-send");
    const stEl = $("pi-ai-status");
    if (sendBtn) {
      sendBtn.disabled = false;
      sendBtn.textContent = "Stop";
      sendBtn.classList.add("danger-stop");
    }

    const priorHistory = state.aiBuilderHistory
      .filter((x) => !x.isErr)
      .map((x) => ({
        role: x.role,
        text: x.ask
          ? `${x.text ? x.text + "\n" : ""}[Asked user]: ${x.ask.question}${x.ask.body ? "\n" + x.ask.body : ""}`
          : x.text,
      }));
    const prevCode = $("pi-content").value;
    const prevFn = $("pi-filename").value;
    const turnSnap = {
      code: prevCode,
      filename: prevFn,
      kind: state.editorKind,
      historyIdx: state.aiBuilderHistory.length,
      prompt,
    };
    state.aiBuilderUndoStack.push(turnSnap);
    updateAiBuilderUndoBtn();

    state.aiBuilderHistory.push({ role: "user", text: prompt, undoSnap: turnSnap });
    state.aiBuilderLive = {
      startedAt: Date.now(),
      step: 1,
      status: "Connecting to sandboxed agent",
      reasoning: "",
      say: "",
      tools: [],
    };
    renderAiBuilderLog(true);
    if (promptEl && typeof overridePrompt !== "string") promptEl.value = "";

    if (state.aiBuilderTimer) clearInterval(state.aiBuilderTimer);
    state.aiBuilderTimer = setInterval(() => {
      if (state.aiBuilderLive) renderAiBuilderLiveCard();
    }, 250);

    const applyDraftToEditor = (draft: any) => {
      if (!draft || !draft.code) return;
      if (draft.filename) $("pi-filename").value = draft.filename;
      if (typeof draft.is_agent === "boolean") {
        setEditorKind(draft.is_agent ? "agent" : "pack");
      }
      $("pi-content").value = draft.code;
      $("pi-content").scrollTop = 0;
      syncPackEditorView();
      if (draft.valid) {
        setEditorValStatus(
          "ok",
          `✓ Valid ${draft.is_agent ? "agent" : "pack"} '${draft.pack_name || ""}'`
        );
      } else if (draft.validation_error) {
        setEditorValStatus("err", `✗ ${draft.validation_error}`);
      }
    };

    try {
      const resp = await fetch("/api/packs/ai-build?stream=1", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          Accept: "text/event-stream",
        },
        body: JSON.stringify({
          prompt,
          kind: state.editorKind,
          format: getPackEditorLang(),
          filename: prevFn.trim(),
          current_code: prevCode,
          history: priorHistory,
          stream: true,
        }),
        signal: controller.signal,
      });

      const ctype = (resp.headers.get("content-type") || "").toLowerCase();
      let res = null;

      if (!resp.ok && !ctype.includes("text/event-stream")) {
        const errJson = await resp.json().catch(() => ({}));
        throw new Error(errJson.error || `HTTP ${resp.status}`);
      }

      if (ctype.includes("text/event-stream") && resp.body) {
        const reader = resp.body.getReader();
        const dec = new TextDecoder();
        let buf = "";

        const handleSseBlock = (block: string) => {
          if (runSeq !== state.aiBuilderRunSeq) return;
          if (!block.trim()) return;
          let evName = "message";
          const dataLines = [];
          for (const line of block.split(/\r?\n/)) {
            if (line.startsWith("event:")) evName = line.slice(6).trim();
            else if (line.startsWith("data:")) dataLines.push(line.slice(5).trimStart());
          }
          if (!dataLines.length) return;
          let payload = null;
          try {
            payload = JSON.parse(dataLines.join("\n"));
          } catch (_: any) {
            return;
          }
          const live = state.aiBuilderLive;
          if (!live) return;
          if (evName === "start") {
            live.status = `Thinking (${payload.model || "model"})`;
            renderAiBuilderLiveCard();
          } else if (evName === "status") {
            live.status = payload.status || "Working";
            if (payload.step) live.step = payload.step;
            renderAiBuilderLiveCard();
          } else if (evName === "reasoning") {
            if (typeof payload.delta === "string") live.reasoning = (live.reasoning || "") + payload.delta;
            else live.reasoning = payload.text || "";
            if (!live.status || live.status.startsWith("Connecting")) live.status = "Thinking";
            if (payload.step) live.step = payload.step;
            renderAiBuilderLiveCard();
          } else if (evName === "say") {
            if (typeof payload.delta === "string") live.say = (live.say || "") + payload.delta;
            else live.say = payload.text || "";
            live.status = "Writing summary";
            renderAiBuilderLiveCard();
          } else if (evName === "tool_start") {
            const label =
              payload.name === "set_draft"
                ? `Validating ${payload.argument || "draft"}`
                : payload.name === "lua"
                ? `Testing in LuaJIT`
                : payload.name === "web"
                ? `Searching web`
                : payload.name === "fetch"
                ? `Fetching docs`
                : `Running &${payload.name}`;
            live.status = label;
            live.tools.push({
              name: payload.name || "tool",
              arg: payload.argument || "",
              state: "run",
              note: "running…",
            });
            renderAiBuilderLiveCard();
          } else if (evName === "tool_result") {
            const last = live.tools[live.tools.length - 1];
            const ok = payload.kind !== "err";
            const note = ok
              ? payload.name === "set_draft"
                ? "valid"
                : "ok"
              : (payload.output || "error").slice(0, 72);
            if (last && last.name === payload.name && last.state === "run") {
              last.state = ok ? "ok" : "err";
              last.note = note;
            } else {
              live.tools.push({
                name: payload.name || "tool",
                arg: payload.argument || "",
                state: ok ? "ok" : "err",
                note,
              });
            }
            live.status =
              payload.name === "set_draft"
                ? ok
                  ? "Draft validated"
                  : "Fixing validation error"
                : payload.name === "lua"
                ? "Analyzing Lua test output"
                : payload.name === "web" || payload.name === "fetch"
                ? "Analyzing web results"
                : "Working";
            renderAiBuilderLiveCard();
          } else if (evName === "draft") {
            if (payload.valid && payload.code) {
              applyDraftToEditor(payload);
            } else if (payload.validation_error) {
              setEditorValStatus("err", `Fixing: ${payload.validation_error}`);
            }
          } else if (evName === "step_done") {
            live.step = (payload.step || live.step) + 1;
            renderAiBuilderLiveCard();
          } else if (evName === "done") {
            res = payload;
          }
        };

        while (true) {
          const { value, done } = await reader.read();
          if (runSeq !== state.aiBuilderRunSeq) return;
          if (done) break;
          buf += dec.decode(value, { stream: true });
          let idx;
          while ((idx = buf.indexOf("\n\n")) !== -1) {
            const blk = buf.slice(0, idx);
            buf = buf.slice(idx + 2);
            handleSseBlock(blk);
          }
        }
        if (runSeq !== state.aiBuilderRunSeq) return;
        buf += dec.decode();
        if (buf.trim()) handleSseBlock(buf);
      } else {
        res = await resp.json();
      }
      if (runSeq !== state.aiBuilderRunSeq) return;

      if (!res) {
        throw new Error("AI builder stream ended without a final response");
      }

      if (res.has_draft && res.code) {
        applyDraftToEditor(res);
      }
      if (res.outcome === "ask" && res.ask && res.ask.question) {
        const timing = res.elapsed_ms
          ? `<span class="muted-text">${(res.elapsed_ms / 1000).toFixed(1)}s</span>`
          : "";
        state.aiBuilderLive = null;
        state.aiBuilderPendingAsk = res.ask;
        state.aiBuilderHistory.push({
          role: "assistant",
          text: res.message || "",
          ask: res.ask,
          askAnswered: false,
          meta: `<span class="editor-val-badge">? Clarification needed</span> ${timing}`,
          isErr: false,
          undoSnap: turnSnap,
        });
        renderAiBuilderLog();
        if (promptEl) promptEl.focus();
      } else {
        const hasDraft = !!res.has_draft;
        const ok = !!res.ok;
        const badgeHtml =
          hasDraft && res.valid
            ? `<span class="editor-val-badge ok">✓ Valid ${res.is_agent ? "agent" : "pack"}${res.pack_name ? ` '${esc(res.pack_name)}'` : ""}</span>`
            : hasDraft
            ? `<span class="editor-val-badge err">✗ ${esc(res.validation_error || "Validation error")}</span>`
            : ok
            ? `<span class="editor-val-badge">Reply</span>`
            : `<span class="editor-val-badge err">Error</span>`;
        const timing = res.elapsed_ms ? `<span class="muted-text">${(res.elapsed_ms / 1000).toFixed(1)}s</span>` : "";
        const cmds = (res.commands || []).map((c: any) => `<code>&amp;${esc(c)}</code>`).join(" ");
        if (hasDraft) {
          setEditorValStatus(
            res.valid ? "ok" : "err",
            res.valid
              ? `✓ Valid ${res.is_agent ? "agent" : "pack"} '${res.pack_name || ""}'`
              : `✗ ${res.validation_error || "Check code"}`
          );
        }
        state.aiBuilderLive = null;
        state.aiBuilderHistory.push({
          role: "assistant",
          text:
            res.message ||
            (hasDraft && res.valid
              ? "Generated and validated draft in editor."
              : res.error || "Failed to generate draft."),
          meta: `${badgeHtml} ${cmds} ${timing}`,
          isErr: !ok,
          undoSnap: turnSnap,
        });
        renderAiBuilderLog();
        if (hasDraft && res.valid) {
          toast(`AI built valid ${res.is_agent ? "agent" : "pack"} '${res.pack_name || res.filename}'`);
        } else if (!ok && res.error) {
          toast(res.error, "err");
        }
      }
    } catch (err: any) {
      if (runSeq !== state.aiBuilderRunSeq) return;
      state.aiBuilderLive = null;
      if (err && err.name === "AbortError") {
        state.aiBuilderHistory.push({
          role: "assistant",
          text: "Build stopped.",
          isErr: true,
          undoSnap: turnSnap,
        });
        renderAiBuilderLog();
        toast("AI build cancelled");
      } else {
        state.aiBuilderHistory.push({
          role: "assistant",
          text: err.message,
          isErr: true,
          undoSnap: turnSnap,
        });
        renderAiBuilderLog();
        toast(err.message, "err");
      }
    } finally {
      if (runSeq === state.aiBuilderRunSeq) {
        if (state.aiBuilderTimer) {
          clearInterval(state.aiBuilderTimer);
          state.aiBuilderTimer = null;
        }
        state.aiBuilderAbort = null;
        state.aiBuilderLive = null;
        state.aiBuilderBusy = false;
        if (sendBtn) {
          sendBtn.disabled = false;
          sendBtn.textContent = "Build with AI";
          sendBtn.classList.remove("danger-stop");
        }
        if (stEl) stEl.textContent = "";
        updateAiBuilderUndoBtn();
        renderAiBuilderLog();
      }
    }
  }

  function syncPackEditorView() {
    const ta = $("pi-content");
    const hi = $("pi-highlight");
    const pre = $("pi-pre");
    const gutter = $("pi-gutter");
    if (!ta || !hi) return;
    const text = ta.value || "";
    const lang = getPackEditorLang();

    // Show starter/template buttons ONLY while the editor is empty so clicking one never wipes user code!
    const tplWrap = $("pi-templates-wrap");
    if (tplWrap) tplWrap.hidden = text.trim().length > 0;

    const badge = $("pi-lang-badge");
    if (badge) badge.textContent = lang.toUpperCase();
    qsa("#pi-fmt-toggle .seg-btn").forEach((b) => {
      b.classList.toggle("active", b.dataset.fmt === lang);
    });
    const ref = $("pi-ref");
    if (ref) {
      ref.textContent =
        lang === "ini"
          ? "[pack]/[agent] · enable_packs / disable_packs · [command.<name>] · [skill.<name>]"
          : "ctx: arg, body, root · colo: ok, err, http, json_encode/decode, state_get/set, attach_image, exec";
    }

    // Trailing space/newline keeps scroll height identical when the file ends with a newline.
    const rendered = highlightCode(text, lang);
    hi.innerHTML = text.endsWith("\n") ? rendered + " " : rendered || " ";

    const lines = text.split("\n");
    const nums = [];
    for (let i = 1; i <= Math.max(1, lines.length); i++) nums.push(String(i));
    if (gutter) gutter.textContent = nums.join("\n");

    if (pre) {
      pre.scrollTop = ta.scrollTop;
      pre.scrollLeft = ta.scrollLeft;
    }
    if (gutter) gutter.scrollTop = ta.scrollTop;

    const pos = ta.selectionStart || 0;
    const before = text.slice(0, pos);
    const ln = before.split("\n").length;
    const col = pos - before.lastIndexOf("\n");
    const stat = $("pi-stat");
    if (stat) {
      stat.textContent = `Ln ${ln}, Col ${col} · ${lines.length} line${lines.length === 1 ? "" : "s"} · ${lang.toUpperCase()}`;
    }
  }

  function openPackInstallModal(opts: PackInstallOptions = {}) {
    const kind = opts.kind === "agent" ? "agent" : "pack";
    setEditorKind(kind);
    $("pack-install-title").textContent =
      opts.title || (kind === "agent" ? "Agent Code Editor" : "LuaJIT / INI Pack Editor");
    $("pi-filename").value = opts.filename || (kind === "agent" ? "my-agent.lua" : "mytools.lua");
    $("pi-scope").value = opts.scope || "global";
    $("pi-source").value = "";
    if ($("pi-source-wrap")) $("pi-source-wrap").hidden = true;
    // Start EMPTY for new packs/agents so template buttons appear safely and never overwrite code!
    $("pi-content").value = opts.content !== undefined ? opts.content : "";
    stopAiBuilderRun();
    state.aiBuilderHistory = [];
    state.aiBuilderPendingAsk = null;
    state.aiBuilderUndoStack = [];
    updateAiBuilderUndoBtn();
    renderAiBuilderLog();
    setEditorValStatus("", "");
    setEditorFullscreen(!!opts.fullscreen);
    setAiBuilderOpen(!!opts.openAI);
    $("pack-install-modal").hidden = false;
    syncPackEditorView();
    requestAnimationFrame(() => {
      if (opts.openAI && $("pi-ai-prompt")) $("pi-ai-prompt").focus();
      else $("pi-content").focus();
    });
  }

  function addCmdEditorRow(cmd: PackCommand = {}) {
    const row = document.createElement("div");
    row.className = "cmd-editor-row";
    const h = cmd.handler || "lua";
    const isLua = h === "lua";
    row.innerHTML = `
      <div class="form-row">
        <label>Command Name (no &amp;)<input class="field-input cmd-name" value="${esc(cmd.name || "")}" placeholder="lookup_ticket" required></label>
        <label>Signature<input class="field-input cmd-sig" value="${esc(cmd.signature || "")}" placeholder="&amp;lookup_ticket <id>"></label>
      </div>
      <label>Description<input class="field-input cmd-desc" value="${esc(cmd.description || "")}" placeholder="Fetch ticket details from backend"></label>
      <div class="form-row">
        <label>Handler Type
          <select class="field-input cmd-handler">
            <option value="lua" ${h === "lua" ? "selected" : ""}>lua (LuaJIT script)</option>
            <option value="event" ${h === "event" ? "selected" : ""}>event (no script — declarative log/reply)</option>
            <option value="webhook" ${h === "webhook" ? "selected" : ""}>webhook (HTTP POST JSON)</option>
            <option value="exec" ${h === "exec" ? "selected" : ""}>exec (shell command)</option>
            <option value="external" ${h === "external" ? "selected" : ""}>external (SSE + /api/tool-calls)</option>
          </select>
        </label>
        <label>Timeout (sec)<input type="number" class="field-input cmd-timeout" value="${esc(cmd.timeout || 30)}" min="1" max="600"></label>
      </div>
      <label><span class="cmd-target-lbl">${isLua ? "LuaJIT Script (receives global ctx &amp; colo)" : h === "event" ? "Optional static confirmation reply (leave blank for default ok)" : "Target (shell command or URL)"}</span>
        <textarea class="field-input mono-textarea cmd-target" rows="${isLua ? 4 : 1}" spellcheck="false" placeholder="${esc(isLua ? 'if ctx.arg == "" then return colo.err("missing arg") end\nreturn colo.ok("Got: " .. ctx.arg)' : h === "event" ? 'Recorded in journal.' : 'echo $COLO_ARG  OR  http://127.0.0.1:9000/hook')}">${esc(cmd.target || "")}</textarea>
      </label>
      <div class="lua-test-out" hidden></div>
      <div class="section-row">
        <div style="display:flex;gap:14px">
          <label class="check-row"><input type="checkbox" class="cmd-hdr" ${cmd.takes_header !== false ? "checked" : ""}><span>Takes header args</span></label>
          <label class="check-row"><input type="checkbox" class="cmd-body" ${cmd.takes_body ? "checked" : ""}><span>Takes multiline body</span></label>
        </div>
        <div style="display:flex;gap:6px">
          <button type="button" class="chip-btn test-lua-btn" ${isLua ? "" : "hidden"}>Test Lua</button>
          <button type="button" class="chip-btn rm-cmd-row" style="color:var(--removed)">Remove</button>
        </div>
      </div>`;
    const hSel = qsel(row, ".cmd-handler");
    const tArea = qsel(row, ".cmd-target");
    const tLbl = qsel(row, ".cmd-target-lbl");
    const testBtn = qsel(row, ".test-lua-btn");
    const testOut = qsel(row, ".lua-test-out");
    hSel.addEventListener("change", () => {
      const luaNow = hSel.value === "lua";
      const evNow = hSel.value === "event";
      tLbl.textContent = luaNow
        ? "LuaJIT Script (receives global ctx & colo)"
        : evNow
        ? "Optional static confirmation reply (leave blank for default ok)"
        : "Target (shell command or URL)";
      tArea.rows = luaNow ? 4 : 1;
      tArea.placeholder = luaNow
        ? 'if ctx.arg == "" then return colo.err("missing arg") end\nreturn colo.ok("Got: " .. ctx.arg)'
        : evNow
        ? "Recorded in journal."
        : "echo $COLO_ARG  OR  http://127.0.0.1:9000/hook";
      testBtn.hidden = !luaNow;
      if (!luaNow) testOut.hidden = true;
    });
    testBtn.addEventListener("click", async () => {
      const code = tArea.value.trim();
      const cname = qsel(row, ".cmd-name").value.trim() || "test";
      if (!code) return toast("Enter LuaJIT code first", "err");
      testBtn.disabled = true;
      testOut.hidden = false;
      testOut.className = "lua-test-out";
      testOut.textContent = "Running in LuaJIT...";
      try {
        const res = await api("/api/packs/test", {
          method: "POST",
          body: { command: cname, lua_code: code, argument: "sample", body: "" },
        });
        testOut.className = `lua-test-out ${res.ok ? "" : "err"}`;
        testOut.textContent = `[§${res.kind}] ${res.output}`;
      } catch (e: any) {
        testOut.className = "lua-test-out err";
        testOut.textContent = e.message;
      } finally {
        testBtn.disabled = false;
      }
    });
    qsel(row, ".rm-cmd-row").addEventListener("click", () => row.remove());
    $("pk-commands-list").appendChild(row);
  }

  function openPackModal(existing: Pack | null = null) {
    state.editingPackName = existing ? existing.name : null;
    $("pack-modal-title").textContent = existing ? `Edit Pack: ${existing.name}` : "Create Custom Pack";
    $("pk-name").value = existing ? existing.name : "";
    $("pk-name").readOnly = !!existing;
    $("pk-desc").value = existing ? existing.description || "" : "";
    $("pk-instr").value = existing ? existing.instructions || "" : "";
    $("pk-enabled").checked = existing ? !!existing.enabled : true;
    $("pk-scope").value = existing && existing.source_path && existing.source_path.includes(".colosseum") ? "workspace" : "global";
    $("pk-commands-list").innerHTML = "";
    const cmds = (existing && existing.commands) || [];
    if (cmds.length) {
      cmds.forEach(addCmdEditorRow);
    } else {
      addCmdEditorRow({
        name: "hello",
        signature: "&hello <name>",
        description: "Return a custom greeting using LuaJIT",
        handler: "lua",
        target: 'if ctx.arg == "" then return colo.err("missing name") end\nreturn colo.ok("Hello, " .. ctx.arg .. " from " .. ctx.root)',
        takes_header: true,
        takes_body: false,
      });
    }
    $("pack-modal").hidden = false;
  }

