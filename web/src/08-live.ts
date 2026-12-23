  function renderChat() {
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
      if (e.kind === "reasoning" || e.kind === "thoughts") {
        if (e.body && e.body.trim()) {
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
  }

  function liveToolRowHtml(t: any, idx: number) {
    const key = `live-${idx}`;
    const open = state.openKeys.has(key);
    const out = t.output ? String(t.output).replace(/^[^\n]*\n?/, "") : "";
    const lines = countLines(out);
    const st = !t.kind ? "run" : t.kind === "err" ? "err" : "ok";
    const meta =
      st === "run"
        ? `<span class="step-meta running">running</span>`
        : st === "err"
        ? `<span class="step-meta err">error</span>`
        : lines
        ? `<span class="step-meta">${lines} line${lines === 1 ? "" : "s"}</span>`
        : "";
    const head = `<span class="step-dot ${st}"></span><span class="act-cmd-verb">&amp;${esc(t.name)}</span>${t.argument ? `<span class="act-cmd-arg" title="${esc(t.argument)}">${esc(t.argument)}</span>` : ""}${meta}`;
    const rawLiveCall = `&${t.name}${t.argument ? " " + t.argument : ""}${t.body ? "\n" + t.body : ""}`;
    const rawLiveBox = `
      <div class="act-call-box" data-raw-call="${esc(rawLiveCall)}">
        <div class="act-call-hdr">
          <span>Tool call</span>
          <button type="button" class="tiny-copy-btn" data-copy-call title="Copy literal tool call" aria-label="Copy literal tool call">${ICON_COPY}</button>
        </div>
        <pre class="act-code cmd-in">${esc(rawLiveCall.slice(0, 8000))}</pre>
      </div>`;
    const isAuxReader = t.name === "fetch" || t.name === "digest";
    const filePathArg = ((t.argument || "").split(/\s+/)[0] || "").replace(/^["']|["']$/g, "");
    let formattedBodyHtml = "";
    if (t.body && t.body.trim()) {
      if (t.name === "edit") {
        formattedBodyHtml = renderEditBody(t.body, filePathArg);
      } else if (t.name === "lua") {
        formattedBodyHtml = renderCodeViewer(t.body.slice(0, 12000), "lua", { numbered: true });
      } else if (t.name === "write" || t.name === "append") {
        formattedBodyHtml = renderCodeViewer(t.body.slice(0, 12000), filePathArg, { numbered: true });
      } else if (t.name === "patch") {
        formattedBodyHtml = `<div class="act-diff">${renderDiffLines(t.body.slice(0, 12000), filePathArg)}</div>`;
      }
    }
    const bodyNote =
      isAuxReader && t.body && t.body.trim()
        ? `<div class="act-sublabel">${t.name === "fetch" ? "Extract prompt → auxiliary reader LLM" : "Digest question → auxiliary reader LLM"}</div><div class="act-query">${esc(t.body.trim().slice(0, 1000))}</div>`
        : "";
    const outHtml = out
      ? t.name === "read" && st !== "err"
        ? renderReadOutput(out.slice(0, 12000), filePathArg)
        : isAuxReader && st !== "err"
        ? `<div class="act-md msg-body">${renderMarkdown(out.slice(0, 12000))}</div>`
        : `<pre class="act-code${st === "err" ? " is-err" : ""}">${esc(out.slice(0, 12000))}</pre>`
      : "";
    return `
      <details class="act-cmd live" data-key="${key}"${open ? " open" : ""}>
        <summary class="act-cmd-head" title="Click to inspect tool call">${head}<span class="chev" aria-hidden="true"></span></summary>
        <div class="act-cmd-body">${formattedBodyHtml ? "" : rawLiveBox}${formattedBodyHtml}${bodyNote}${outHtml}</div>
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
            <span class="think-title" data-live-think-title>Thinking</span>
            <span class="think-meta" data-live-think-meta></span>
            <span class="think-mode-hint" data-live-think-hint></span>
            <span class="chev" aria-hidden="true"></span>
          </button>
          <div class="think-window" data-live-think-win></div>
        </div>
      </div>
      <article class="msg-agent streaming" data-live-say hidden>
        <span class="agent-dot live" aria-hidden="true">●</span>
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
        <div class="live-subagents" data-live-subagents hidden></div>
      </div>`;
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
            ${statusDot}
            <strong class="sub-name">${esc(s.name)}</strong>
            ${s.role ? `<span class="sub-pill role">${esc(s.role)}</span>` : ""}
            ${s.review_round > 0 ? `<span class="sub-pill round">R${s.review_round}</span>` : ""}
            <span class="sub-pill state ${stateCls}">${esc(s.state || "idle")}</span>
            ${s.verdict ? `<span class="sub-pill verdict">${esc(s.verdict)}</span>` : ""}
            ${hasDetails ? `<span class="chev ${isOpen ? "open" : ""}" aria-hidden="true"></span>` : ""}
          </button>
          <div class="sub-card-actions">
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
      renderLiveRegion();
      toast(res.message || `Stopped subagent ${name}`);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  function renderLiveRegion() {
    const el = $("live-region");
    const busy = !!(state.status && state.status.busy);
    const allSubs: any[] = (state.activeSession && state.activeSession.subagents) || [];
    const activeSubs: any[] = allSubs.filter((s: any) => s.state === "working" || (busy && s.state === "idle"));
    if (!busy && !state.streamSay && !state.streamReasoning && !state.liveTools.length && !activeSubs.length) {
      el.hidden = true;
      el.innerHTML = "";
      el.dataset.toolsSig = "";
      el.dataset.sayLen = "";
      el.dataset.subsSig = "";
      return;
    }
    el.hidden = false;
    ensureLiveRegionShell(el);

    const actCount = state.liveTools.length;
    const hasThink = !!state.streamReasoning;
    const thinkDone = !!(state.streamSay || actCount > 0 || !busy);
    const lbl = (state.status && state.status.live_status) || (hasThink ? "Thinking" : "Working");
    const dots = /(\.\.\.|…)$/.test(lbl) ? "" : "...";
    const fullLabel = lbl + dots;
    const metaLabel =
      actCount > 0
        ? `${actCount} action${actCount === 1 ? "" : "s"}`
        : "";
    const canExpand = actCount > 0;
    const showThinkingOnly = hasThink && !state.streamSay && actCount === 0 && !activeSubs.length && (!state.status || !state.status.live_status || /^Thinking/i.test(state.status.live_status));
    const showRail = (busy && !showThinkingOnly) || canExpand || activeSubs.length > 0;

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
        thinkBox.classList.toggle("open", state.liveThinkOpen);
        if (tSpin) tSpin.hidden = thinkDone;
        if (tDot) tDot.hidden = !thinkDone;
        if (tTitle) {
          tTitle.textContent = thinkDone ? "Thought" : "Thinking";
          tTitle.classList.toggle("shimmer", !thinkDone);
        }
        const metaStr = `${fmtChars(state.streamReasoning.length)} chars`;
        const hintStr = state.liveThinkOpen ? "fold" : "expand";
        if (tMeta.textContent !== metaStr) tMeta.textContent = metaStr;
        if (tHint.textContent !== hintStr) tHint.textContent = hintStr;
        const thinkChanged = tWin.textContent !== state.streamReasoning;
        if (thinkChanged) tWin.textContent = state.streamReasoning;
        if (thinkChanged || state.liveThinkOpen) tWin.scrollTop = tWin.scrollHeight;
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
  }

  function renderAskBanner() {
    const banner = $("ask-banner");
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

    const submitAnswer = async (ans: any) => {
      try {
        await api(`/api/sessions/${state.activeSession!.id}/ask`, {
          method: "POST",
          body: { answer: ans },
        });
        banner.hidden = true;
        updateBusyUI(true, "Resuming after answer...");
      } catch (e: any) {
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

