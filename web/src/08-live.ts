  function renderChat() {
    if (state.viewingSubagent && state.viewingSubagent.data) {
      renderSubagentChatView();
      return;
    }
    const sess = state.activeSession;
    const sid = sess ? sess.id : 0;
    const events = (sess && sess.events) || [];
    const hero = $("welcome-hero");
    const box = $("chat-messages");
    const busy = !!(state.status && state.status.busy);

    const hasContent =
      events.length > 0 || state.streamSay || state.streamReasoning || state.liveTools.length > 0;
    hero.hidden = hasContent;

    const entries = projectChat(events);
    state.statusEntries = new Map();
    const blocks: any[] = [];
    let curSeg: any = null;
    let lastUserTurn = 0;
    const flushSeg = () => {
      if (curSeg && curSeg.items.length) {
        blocks.push({ type: "rail", seg: curSeg });
      }
      curSeg = null;
    };
    const pushRailItem = (key: any, item: any) => {
      if (!curSeg) curSeg = { firstKey: key, items: [] };
      curSeg.items.push(item);
    };

    for (const entry of entries) {
      if (entry.type === "status") {
        state.statusEntries.set(entry.key, entry);
        pushRailItem(entry.key, { kind: "status", entry });
        continue;
      }
      const e = entry.event;
      if (e.kind === "reasoning" || e.kind === "memo") {
        const allowReasoning = !state.status || state.status.show_reasoning !== false;
        if (allowReasoning && e.body && e.body.trim()) {
          pushRailItem(`th-${e.id}`, { kind: "thought", html: renderThoughtRow(e) });
        }
        continue;
      }
      if (e.kind === "partial") {
        const body = e.body || "";
        const sp = body.indexOf(" ");
        const txt = sp >= 0 ? body.slice(sp + 1) : body;
        pushRailItem(`pt-${e.id}`, {
          kind: "other",
          html: `<div class="status-block static"><div class="sb-head"><span class="sb-label">${esc(txt)} <span class="muted-text">(incomplete)</span></span></div></div>`,
        });
        continue;
      }
      if (e.kind === "ask") {
        const nl = (e.body || "").indexOf("\n");
        const q = (nl >= 0 ? e.body.slice(0, nl) : e.body || "").replace(/ \[multi\]$/, "");
        pushRailItem(`ask-${e.id}`, {
          kind: "other",
          html: `<div class="ask-line"><span class="ask-q">? ${esc(q)}</span>${e.answer ? `<span class="ask-a">↳ ${esc(e.answer)}</span>` : ""}</div>`,
        });
        continue;
      }

      flushSeg();
      if (e.kind === "user") {
        lastUserTurn = e.turn;
        blocks.push({
          type: "html",
          html: `
          <article class="msg-user" data-raw="${esc(e.body)}" data-turn="${e.turn}">
            <div class="msg-body">${renderMarkdown(e.body)}</div>
            <div class="msg-hover-bar">
              <span class="msg-turn-tag">#${e.turn}</span>
              ${!busy ? `<button type="button" class="tiny-copy-btn" data-undo-turn="${e.turn}" title="Undo from this message (restores files & puts prompt back in editor)" aria-label="Undo from this message">${ICON_UNDO}</button>` : ""}
              <button type="button" class="tiny-copy-btn" data-copy-msg title="Copy message" aria-label="Copy message">${ICON_COPY}</button>
            </div>
          </article>`,
        });
      } else if (e.kind === "compact") {
        const nl = (e.body || "").indexOf("\n");
        const first = nl >= 0 ? e.body.slice(0, nl) : e.body || "Context compacted";
        const rest = nl >= 0 ? e.body.slice(nl + 1).trim() : "";
        let ch = `<div class="divider-line"><span>${esc(first)}</span></div>`;
        if (rest) {
          const ck = `cp-${e.id}`;
          ch += `
            <details class="think" data-key="${ck}"${state.openKeys.has(ck) ? " open" : ""}>
              <summary class="think-head">
                <span class="think-title">Compaction summary</span>
                <span class="think-preview">${esc(lastNonEmptyLine(rest))}</span>
                <span class="chev" aria-hidden="true"></span>
              </summary>
              <div class="think-body-wrap"><div class="think-body">${esc(rest)}</div></div>
            </details>`;
        }
        blocks.push({ type: "html", html: ch });
      } else if (e.kind === "say") {
        if (e.body && e.body.trim()) {
          const cycle = e.cycle_ms ? `Cycle · ${fmtDuration(e.cycle_ms)}` : e.elapsed_ms ? fmtDuration(e.elapsed_ms) : "";
          const undoTurn = lastUserTurn || e.turn;
          blocks.push({
            type: "html",
            html: `
            <article class="msg-agent" data-raw="${esc(e.body)}" data-turn="${e.turn}">
              <div class="msg-agent-inner">
                <div class="msg-body">${renderMarkdown(e.body)}</div>
                <div class="msg-foot-row">
                  ${cycle ? `<span class="msg-foot">${esc(cycle)}</span>` : `<span></span>`}
                  <div class="msg-foot-actions">
                    ${!busy ? `<button type="button" class="tiny-copy-btn" data-undo-turn="${undoTurn}" title="Undo this turn and restore modified files" aria-label="Undo this turn">${ICON_UNDO}</button>` : ""}
                    <button type="button" class="tiny-copy-btn" data-copy-msg title="Copy reply" aria-label="Copy reply">${ICON_COPY}</button>
                  </div>
                </div>
              </div>
            </article>`,
          });
        }
      }
    }
    flushSeg();

    const html = blocks
      .map((blk, i) => {
        if (blk.type === "html") return blk.html;
        const isLiveTail = busy && i === blocks.length - 1;
        return renderWorkSegment(sid, blk.seg, isLiveTail);
      })
      .join("");

    box.innerHTML = html;

    if (typeof coloRunMessageDecorators === "function") {
      coloRunMessageDecorators(box, state.activeSession);
    }
    if (typeof coloModEmit === "function") {
      coloModEmit("chat:render", { container: box, session: state.activeSession });
    }

    // Trigger lazy detail load for any status block that was kept open across re-render
    qselAll(box, "details.status-block[open]").forEach((d) => {
      const turns = (d.dataset.turns || "").split(",").map(Number).filter(Boolean);
      if (turns.length && sid) ensureTurnsLoaded(sid, turns, d);
    });

    renderLiveRegion();
    renderAskBanner();
    updateColosseumArt();
    // renderLiveRegion returns early when idle; a full chat rebuild must still follow the
    // bottom when the user is pinned there.
    scrollChatBottom();
    syncJumpBottom();
  }

  function liveToolRowHtml(t: any, idx: number) {
    const key = `live-${idx}`;
    const open = state.openKeys.has(key);
    const cmdName = `&${t.name}`;
    const cmdArg = t.argument || "";
    const cmdBody = t.body || "";
    const resBody = t.output ? String(t.output) : "";
    const rnl = resBody.indexOf("\n");
    const resHead = rnl >= 0 ? resBody.slice(0, rnl) : resBody;
    const resRest = rnl >= 0 ? resBody.slice(rnl + 1) : "";
    const st = !t.kind ? "run" : t.kind === "err" ? "err" : "ok";
    const isErr = st === "err";
    const preview = previewToolSummaryArg(cmdName, cmdArg, cmdBody);
    const meta = formatToolSummaryBadge(
      cmdName,
      cmdArg,
      cmdBody,
      resHead,
      resRest,
      isErr,
      preview,
      st === "run"
    );
    const head = `<span class="step-dot ${st}"></span><span class="act-cmd-verb">&amp;${esc(t.name)}</span>${preview.arg ? `<span class="act-cmd-arg" title="${esc(preview.title)}">${esc(preview.arg)}</span>` : ""}${meta}`;
    const inner = renderToolCardBody({
      cmdName,
      cmdArg,
      cmdBody,
      resHead,
      resRest,
      resBody,
      isErr,
      diffBody: "",
      isLive: st === "run",
    });
    return `
      <details class="act-cmd live" data-key="${key}"${open ? " open" : ""}>
        <summary class="act-cmd-head" title="Click to inspect tool call &amp; output">${head}<span class="chev" aria-hidden="true"></span></summary>
        <div class="act-cmd-body">${inner}</div>
      </details>`;
  }

  function liveToolsSignature() {
    return state.liveTools
      .map((t, i) => `${i}|${t.name}|${t.argument}|${t.kind}|${(t.output || "").length}|${state.openKeys.has(`live-${i}`) ? 1 : 0}`)
      .join(";");
  }

  function ensureLiveRegionShell(el: any) {
    if (qsel(el, "[data-live-rail]")) return;
    // Chronological order matching TUI & committed chat:
    // 1. Live thinking (stays ABOVE streamed text!)
    // 2. Streamed &say text
    // 3. Live work-rail (status, tools, active subagents)
    el.innerHTML = `
      <div class="work-rail live live-think-rail" data-live-think-rail hidden>
        <div class="think think-live" data-live-think-box>
          <button type="button" class="think-head" data-live-think>
            <span class="spinner accent" data-live-think-spin aria-hidden="true"></span>
            <span class="step-dot ok" data-live-think-dot aria-hidden="true" hidden></span>
            <span class="think-title" data-live-think-title>Reasoning</span>
            <span class="think-meta" data-live-think-meta></span>
            <span class="think-mode-hint" data-live-think-hint></span>
            <span class="chev" aria-hidden="true"></span>
          </button>
          <div class="think-window" data-live-think-win></div>
        </div>
      </div>
      <article class="msg-agent streaming" data-live-say hidden>
        <div class="msg-agent-inner"><div class="msg-body" data-live-say-body></div></div>
      </article>
      <div class="work-rail live" data-live-rail hidden>
        <div class="live-step" data-live-step-wrap>
          <button type="button" class="live-step-toggle" data-live-step>
            <span class="spinner accent" aria-hidden="true"></span>
            <span class="sb-label shimmer" data-live-label></span>
            <span class="sb-meta live-step-meta"></span>
            <span class="chev" aria-hidden="true" data-live-chev></span>
          </button>
          <div class="live-step-body" data-live-body hidden>
            <div class="live-tools" data-live-tools hidden></div>
          </div>
        </div>
      </div>
      <div class="live-subagents" data-live-subagents hidden></div>`;
    const tWinInit = qsel(el, "[data-live-think-win]");
    if (tWinInit) {
      tWinInit.dataset.stick = "1";
      tWinInit.addEventListener("scroll", () => {
        if (!state.liveThinkOpen) return;
        const gap = tWinInit.scrollHeight - tWinInit.scrollTop - tWinInit.clientHeight;
        tWinInit.dataset.stick = gap <= 24 ? "1" : "0";
      });
    }
  }

  function fmtSubElapsed(ms: number) {
    if (!ms || ms < 100) return "";
    if (ms < 1000) return `${ms}ms`;
    const s = ms / 1000;
    if (s < 60) return `${s.toFixed(1)}s`;
    return `${Math.floor(s / 60)}m ${Math.floor(s % 60)}s`;
  }

  function subagentCardHtml(s: any, opts: SubagentCardOptions = {}) {
    const compact = !!opts.compact;
    const key = `sub:${compact ? "live:" : "insp:"}${s.name}:${s.review_round || 0}`;
    const isOpen = state.openKeys.has(key);
    const isWork = s.state === "working";
    const isAborted = s.state === "aborted";
    const isIdle = s.state === "idle";
    const stateCls = isWork ? "working" : isAborted ? "aborted" : isIdle ? "idle" : "freed";
    const statusDot = isWork
      ? `<span class="spinner accent" aria-hidden="true"></span>`
      : `<span class="sub-dot ${stateCls}" aria-hidden="true"></span>`;
    const metaBits: string[] = [];
    if (s.model) metaBits.push(s.model);
    if (s.turns) metaBits.push(`${s.turns} turn${s.turns === 1 ? "" : "s"}`);
    if (s.total_tokens) metaBits.push(`${Number(s.total_tokens).toLocaleString()} tok`);
    const elStr = fmtSubElapsed(s.elapsed_ms);
    if (elStr) metaBits.push(elStr);
    const trace = Array.isArray(s.trace) ? s.trace : [];
    const files = Array.isArray(s.changed_files) ? s.changed_files : [];
    const lastTrace = trace.length ? trace[trace.length - 1] : "";
    const hasDetails = !!(s.brief || trace.length || files.length || s.report_body || s.owns);
    return `
      <div class="sub-card ${stateCls}${compact ? " compact" : ""}">
        <div class="sub-card-hdr">
          <button type="button" class="sub-card-toggle" data-sub-toggle="${esc(key)}" ${hasDetails ? "" : "disabled"}>
            <span class="sub-card-pills">
              ${statusDot}
              <strong class="sub-name">${esc(s.name)}</strong>
              ${s.role ? `<span class="sub-pill role">${esc(s.role)}</span>` : ""}
              ${s.review_round > 0 ? `<span class="sub-pill round">R${s.review_round}</span>` : ""}
              <span class="sub-pill state ${stateCls}">${esc(s.state || "idle")}</span>
              ${s.verdict ? `<span class="sub-pill verdict">${esc(s.verdict)}</span>` : ""}
            </span>
            ${hasDetails ? `<span class="chev ${isOpen ? "open" : ""}" aria-hidden="true"></span>` : ""}
          </button>
          <div class="sub-card-actions">
            <button type="button" class="chip-btn sub-act-btn" data-sub-open="${esc(s.name)}" data-sub-round="${s.review_round || 0}" title="Open subagent chat (read-only)">Open</button>
            ${compact ? `<button type="button" class="chip-btn sub-act-btn" data-sub-inspect="1" title="Open Agents panel">Agents</button>` : ""}
            ${isWork ? `<button type="button" class="chip-btn sub-stop-btn" data-sub-stop="${esc(s.name)}" title="Stop subagent">Stop</button>` : ""}
          </div>
        </div>
        ${metaBits.length ? `<div class="sub-meta">${esc(metaBits.join(" · "))}</div>` : ""}
        ${s.live_status ? `<div class="sub-live-line${isWork ? " active" : ""}">${esc(s.live_status)}</div>` : ""}
        ${!isOpen && lastTrace && lastTrace !== s.live_status ? `<div class="sub-trace-peek">${esc(lastTrace)}</div>` : ""}
        ${
          isOpen && hasDetails
            ? `<div class="sub-details">
                ${s.owns ? `<div class="sub-det-row"><span class="muted-text">Owns:</span> <code>${esc(s.owns)}</code></div>` : ""}
                ${s.brief ? `<div class="sub-det-sec"><div class="sub-det-lbl">Brief</div><pre class="sub-det-pre">${esc(s.brief)}</pre></div>` : ""}
                ${
                  trace.length
                    ? `<div class="sub-det-sec"><div class="sub-det-lbl">Activity (${trace.length})</div><div class="sub-trace-list">${trace
                        .map((t: any) => `<div class="sub-trace-item">${esc(t)}</div>`)
                        .join("")}</div></div>`
                    : ""
                }
                ${
                  files.length
                    ? `<div class="sub-det-sec"><div class="sub-det-lbl">Changed Files</div><div class="sub-files">${files
                        .map((f: any) => `<code>${esc(f)}</code>`)
                        .join(" ")}</div></div>`
                    : ""
                }
                ${
                  s.report_body
                    ? `<div class="sub-det-sec"><div class="sub-det-lbl">Report${s.report_status ? ` (${esc(s.report_status)})` : ""}</div><pre class="sub-det-pre">${esc(s.report_body)}</pre></div>`
                    : ""
                }
              </div>`
            : ""
        }
      </div>`;
  }

  function openAgentsInspector() {
    const insp = $("inspector");
    if (insp) {
      insp.classList.remove("collapsed");
      insp.classList.add("open");
    }
    qsa(".insp-tab").forEach((b) => {
      b.classList.toggle("active", b.dataset.tab === "agents");
    });
    qsa(".insp-pane").forEach((p) => {
      p.classList.toggle("active", p.id === "insp-agents");
    });
  }

  async function stopSubagentByName(name: string) {
    if (!name) return;
    try {
      const res = await api(`/api/subagents/${encodeURIComponent(name)}/stop`, { method: "POST" });
      if (state.activeSession && Array.isArray(res.subagents)) {
        state.activeSession.subagents = res.subagents;
      }
      renderInspector();
      if (state.viewingSubagent && state.viewingSubagent.name === name) {
        await refreshSubagentChat();
      } else {
        renderLiveRegion();
      }
      renderSessionsList();
      toast(res.message || `Stopped subagent ${name}`);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  function syncSubagentViewChrome() {
    const vs = state.viewingSubagent;
    const backBtn = $("btn-subagent-back");
    const roBadge = $("topbar-ro-badge");
    const roBar = $("subagent-ro-bar");
    const roText = $("subagent-ro-text");
    const roStop = $("btn-subagent-ro-stop");
    const form = $("composer-form");
    const compactBtn = $("btn-compact");
    const queueBar = $("queue-bar");
    const statusStrip = $("status-strip");
    const slashMenu = $("slash-menu");
    const mentionMenu = $("mention-menu");
    const attBox = $("composer-attachments");

    if (vs && vs.data) {
      const sub = vs.data.subagent || {};
      const rtag = sub.review_round > 0 ? ` R${sub.review_round}` : "";
      const roleTag = sub.role ? ` · ${sub.role}${rtag}` : rtag;
      if (backBtn) backBtn.hidden = false;
      if (roBadge) roBadge.hidden = false;
      if (compactBtn) compactBtn.hidden = true;
      $("topbar-title").textContent = `${sub.name || vs.name}${roleTag}`;
      $("topbar-title").title = `Subagent ${sub.name || vs.name}${roleTag} (read-only)`;
      if (form) form.hidden = true;
      if (queueBar) queueBar.hidden = true;
      if (statusStrip) statusStrip.hidden = true;
      if (slashMenu) slashMenu.hidden = true;
      if (mentionMenu) mentionMenu.hidden = true;
      if (attBox) attBox.hidden = true;
      if (roBar) roBar.hidden = false;
      if (roText) {
        roText.textContent = `Viewing subagent ${sub.name || vs.name} (read-only) — direct messaging is disabled`;
      }
      if (roStop) roStop.hidden = sub.state !== "working";
    } else {
      if (backBtn) backBtn.hidden = true;
      if (roBadge) roBadge.hidden = true;
      if (compactBtn) compactBtn.hidden = false;
      if (form) form.hidden = false;
      if (roBar) roBar.hidden = true;
      if (state.activeSession) {
        $("topbar-title").textContent = state.activeSession.title || `Session #${state.activeSession.id}`;
        $("topbar-title").title = state.activeSession.title || `Session #${state.activeSession.id}`;
      }
      updateQueueUI(state.queueLen, state.queuedText);
      updateBusyUI(!!(state.status && state.status.busy), (state.status && state.status.live_status) || "");
    }
  }

  function renderSubagentChatView() {
    const vs = state.viewingSubagent;
    if (!vs || !vs.data) return;
    const data = vs.data;
    const sub = data.subagent || {};
    const sid = data.session_id || (state.activeSession && state.activeSession.id) || 0;
    const events: any[] = Array.isArray(data.events) ? data.events : [];
    const hero = $("welcome-hero");
    const box = $("chat-messages");
    const isWorking = sub.state === "working";
    hero.hidden = true;
    syncSubagentViewChrome();

    const stCls = sub.state === "working" ? "working" : sub.state === "aborted" ? "aborted" : sub.state === "idle" ? "idle" : "freed";
    const metaBits: string[] = [];
    if (sub.role) metaBits.push(`role: ${sub.role}`);
    if (sub.review_round > 0) metaBits.push(`round ${sub.review_round}`);
    if (sub.model) metaBits.push(sub.model);
    if (sub.turns) metaBits.push(`${sub.turns} turn${sub.turns === 1 ? "" : "s"}`);
    if (sub.total_tokens) metaBits.push(`${Number(sub.total_tokens).toLocaleString()} tok`);
    const elStr = fmtSubElapsed(sub.elapsed_ms);
    if (elStr) metaBits.push(elStr);
    if (sub.verdict) metaBits.push(`verdict: ${sub.verdict}`);
    const extraRows: string[] = [];
    if (sub.owns) extraRows.push(`<div class="sub-chat-meta-row"><span>Owns:</span> <code>${esc(sub.owns)}</code></div>`);
    if (sub.report_path) extraRows.push(`<div class="sub-chat-meta-row"><span>Report:</span> <code>${esc(sub.report_path)}</code></div>`);
    if (!data.from_transcript) {
      extraRows.push(`<div class="sub-chat-meta-row muted-text">Legacy session record — showing archived brief, trace, and report.</div>`);
    }
    const metaCard = `
      <div class="sub-chat-meta-card ${stCls}">
        <div class="sub-chat-meta-top">
          ${isWorking ? `<span class="spinner accent" aria-hidden="true"></span>` : `<span class="sub-dot ${stCls}" aria-hidden="true"></span>`}
          <strong>${esc(sub.name || vs.name)}</strong>
          <span class="sub-pill state ${stCls}">${esc(sub.state || "freed")}</span>
          ${sub.verdict ? `<span class="sub-pill verdict">${esc(sub.verdict)}</span>` : ""}
        </div>
        ${metaBits.length ? `<div class="sub-meta">${esc(metaBits.join(" · "))}</div>` : ""}
        ${extraRows.join("")}
      </div>`;

    const entries = projectChat(events);
    state.statusEntries = new Map();
    const blocks: any[] = [{ type: "html", html: metaCard }];
    let curSeg: any = null;
    const flushSeg = () => {
      if (curSeg && curSeg.items.length) {
        blocks.push({ type: "rail", seg: curSeg });
      }
      curSeg = null;
    };
    const pushRailItem = (key: any, item: any) => {
      if (!curSeg) curSeg = { firstKey: key, items: [] };
      curSeg.items.push(item);
    };

    for (const entry of entries) {
      if (entry.type === "status") {
        entry.key = `sub-${entry.key}`;
        state.statusEntries.set(entry.key, entry);
        pushRailItem(entry.key, { kind: "status", entry });
        continue;
      }
      const e = entry.event;
      if (e.kind === "reasoning" || e.kind === "memo") {
        const allowReasoning = !state.status || state.status.show_reasoning !== false;
        if (allowReasoning && e.body && e.body.trim()) {
          pushRailItem(`sth-${e.id}`, { kind: "thought", html: renderThoughtRow({ ...e, id: `sub-${e.id}` }) });
        }
        continue;
      }
      flushSeg();
      if (e.kind === "user") {
        const lbl = e.turn === 0 ? "Brief" : `Parent · step ${e.turn}`;
        blocks.push({
          type: "html",
          html: `
          <article class="msg-user sub-parent-msg" data-raw="${esc(e.body)}">
            <div class="sub-msg-label">${esc(lbl)}</div>
            <div class="msg-body">${renderMarkdown(e.body)}</div>
            <div class="msg-hover-bar">
              <button type="button" class="tiny-copy-btn" data-copy-msg title="Copy message" aria-label="Copy message">${ICON_COPY}</button>
            </div>
          </article>`,
        });
      } else if (e.kind === "say") {
        if (e.body && e.body.trim()) {
          blocks.push({
            type: "html",
            html: `
            <article class="msg-agent" data-raw="${esc(e.body)}">
              <div class="msg-agent-inner">
                <div class="msg-body">${renderMarkdown(e.body)}</div>
                <div class="msg-foot-row">
                  <span class="msg-foot">${e.turn ? `Step ${e.turn}` : "Report"}</span>
                  <div class="msg-foot-actions">
                    <button type="button" class="tiny-copy-btn" data-copy-msg title="Copy report" aria-label="Copy report">${ICON_COPY}</button>
                  </div>
                </div>
              </div>
            </article>`,
          });
        }
      }
    }
    flushSeg();

    box.innerHTML = blocks
      .map((blk, i) => {
        if (blk.type === "html") return blk.html;
        return renderWorkSegment(`sub-${sid}`, blk.seg, isWorking && i === blocks.length - 1);
      })
      .join("");

    // Render live subagent streaming status / thinking inside #live-region when working.
    const liveEl = $("live-region");
    if (isWorking && (data.live_status || data.live_reasoning || data.live_tool)) {
      liveEl.hidden = false;
      const parts: string[] = [];
      const allowReasoning = !state.status || state.status.show_reasoning !== false;
      const hasTool = !!(data.live_tool && data.live_tool.name);
      const showLiveThink = allowReasoning && !!data.live_reasoning;
      const thinkOnly = !!(
        showLiveThink &&
        !hasTool &&
        (!data.live_status || /^Thinking/i.test(data.live_status))
      );
      if (showLiveThink) {
        parts.push(`
          <div class="work-rail live live-think-rail">
            <div class="think think-live open${thinkOnly ? "" : " done"}">
              <div class="think-head">
                ${
                  thinkOnly
                    ? `<span class="spinner accent" aria-hidden="true"></span>`
                    : `<span class="step-dot ok" aria-hidden="true"></span>`
                }
                <span class="think-title${thinkOnly ? " shimmer" : ""}">Reasoning</span>
                <span class="think-meta">${fmtChars(String(data.live_reasoning).length)} chars</span>
              </div>
              <div class="think-window">${esc(data.live_reasoning)}</div>
            </div>
          </div>`);
      }
      if (!thinkOnly) {
        const stTxt = hasTool
          ? `&${data.live_tool.name}${data.live_tool.argument ? " " + data.live_tool.argument : ""}`
          : data.live_status || "Working...";
        parts.push(`
          <div class="work-rail live">
            <div class="live-step">
              <div class="live-step-toggle">
                <span class="spinner accent" aria-hidden="true"></span>
                <span class="sb-label shimmer">${esc(stTxt)}</span>
              </div>
            </div>
          </div>`);
      }
      liveEl.innerHTML = parts.join("");
    } else {
      liveEl.hidden = true;
      liveEl.innerHTML = "";
    }
    $("ask-banner").hidden = true;
    scrollChatBottom();
    syncJumpBottom();
  }

  let subagentChatSeq = 0;

  async function refreshSubagentChat() {
    const vs = state.viewingSubagent;
    if (!vs) return;
    const seq = ++subagentChatSeq;
    try {
      const q = vs.round > 0 ? `?round=${vs.round}` : "";
      const data = await api(`/api/subagents/${encodeURIComponent(vs.name)}/chat${q}`);
      if (seq !== subagentChatSeq || !state.viewingSubagent || state.viewingSubagent.name !== vs.name) return;
      state.viewingSubagent.data = data;
      renderSubagentChatView();
    } catch (_: any) {}
  }

  function scheduleSubagentChatRefresh() {
    if (!state.viewingSubagent) return;
    if (state.subagentChatTimer) return;
    state.subagentChatTimer = setTimeout(() => {
      state.subagentChatTimer = null;
      refreshSubagentChat();
    }, 300);
  }

  async function openSubagentChat(name: string, round = 0) {
    if (!name) return;
    const seq = ++subagentChatSeq;
    try {
      const q = round > 0 ? `?round=${round}` : "";
      const data = await api(`/api/subagents/${encodeURIComponent(name)}/chat${q}`);
      if (seq !== subagentChatSeq) return;
      state.viewingSubagent = {
        name,
        round: Number(round) || (data.subagent && data.subagent.review_round) || 0,
        sessionId: data.session_id || (state.activeSession && state.activeSession.id) || 0,
        data,
      };
      state.stick = true;
      switchViewNow("chat");
      renderSessionsList();
      renderSubagentChatView();
      scrollChatBottom(true);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  function closeSubagentChat(rerender = true) {
    subagentChatSeq++;
    if (state.subagentChatTimer) {
      clearTimeout(state.subagentChatTimer);
      state.subagentChatTimer = null;
    }
    state.viewingSubagent = null;
    const liveEl = $("live-region");
    if (liveEl) {
      liveEl.innerHTML = "";
      liveEl.dataset.toolsSig = "";
      liveEl.dataset.sayLen = "";
      liveEl.dataset.subsSig = "";
    }
    syncSubagentViewChrome();
    if (rerender) {
      renderSessionsList();
      renderChat();
      scrollChatBottom(true);
    }
  }

  function renderLiveRegion() {
    if (state.viewingSubagent) {
      return;
    }
    const el = $("live-region");
    const busy = !!(state.status && state.status.busy);
    const allowReasoning = !state.status || state.status.show_reasoning !== false;
    const allSubs: any[] = (state.activeSession && state.activeSession.subagents) || [];
    const activeSubs: any[] = allSubs.filter((s: any) => s.state === "working" || (busy && s.state === "idle"));
    if (!busy && !state.streamSay && !(allowReasoning && state.streamReasoning) && !state.liveTools.length && !activeSubs.length) {
      el.hidden = true;
      el.innerHTML = "";
      el.dataset.toolsSig = "";
      el.dataset.sayLen = "";
      el.dataset.subsSig = "";
      syncJumpBottom();
      return;
    }
    el.hidden = false;
    ensureLiveRegionShell(el);

    const actCount = state.liveTools.length;
    const hasThink = allowReasoning && !!state.streamReasoning;
    const liveStatus = (state.status && state.status.live_status) || "";
    const thinkDone = !!(
      state.streamSay ||
      actCount > 0 ||
      !busy ||
      (liveStatus && !/^Thinking/i.test(liveStatus))
    );
    const lbl = liveStatus || (hasThink ? "Thinking" : "Working");
    const dots = /(\.\.\.|…)$/.test(lbl) ? "" : "...";
    const fullLabel = lbl + dots;
    const metaLabel =
      actCount > 0
        ? `${actCount} action${actCount === 1 ? "" : "s"}`
        : "";
    const canExpand = actCount > 0;
    const showThinkingOnly =
      hasThink &&
      !state.streamSay &&
      actCount === 0 &&
      (!liveStatus || /^Thinking/i.test(liveStatus));
    const showRail = (busy && !showThinkingOnly) || canExpand;

    // 1. Live thinking always stays ABOVE streamed text (matches TUI & committed chat).
    const thinkRail = qsel(el, "[data-live-think-rail]");
    if (thinkRail) {
      thinkRail.hidden = !hasThink;
      if (hasThink) {
        const thinkBox = qsel(el, "[data-live-think-box]");
        const tSpin = qsel(el, "[data-live-think-spin]");
        const tDot = qsel(el, "[data-live-think-dot]");
        const tTitle = qsel(el, "[data-live-think-title]");
        const tMeta = qsel(el, "[data-live-think-meta]");
        const tHint = qsel(el, "[data-live-think-hint]");
        const tWin = qsel(el, "[data-live-think-win]");
        const wasOpen = thinkBox.classList.contains("open");
        thinkBox.classList.toggle("open", state.liveThinkOpen);
        thinkBox.classList.toggle("done", thinkDone);
        if (tSpin) tSpin.hidden = thinkDone;
        if (tDot) tDot.hidden = !thinkDone;
        if (tTitle) {
          tTitle.textContent = "Reasoning";
          tTitle.classList.toggle("shimmer", !thinkDone);
        }
        const metaStr = `${fmtChars(state.streamReasoning.length)} chars`;
        const hintStr = state.liveThinkOpen ? "fold" : "expand";
        if (tMeta.textContent !== metaStr) tMeta.textContent = metaStr;
        if (tHint.textContent !== hintStr) tHint.textContent = hintStr;
        const justOpened = !wasOpen && state.liveThinkOpen;
        const atBottom = tWin.scrollHeight - tWin.scrollTop - tWin.clientHeight <= 24;
        const shouldStick =
          !state.liveThinkOpen || justOpened || (tWin.dataset.stick !== "0" && atBottom);
        const thinkChanged = tWin.textContent !== state.streamReasoning;
        if (thinkChanged) tWin.textContent = state.streamReasoning;
        if (justOpened || !state.liveThinkOpen) tWin.dataset.stick = "1";
        if ((thinkChanged && shouldStick) || justOpened || (!state.liveThinkOpen && wasOpen)) {
          tWin.scrollTop = tWin.scrollHeight;
        }
      }
    }

    // Update persistent live rail in place so .spinner and .shimmer animations NEVER reset/twitch.
    const rail = qsel(el, "[data-live-rail]");
    rail.hidden = !showRail;
    if (showRail) {
      const wrap = qsel(el, "[data-live-step-wrap]");
      const toggle = qsel(el, "[data-live-step]");
      const labelEl = qsel(el, "[data-live-label]");
      const metaEl = qsel(el, ".live-step-meta");
      const chevEl = qsel(el, "[data-live-chev]");
      const bodyEl = qsel(el, "[data-live-body]");

      wrap.classList.toggle("open", state.liveStepOpen && canExpand);
      toggle.disabled = !canExpand;
      if (labelEl.textContent !== fullLabel) labelEl.textContent = fullLabel;
      if (labelEl.title !== fullLabel) labelEl.title = fullLabel;
      if (metaEl.textContent !== metaLabel) metaEl.textContent = metaLabel;
      chevEl.hidden = !canExpand;

      const showBody = state.liveStepOpen && canExpand;
      bodyEl.hidden = !showBody;
      if (showBody) {
        const toolsEl = qsel(el, "[data-live-tools]");
        toolsEl.hidden = actCount === 0;
        const toolsSig = liveToolsSignature();
        if (el.dataset.toolsSig !== toolsSig) {
          el.dataset.toolsSig = toolsSig;
          toolsEl.innerHTML = actCount ? state.liveTools.map(liveToolRowHtml).join("") : "";
        }
      }
    }

    const subBox = qsel(el, "[data-live-subagents]");
    if (subBox) {
      subBox.hidden = activeSubs.length === 0;
      const subsSig = activeSubs
        .map(
          (s: any) =>
            `${s.name}|${s.state}|${s.turns}|${s.total_tokens}|${s.live_status || ""}|${(s.trace && s.trace.length) || 0}|${s.verdict || ""}|${state.openKeys.has(`sub:live:${s.name}:${s.review_round || 0}`) ? 1 : 0}`
        )
        .join(";");
      if (el.dataset.subsSig !== subsSig) {
        el.dataset.subsSig = subsSig;
        subBox.innerHTML = activeSubs.length
          ? `<div class="live-subagents-hdr"><span>Subagents (${activeSubs.filter((x: any) => x.state === "working").length} working / ${activeSubs.length})</span></div>${activeSubs
              .map((s: any) => subagentCardHtml(s, { compact: true }))
              .join("")}`
          : "";
      }
    }

    const sayBox = qsel(el, "[data-live-say]");
    sayBox.hidden = !state.streamSay;
    if (state.streamSay) {
      const saySig = `${state.streamSay.length}:${state.streamSay.slice(-16)}`;
      if (el.dataset.sayLen !== saySig) {
        el.dataset.sayLen = saySig;
        qsel(el, "[data-live-say-body]").innerHTML = renderMarkdown(state.streamSay);
      }
    } else {
      el.dataset.sayLen = "";
    }

    scrollChatBottom();
    syncJumpBottom();
  }

  function renderAskBanner() {
    const banner = $("ask-banner");
    if (state.draftSession || !state.activeSession) {
      banner.hidden = true;
      return;
    }
    const ask = (state.activeSession && state.activeSession.pending_ask) || (state.status && state.status.pending_ask);
    if (!ask || !ask.question) {
      banner.hidden = true;
      return;
    }
    banner.hidden = false;
    const isMulti = /\s\[multi\]\s*$/i.test(ask.question) || /\smulti\s*$/i.test(ask.question);
    const cleanQ = ask.question.replace(/\s+\[?multi\]?\s*$/i, "");
    const opts = (ask.body || "")
      .split("\n")
      .map((l: string) => l.trim())
      .filter(Boolean);
    const selected = new Set<string>();
    banner.innerHTML = `
      <div class="ask-hdr-row">
        <strong>Agent Question:</strong> ${esc(cleanQ)}
        ${isMulti ? `<span class="muted-text"> (select one or more)</span>` : ""}
      </div>
      <div class="ask-options">
        ${opts
          .map((line: string) => {
            const [lbl, desc] = line.split("|").map((x: string) => x.trim());
            return `<button type="button" class="ask-opt-btn" data-ans="${esc(lbl)}">${isMulti ? `<span class="ask-chk" aria-hidden="true">○</span> ` : ""}<strong>${esc(lbl)}</strong>${desc ? ` <span class="muted-text">— ${esc(desc)}</span>` : ""}</button>`;
          })
          .join("")}
      </div>
      <div class="ask-foot-row">
        <span class="muted-text">You can also reply with custom text in the composer below.</span>
        ${isMulti ? `<button type="button" class="btn-primary ask-submit-multi" disabled>Submit selection</button>` : ""}
      </div>`;

    let askInFlight = false;
    const submitAnswer = async (ans: any) => {
      if (askInFlight || !state.activeSession) return;
      askInFlight = true;
      qselAll(banner, ".ask-opt-btn, .ask-submit-multi").forEach((el) => (el.disabled = true));
      try {
        await api(`/api/sessions/${state.activeSession.id}/ask`, {
          method: "POST",
          body: { answer: ans },
        });
        banner.hidden = true;
        updateBusyUI(true, "Resuming after answer...");
      } catch (e: any) {
        askInFlight = false;
        qselAll(banner, ".ask-opt-btn, .ask-submit-multi").forEach((el) => (el.disabled = false));
        toast(e.message, "err");
      }
    };

    const submitMultiBtn = qsel(banner, ".ask-submit-multi");
    qselAll(banner, ".ask-opt-btn").forEach((b) => {
      b.addEventListener("click", () => {
        const val = b.dataset.ans;
        if (!isMulti) {
          submitAnswer(val);
          return;
        }
        if (selected.has(val)) {
          selected.delete(val);
          b.classList.remove("selected");
          const chk = qsel(b, ".ask-chk");
          if (chk) chk.textContent = "○";
        } else {
          selected.add(val);
          b.classList.add("selected");
          const chk = qsel(b, ".ask-chk");
          if (chk) chk.textContent = "✓";
        }
        if (submitMultiBtn) submitMultiBtn.disabled = selected.size === 0;
      });
    });
    if (submitMultiBtn) {
      submitMultiBtn.addEventListener("click", () => {
        if (selected.size > 0) submitAnswer(Array.from(selected).join(", "));
      });
    }
  }

