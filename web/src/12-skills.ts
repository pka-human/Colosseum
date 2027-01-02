  async function loadSkills() {
    const res = await api("/api/skills");
    state.skills = res.skills || [];
    state.skillsMeta = {
      skills_dir: res.skills_dir || "",
      workspace_skills_dir: res.workspace_skills_dir || "",
    };
    renderSkillsGrid();
  }

  function renderSkillsGrid() {
    const grid = $("skills-grid");
    if (!grid) return;
    renderPathRows("skills-paths", [
      { label: "Global", path: state.skillsMeta.skills_dir },
      { label: "Workspace", path: state.skillsMeta.workspace_skills_dir },
    ]);
    const list = state.skills || [];
    const cnt = $("skills-count");
    if (cnt) cnt.textContent = `${list.length} skill${list.length === 1 ? "" : "s"}`;
    if (!list.length) {
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">No skills found yet. Drop a <code>.md</code> or Claude <code>SKILL.md</code> file above, click <strong>Upload .md…</strong>, or create one with <strong>+ New Skill</strong>.</p></div>`;
      return;
    }
    grid.innerHTML = list
      .map((sk) => {
        const isDisk = sk.source === "global" || sk.source === "workspace";
        const srcBadge =
          sk.source === "global"
            ? `<span class="pack-kind custom">global</span>`
            : sk.source === "workspace"
            ? `<span class="pack-kind">workspace</span>`
            : sk.source === "addon"
            ? `<span class="pack-kind">addon · ${esc(sk.pack_name || "")}</span>`
            : sk.pack_name
            ? `<span class="pack-kind">built-in · ${esc(sk.pack_name)}</span>`
            : `<span class="pack-kind">built-in</span>`;
        const folderBadge = sk.is_folder ? `<span class="pack-kind">SKILL.md folder</span>` : "";
        const szBadge = sk.size_bytes ? `<span class="muted-text" style="font-size:11px;margin-left:auto">${esc(fmtBytes(sk.size_bytes))}</span>` : "";
        return `
        <div class="pack-card enabled skill-card">
          <div class="pack-card-hdr">
            <div class="pack-title-row" style="width:100%">
              <span class="pack-name">${esc(sk.name)}</span>
              ${srcBadge}
              ${folderBadge}
              ${szBadge}
            </div>
          </div>
          <p class="pack-desc">${esc(sk.description || "Markdown skill")}</p>
          <div class="cmd-chips">
            <button type="button" class="cmd-chip copy-skill-invoke" data-skill="${esc(sk.name)}" title="Click to copy &amp;skill ${esc(sk.name)}">&amp;skill ${esc(sk.name)}</button>
          </div>
          ${
            isDisk
              ? `<div class="pack-card-foot">
                  <span class="muted-text" style="font-size:11px;font-family:var(--font-mono);overflow:hidden;text-overflow:ellipsis;white-space:nowrap;min-width:0" title="${esc(sk.path || "")}">${esc(sk.path || "")}</span>
                  <div style="display:flex;gap:6px;flex-shrink:0">
                    <button type="button" class="chip-btn edit-skill-btn" data-skill="${esc(sk.name)}" data-scope="${esc(sk.source)}" style="white-space:nowrap">Edit</button>
                    <button type="button" class="chip-btn del-skill-btn" data-skill="${esc(sk.name)}" data-scope="${esc(sk.source)}" style="color:var(--removed);white-space:nowrap">Delete</button>
                  </div>
                </div>`
              : `<div class="pack-card-foot">
                  <span class="muted-text" style="font-size:11px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;min-width:0">${sk.source === "addon" ? `Bundled in pack '${esc(sk.pack_name || "")}' · read-only` : "Built-in skill · read-only"}</span>
                  <div style="display:flex;gap:6px;flex-shrink:0">
                    <button type="button" class="chip-btn view-skill-btn" data-skill="${esc(sk.name)}" data-scope="${esc(sk.source)}" style="white-space:nowrap">View</button>
                  </div>
                </div>`
          }
        </div>`;
      })
      .join("");

    qselAll(grid, ".copy-skill-invoke").forEach((b) => {
      b.addEventListener("click", async () => {
        const ok = await copyText(`&skill ${b.dataset.skill}`);
        toast(ok ? `Copied "&skill ${b.dataset.skill}"` : "Failed to copy", ok ? "ok" : "err");
      });
    });
    qselAll(grid, ".edit-skill-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const name = b.dataset.skill;
        const scope = b.dataset.scope || "global";
        try {
          const src = await api(`/api/skills/${encodeURIComponent(name)}/source?scope=${encodeURIComponent(scope)}`);
          openSkillEditorModal({
            title: `Edit ${scope === "workspace" ? "Workspace" : "Global"} Skill: ${name}`,
            filename: `${name}.md`,
            scope: src.source || scope,
            content: src.content || "",
            readonly: !!src.readonly,
          });
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
    qselAll(grid, ".view-skill-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const name = b.dataset.skill;
        const scope = b.dataset.scope || "builtin";
        try {
          const src = await api(`/api/skills/${encodeURIComponent(name)}/source?scope=${encodeURIComponent(scope)}`);
          openSkillEditorModal({
            title: `${scope === "addon" ? "Addon" : "Built-in"} Skill: ${name}`,
            filename: `${name}.md`,
            scope: src.source || scope,
            content: src.content || "",
            readonly: true,
          });
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
    qselAll(grid, ".del-skill-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const name = b.dataset.skill;
        const scope = b.dataset.scope || "global";
        if (!(await uiConfirm(`Delete ${scope} skill '${name}' from disk?`, { danger: true, okLabel: "Delete" }))) return;
        try {
          await api(`/api/skills/${encodeURIComponent(name)}?scope=${encodeURIComponent(scope)}`, {
            method: "DELETE",
          });
          await loadSkills();
          toast(`Deleted skill '${name}'`);
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
  }

  function setSkillEditorFullscreen(on: any) {
    state.skillEditorFullscreen = !!on;
    const dlg = $("skill-editor-dialog");
    const bd = $("skill-editor-modal");
    const btn = $("btn-sk-fullscreen");
    if (dlg) dlg.classList.toggle("fullscreen", state.skillEditorFullscreen);
    if (bd) bd.classList.toggle("editor-fullscreen", state.skillEditorFullscreen);
    if (btn) {
      btn.classList.toggle("active", state.skillEditorFullscreen);
      btn.textContent = state.skillEditorFullscreen ? "⤡ Exit Fullscreen" : "⛶ Fullscreen";
    }
    requestAnimationFrame(syncSkillEditorView);
  }

  function syncSkillEditorView() {
    const ta = $("sk-content");
    const hi = $("sk-highlight");
    const pre = $("sk-pre");
    const gutter = $("sk-gutter");
    if (!ta || !hi) return;
    const text = ta.value || "";

    const rendered = highlightCode(text, "md");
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
    const stat = $("sk-stat");
    if (stat) {
      stat.textContent = `Ln ${ln}, Col ${col} · ${lines.length} line${lines.length === 1 ? "" : "s"} · MD`;
    }

    // Live Claude SKILL.md YAML frontmatter status badge
    const valEl = $("sk-val-status");
    if (valEl) {
      const fm = text.match(/^---\r?\n([\s\S]*?)\r?\n---(?:\r?\n|$)/);
      if (!text.trim()) {
        valEl.hidden = true;
      } else if (fm) {
        const nm = fm[1].match(/^\s*name\s*:\s*(.+)$/m);
        const dm = fm[1].match(/^\s*description\s*:\s*(.+)$/m);
        const sname = nm ? nm[1].trim().replace(/^["']|["']$/g, "") : "";
        if (sname && dm) {
          valEl.hidden = false;
          valEl.className = "editor-val-badge ok";
          valEl.textContent = `✓ SKILL.md '${sname}'`;
        } else {
          valEl.hidden = false;
          valEl.className = "editor-val-badge err";
          valEl.textContent = !sname ? "Add name: in frontmatter" : "Add description: in frontmatter";
        }
      } else {
        valEl.hidden = false;
        valEl.className = "editor-val-badge";
        valEl.textContent = "Tip: add --- name: / description: ---";
      }
    }
  }

  function setSkillAiOpen(on: any) {
    state.skillAiOpen = state.skillEditorReadonly ? false : !!on;
    const pane = $("sk-ai-pane");
    const btn = $("btn-sk-ai-toggle");
    setDockPane(pane, state.skillAiOpen);
    if (btn) btn.classList.toggle("active", state.skillAiOpen);
    refreshAiBuilderModelBadge();
    if (state.skillAiOpen && $("sk-ai-prompt")) {
      requestAnimationFrame(() => $("sk-ai-prompt").focus());
    }
  }

  function updateSkillAiUndoBtn() {
    const btn = $("btn-sk-ai-undo");
    if (!btn) return;
    const n = (state.skillAiUndoStack || []).length;
    btn.hidden = n === 0;
    btn.disabled = !!state.skillAiBusy;
    const lbl = n > 0 ? `Undo last AI turn (${n})` : "Undo AI edit";
    btn.title = lbl;
    btn.setAttribute("aria-label", lbl);
  }

  function undoSkillAiBuilderTurn(targetIdx?: number) {
    if (state.skillAiBusy) {
      toast("Stop AI build before undoing", "err");
      return;
    }
    let snap: any = null;
    if (typeof targetIdx === "number") {
      const msg = (state.skillAiHistory || [])[targetIdx];
      snap = msg && msg.undoSnap ? msg.undoSnap : null;
    } else if (state.skillAiUndoStack && state.skillAiUndoStack.length > 0) {
      snap = state.skillAiUndoStack.pop();
    }
    if (!snap) return;
    $("sk-content").value = snap.code ?? "";
    if (typeof snap.filename === "string") $("sk-filename").value = snap.filename;
    const keepLen = Math.min(state.skillAiHistory.length, snap.historyIdx);
    state.skillAiHistory.length = Math.max(0, keepLen);
    state.skillAiUndoStack = (state.skillAiUndoStack || []).filter(
      (s: any) => s.historyIdx < snap.historyIdx
    );
    state.skillAiPendingAsk = null;
    const promptEl = $("sk-ai-prompt");
    if (promptEl && snap.prompt && (typeof targetIdx === "number" || !promptEl.value.trim())) {
      promptEl.value = snap.prompt;
      promptEl.focus();
    }
    syncSkillEditorView();
    updateSkillAiUndoBtn();
    renderSkillAiLog();
    toast("Undid AI turn");
  }

  function skillAiMsgCopyText(m: any): string {
    const parts: string[] = [];
    if (m.text) parts.push(String(m.text));
    if (m.ask && m.ask.question) {
      const cleanQ = String(m.ask.question).replace(/\s+\[?multi\]?\s*$/i, "");
      parts.push(cleanQ);
      if (m.ask.body) parts.push(String(m.ask.body));
    }
    return parts.join("\n\n");
  }

  function wireSkillAiLogStick(log: HTMLElement) {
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

  function isSkillAiLogSticky(log: HTMLElement) {
    wireSkillAiLogStick(log);
    const gap = log.scrollHeight - log.scrollTop - log.clientHeight;
    return log.dataset.stick !== "0" && gap <= 24;
  }

  function renderSkillAiLog(forceScroll = false) {
    const log = $("sk-ai-log");
    const empty = $("sk-ai-empty");
    if (!log) return;
    wireSkillAiLogStick(log);
    if (forceScroll) log.dataset.stick = "1";
    const shouldStick = forceScroll || isSkillAiLogSticky(log);
    const items = state.skillAiHistory || [];
    const hasLive = !!state.skillAiLive;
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
          state.skillAiPendingAsk &&
          state.skillAiPendingAsk === m.ask &&
          !state.skillAiBusy;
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
                return `<button type="button" class="ask-opt-btn editor-ai-ask-btn" data-sk-ai-ans="${esc(lbl)}" ${isActiveAsk ? "" : "disabled"}>${isMulti ? `<span class="ask-chk" aria-hidden="true">○</span> ` : ""}<strong>${esc(lbl)}</strong>${desc ? ` <span class="muted-text">— ${esc(desc)}</span>` : ""}</button>`;
              })
              .join("")}
          </div>
          ${isMulti && isActiveAsk ? `<div style="margin-top:6px"><button type="button" class="btn-primary btn-sm" data-sk-ai-ask-submit disabled>Submit selection</button></div>` : ""}
          ${isActiveAsk ? `<div class="muted-text" style="font-size:11px;margin-top:5px">Pick an option above or type a custom reply below.</div>` : ""}`;
        if (isActiveAsk) {
          const selected = new Set<string>();
          const submitMulti = qsel(askWrap, "[data-sk-ai-ask-submit]");
          qselAll(askWrap, "[data-sk-ai-ans]").forEach((b) => {
            b.addEventListener("click", () => {
              const ans = b.dataset.skAiAns || "";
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
                state.skillAiPendingAsk = null;
                runSkillAiBuilder(ans);
              }
            });
          });
          if (submitMulti) {
            submitMulti.addEventListener("click", () => {
              if (!selected.size) return;
              m.askAnswered = true;
              state.skillAiPendingAsk = null;
              runSkillAiBuilder(Array.from(selected).join(", "));
            });
          }
        }
        div.appendChild(askWrap);
      }
      const copyRaw = skillAiMsgCopyText(m);
      const canUndo = !state.skillAiBusy && !!m.undoSnap;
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
              ? "Undo from this message (restores skill draft & puts prompt back)"
              : "Undo this AI turn and restore previous skill draft";
          uBtn.setAttribute("aria-label", uBtn.title);
          uBtn.innerHTML = ICON_UNDO;
          const undoTargetIdx = idx;
          uBtn.addEventListener("click", () => undoSkillAiBuilderTurn(undoTargetIdx));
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
    renderSkillAiLiveCard(shouldStick);
    if (shouldStick) log.scrollTop = log.scrollHeight;
  }

  function renderSkillAiLiveCard(forceStick: boolean | null = null) {
    const log = $("sk-ai-log");
    if (!log) return;
    const shouldStick = forceStick !== null ? forceStick : isSkillAiLogSticky(log);
    const live = state.skillAiLive;
    let card = qsel(log, ".editor-ai-live");
    if (!live) {
      if (card) card.remove();
      return;
    }
    const empty = $("sk-ai-empty");
    if (empty) empty.hidden = true;
    if (!card) {
      card = document.createElement("div");
      card.className = "editor-ai-live";
      card.innerHTML = `
        <div class="editor-ai-live-head">
          <span class="spinner accent" aria-hidden="true"></span>
          <span class="sb-label shimmer" data-sk-live-status></span>
          <span class="editor-ai-live-meta" data-sk-live-meta></span>
        </div>
        <div class="think think-live editor-ai-think" data-sk-live-think hidden>
          <button type="button" class="think-head" data-sk-think-toggle>
            <span class="step-dot run" data-sk-think-dot aria-hidden="true"></span>
            <span class="think-title shimmer" data-sk-think-title>Reasoning</span>
            <span class="think-meta" data-sk-think-meta></span>
            <span class="think-mode-hint" data-sk-think-hint></span>
            <span class="chev" aria-hidden="true"></span>
          </button>
          <div class="think-window" data-sk-think-win></div>
        </div>
        <div class="editor-ai-tools" data-sk-live-tools hidden></div>
        <div class="editor-ai-live-say msg-body" data-sk-live-say hidden></div>`;
      const tgl = qsel(card, "[data-sk-think-toggle]");
      if (tgl) {
        tgl.addEventListener("click", () => {
          state.skillAiThinkOpen = !state.skillAiThinkOpen;
          renderSkillAiLiveCard();
        });
      }
      log.appendChild(card);
    }

    const stEl = qsel(card, "[data-sk-live-status]");
    const metaEl = qsel(card, "[data-sk-live-meta]");
    const lbl = live.status || (live.reasoning ? "Thinking" : "Building");
    const fullLbl = /(\.\.\.|…)$/.test(lbl) ? lbl : `${lbl}…`;
    if (stEl && stEl.textContent !== fullLbl) stEl.textContent = fullLbl;

    const secs = ((Date.now() - live.startedAt) / 1000).toFixed(1);
    const metaParts = [];
    if (live.step > 0) metaParts.push(`step ${live.step}`);
    metaParts.push(`${secs}s`);
    const metaStr = metaParts.join(" · ");
    if (metaEl && metaEl.textContent !== metaStr) metaEl.textContent = metaStr;

    const footerSt = $("sk-ai-status");
    if (footerSt) {
      const fTxt = `${fullLbl} (${metaStr})`;
      if (footerSt.textContent !== fTxt) footerSt.textContent = fTxt;
    }

    const thinkBox = qsel(card, "[data-sk-live-think]");
    const hasThink = !!(live.reasoning && live.reasoning.trim());
    if (thinkBox) {
      thinkBox.hidden = !hasThink;
      if (hasThink) {
        const thinkDone = !!(
          (live.say && live.say.trim()) ||
          (live.tools && live.tools.length > 0) ||
          (live.status && !/^(Thinking|Connecting)/i.test(live.status))
        );
        thinkBox.classList.toggle("open", !!state.skillAiThinkOpen);
        thinkBox.classList.toggle("done", thinkDone);
        const tDot = qsel(card, "[data-sk-think-dot]");
        const tTitle = qsel(card, "[data-sk-think-title]");
        if (tDot) tDot.className = thinkDone ? "step-dot ok" : "step-dot run";
        if (tTitle) tTitle.classList.toggle("shimmer", !thinkDone);
        const tMeta = qsel(card, "[data-sk-think-meta]");
        const tHint = qsel(card, "[data-sk-think-hint]");
        const tWin = qsel(card, "[data-sk-think-win]");
        const cm = `${fmtChars(live.reasoning.length)} chars`;
        const hi = state.skillAiThinkOpen ? "fold" : "expand";
        if (tMeta && tMeta.textContent !== cm) tMeta.textContent = cm;
        if (tHint && tHint.textContent !== hi) tHint.textContent = hi;
        if (tWin && tWin.textContent !== live.reasoning) {
          const atBottom =
            !state.skillAiThinkOpen ||
            tWin.scrollHeight - tWin.scrollTop - tWin.clientHeight <= 24;
          tWin.textContent = live.reasoning;
          if (atBottom) tWin.scrollTop = tWin.scrollHeight;
        }
      }
    }

    const toolsEl = qsel(card, "[data-sk-live-tools]");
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

    const sayEl = qsel(card, "[data-sk-live-say]");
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

  function stopSkillAiRun() {
    state.skillAiRunSeq++;
    if (state.skillAiAbort) {
      try {
        state.skillAiAbort.abort();
      } catch (_: any) {}
      state.skillAiAbort = null;
    }
  }

  async function runSkillAiBuilder(overridePrompt: string | null = null) {
    if (state.skillAiBusy) {
      stopSkillAiRun();
      return;
    }
    const promptEl = $("sk-ai-prompt");
    const rawPrompt =
      typeof overridePrompt === "string"
        ? overridePrompt.trim()
        : (promptEl && promptEl.value.trim()) || "";
    const prompt = rawPrompt;
    if (!prompt) {
      toast("Describe the skill you want to build", "err");
      if (promptEl) promptEl.focus();
      return;
    }
    if (!state.status || !state.status.connected) {
      toast("Connect a provider & model first in Providers & Models", "err");
      return;
    }

    if (state.skillAiPendingAsk) {
      state.skillAiHistory.forEach((h) => {
        if (h.ask === state.skillAiPendingAsk) h.askAnswered = true;
      });
      state.skillAiPendingAsk = null;
    }

    state.skillAiBusy = true;
    const runSeq = ++state.skillAiRunSeq;
    const controller = new AbortController();
    state.skillAiAbort = controller;
    const sendBtn = $("btn-sk-ai-send");
    const stEl = $("sk-ai-status");
    if (sendBtn) {
      sendBtn.disabled = false;
      sendBtn.textContent = "Stop";
      sendBtn.classList.add("danger-stop");
    }

    const priorHistory = state.skillAiHistory
      .filter((x) => !x.isErr)
      .map((x) => ({
        role: x.role,
        text: x.ask
          ? `${x.text ? x.text + "\n" : ""}[Asked user]: ${x.ask.question}${x.ask.body ? "\n" + x.ask.body : ""}`
          : x.text,
      }));
    const prevCode = $("sk-content").value;
    const prevFn = $("sk-filename").value;
    const turnSnap = {
      code: prevCode,
      filename: prevFn,
      historyIdx: state.skillAiHistory.length,
      prompt,
    };
    state.skillAiUndoStack.push(turnSnap);
    updateSkillAiUndoBtn();

    state.skillAiHistory.push({ role: "user", text: prompt, undoSnap: turnSnap });
    state.skillAiLive = {
      startedAt: Date.now(),
      step: 1,
      status: "Connecting to sandboxed agent",
      reasoning: "",
      say: "",
      tools: [],
    };
    renderSkillAiLog(true);
    if (promptEl && typeof overridePrompt !== "string") promptEl.value = "";

    if (state.skillAiTimer) clearInterval(state.skillAiTimer);
    state.skillAiTimer = setInterval(() => {
      if (state.skillAiLive) renderSkillAiLiveCard();
    }, 250);

    const applyDraftToSkillEditor = (draft: any) => {
      if (!draft || !draft.code) return;
      if (draft.filename) $("sk-filename").value = draft.filename;
      $("sk-content").value = draft.code;
      $("sk-content").scrollTop = 0;
      syncSkillEditorView();
    };

    try {
      const resp = await fetch("/api/skills/ai-build?stream=1", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          Accept: "text/event-stream",
        },
        body: JSON.stringify({
          prompt,
          kind: "skill",
          format: "md",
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
          if (runSeq !== state.skillAiRunSeq) return;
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
          const live = state.skillAiLive;
          if (!live) return;
          if (evName === "start") {
            live.status = `Thinking (${payload.model || "model"})`;
            renderSkillAiLiveCard();
          } else if (evName === "status") {
            live.status = payload.status || "Working";
            if (payload.step) live.step = payload.step;
            renderSkillAiLiveCard();
          } else if (evName === "reasoning") {
            if (typeof payload.delta === "string") live.reasoning = (live.reasoning || "") + payload.delta;
            else live.reasoning = payload.text || "";
            if (!live.status || live.status.startsWith("Connecting")) live.status = "Thinking";
            if (payload.step) live.step = payload.step;
            renderSkillAiLiveCard();
          } else if (evName === "say") {
            if (typeof payload.delta === "string") live.say = (live.say || "") + payload.delta;
            else live.say = payload.text || "";
            live.status = "Writing summary";
            renderSkillAiLiveCard();
          } else if (evName === "tool_start") {
            const label =
              payload.name === "set_draft"
                ? `Validating ${payload.argument || "SKILL.md"}`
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
            renderSkillAiLiveCard();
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
                  : "Fixing frontmatter"
                : payload.name === "web" || payload.name === "fetch"
                ? "Analyzing web results"
                : "Working";
            renderSkillAiLiveCard();
          } else if (evName === "draft") {
            if (payload.valid && payload.code) {
              applyDraftToSkillEditor(payload);
            }
          } else if (evName === "step_done") {
            live.step = (payload.step || live.step) + 1;
            renderSkillAiLiveCard();
          } else if (evName === "done") {
            res = payload;
          }
        };

        while (true) {
          const { value, done } = await reader.read();
          if (runSeq !== state.skillAiRunSeq) return;
          if (done) break;
          buf += dec.decode(value, { stream: true });
          let idx;
          while ((idx = buf.indexOf("\n\n")) !== -1) {
            const blk = buf.slice(0, idx);
            buf = buf.slice(idx + 2);
            handleSseBlock(blk);
          }
        }
        if (runSeq !== state.skillAiRunSeq) return;
        buf += dec.decode();
        if (buf.trim()) handleSseBlock(buf);
      } else {
        res = await resp.json();
      }
      if (runSeq !== state.skillAiRunSeq) return;

      if (!res) {
        throw new Error("AI skill builder stream ended without a final response");
      }

      if (res.has_draft && res.code) {
        applyDraftToSkillEditor(res);
      }
      if (res.outcome === "ask" && res.ask && res.ask.question) {
        const timing = res.elapsed_ms
          ? `<span class="muted-text">${(res.elapsed_ms / 1000).toFixed(1)}s</span>`
          : "";
        state.skillAiLive = null;
        state.skillAiPendingAsk = res.ask;
        state.skillAiHistory.push({
          role: "assistant",
          text: res.message || "",
          ask: res.ask,
          askAnswered: false,
          meta: `<span class="editor-val-badge">? Clarification needed</span> ${timing}`,
          isErr: false,
          undoSnap: turnSnap,
        });
        renderSkillAiLog();
        if (promptEl) promptEl.focus();
      } else {
        const hasDraft = !!res.has_draft;
        const ok = !!res.ok;
        const badgeHtml =
          hasDraft && res.valid
            ? `<span class="editor-val-badge ok">✓ Valid SKILL.md${res.pack_name ? ` '${esc(res.pack_name)}'` : ""}</span>`
            : hasDraft
            ? `<span class="editor-val-badge err">✗ ${esc(res.validation_error || "Validation error")}</span>`
            : ok
            ? `<span class="editor-val-badge">Reply</span>`
            : `<span class="editor-val-badge err">Error</span>`;
        const timing = res.elapsed_ms ? `<span class="muted-text">${(res.elapsed_ms / 1000).toFixed(1)}s</span>` : "";
        state.skillAiLive = null;
        state.skillAiHistory.push({
          role: "assistant",
          text:
            res.message ||
            (hasDraft && res.valid
              ? "Generated and validated SKILL.md draft in editor."
              : res.error || "Failed to generate skill."),
          meta: `${badgeHtml} ${timing}`,
          isErr: !ok,
          undoSnap: turnSnap,
        });
        renderSkillAiLog();
        if (hasDraft && res.valid) {
          toast(`AI built valid skill '${res.pack_name || res.filename}'`);
        } else if (!ok && res.error) {
          toast(res.error, "err");
        }
      }
    } catch (err: any) {
      if (runSeq !== state.skillAiRunSeq) return;
      state.skillAiLive = null;
      if (err && err.name === "AbortError") {
        state.skillAiHistory.push({
          role: "assistant",
          text: "Build stopped.",
          isErr: true,
          undoSnap: turnSnap,
        });
        renderSkillAiLog();
        toast("AI build cancelled");
      } else {
        state.skillAiHistory.push({
          role: "assistant",
          text: err.message,
          isErr: true,
          undoSnap: turnSnap,
        });
        renderSkillAiLog();
        toast(err.message, "err");
      }
    } finally {
      if (runSeq === state.skillAiRunSeq) {
        if (state.skillAiTimer) {
          clearInterval(state.skillAiTimer);
          state.skillAiTimer = null;
        }
        state.skillAiAbort = null;
        state.skillAiLive = null;
        state.skillAiBusy = false;
        if (sendBtn) {
          sendBtn.disabled = false;
          sendBtn.textContent = "Build with AI";
          sendBtn.classList.remove("danger-stop");
        }
        if (stEl) stEl.textContent = "";
        updateSkillAiUndoBtn();
        renderSkillAiLog();
      }
    }
  }

  function openSkillEditorModal(opts: SkillEditorOptions = {}) {
    const modal = $("skill-editor-modal");
    if (!modal) return;
    const ro = !!opts.readonly;
    state.skillEditorReadonly = ro;
    const defaultSkillMd = `---\nname: my-skill\ndescription: Describe when the agent should load this skill\n---\n\n# My Skill\n\n`;
    $("skill-modal-title").textContent = opts.title || "New Global Skill";
    $("sk-filename").value = opts.filename || "";
    $("sk-scope").value = ro ? "global" : opts.scope || "global";
    const ta = $("sk-content");
    ta.value = opts.content !== undefined ? opts.content : opts.openAI ? "" : defaultSkillMd;
    ta.readOnly = ro;
    ta.scrollTop = 0;

    if ($("sk-readonly-badge")) $("sk-readonly-badge").hidden = !ro;
    if ($("sk-meta-row")) $("sk-meta-row").hidden = ro;
    if ($("btn-sk-ai-toggle")) $("btn-sk-ai-toggle").hidden = ro;
    if ($("btn-sk-clear")) $("btn-sk-clear").hidden = ro;
    if ($("btn-sk-save")) $("btn-sk-save").hidden = ro;
    if ($("skill-modal-cancel")) $("skill-modal-cancel").textContent = ro ? "Close" : "Cancel";
    if ($("sk-toolbar-hint")) {
      $("sk-toolbar-hint").innerHTML = ro
        ? "Built-in / addon skill (read-only) — copy or view fullscreen; create a custom skill with <strong>+ New Skill</strong> to override."
        : "Claude <code>SKILL.md</code> format: <code>name:</code> + <code>description:</code> YAML frontmatter + multi-line Markdown guide";
    }
    if ($("sk-footer-hint")) {
      $("sk-footer-hint").textContent = ro
        ? "Read-only preview · Esc closes · Copy button copies full Markdown"
        : "Tab indents · Ctrl+S saves · Drop .md / SKILL.md onto editor";
    }

    stopSkillAiRun();
    state.skillAiHistory = [];
    state.skillAiPendingAsk = null;
    state.skillAiUndoStack = [];
    updateSkillAiUndoBtn();
    renderSkillAiLog();
    setSkillEditorFullscreen(!!opts.fullscreen);
    setSkillAiOpen(!ro && !!opts.openAI);
    modal.hidden = false;
    syncSkillEditorView();
    requestAnimationFrame(() => {
      if (!ro && opts.openAI && $("sk-ai-prompt")) $("sk-ai-prompt").focus();
      else ta.focus();
    });
  }

  async function uploadSkillFiles(fileList: FileList | File[] | null) {
    const files = Array.from(fileList || []);
    if (!files.length) return;
    let okCount = 0;
    const names = [];
    for (const f of files) {
      if (!/\.(md|markdown|txt)$/i.test(f.name)) {
        toast(`Skipped ${f.name}: expected .md skill file`, "err");
        continue;
      }
      try {
        const text = await f.text();
        const res = await api("/api/skills/install", {
          method: "POST",
          body: { filename: f.name, content: text, scope: "global" },
        });
        okCount++;
        names.push(res.installed || f.name);
      } catch (e: any) {
        toast(`${f.name}: ${e.message}`, "err");
      }
    }
    if (okCount > 0) {
      await loadSkills();
      toast(`Installed ${okCount} global skill${okCount === 1 ? "" : "s"}: ${names.join(", ")}`);
    }
  }

  function syncPromptPreviewBtn() {
    const card = $("prompt-preview-card");
    const btn = $("btn-packs-prompt");
    if (!card || !btn) return;
    const visible = !card.hidden;
    btn.classList.toggle("active", visible);
    btn.textContent = visible ? "Hide Prompt" : "Preview Prompt";
  }

  async function loadPromptPreview() {
    const res = await api("/api/prompt");
    $("prompt-preview-card").hidden = false;
    $("prompt-code").textContent = res.prompt || "";
    $("prompt-meta").textContent = `${(res.chars || 0).toLocaleString()} chars · ~${(res.approx_tokens || 0).toLocaleString()} tokens`;
    syncPromptPreviewBtn();
  }

  async function togglePromptPreview() {
    const card = $("prompt-preview-card");
    if (!card.hidden) {
      card.hidden = true;
      syncPromptPreviewBtn();
      return;
    }
    try {
      await loadPromptPreview();
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  const LUA_ADDON_TEMPLATE = `-- Colosseum Harness LuaJIT Addon / Agent
-- Available globals:
--   ctx  = { command, pack, arg, body, root }
--   colo = { ok(msg), err(msg), read(path), write(path, data), exists(path),
--            list_dir(path), exec(cmd), http(method, url, body, headers),
--            json_encode(tbl), json_decode(str), env(name),
--            state_get(key), state_set(key, val),
--            attach_image(path_or_url, detail), attach_image_bytes(bytes, mime, detail) }

return {
  name = "mytools",
  description = "Custom LuaJIT tools for this agent",
  enabled = true,
  -- Set agent = true to turn this addon into a selectable Agent:
  -- agent = true,
  -- agent_name = "My Specialist",
  -- role = "a focused autonomous assistant",
  -- system_prompt = "You are ...",
  -- replace_prompt = true,
  -- packs = { "web", "skills" },
  -- enable = { "timer", "wait", "say", "final" },
  -- disable = { "status", "ask", "todo" },
  -- wake_interval = 300,
  -- watch_interval = 30,
  -- watch = function(ctx) return nil end,
  -- skills = {
  --   [[
  -- ---
  -- name: domain-guide
  -- description: Detailed domain guide loaded on demand via &skill domain-guide
  -- ---
  --
  -- # Domain Guide
  --
  -- Write full multi-line Markdown instructions here.
  -- ]]
  -- },
  instructions = "Use &hello <name> when asked for a custom greeting.",
  commands = {
    hello = {
      signature = "&hello <name>",
      description = "Return a friendly greeting from LuaJIT.",
      header = true,
      body = false,
      run = function(ctx)
        if ctx.arg == "" then
          return colo.err("missing <name> argument")
        end
        return colo.ok("Hello, " .. ctx.arg .. "! Workspace: " .. ctx.root)
      end
    },
    note = {
      signature = "&note <topic>",
      description = "Scriptless declarative command (records structured note without running any script).",
      handler = "event",
      reply = "Note recorded.",
      header = true,
      body = true
    }
  }
}
`;

  const ADDON_TEMPLATES: Record<string, any> = {
    "lua-tool": {
      filename: "mytools.lua",
      content: LUA_ADDON_TEMPLATE,
    },
    "lua-vision": {
      filename: "chart-vision.lua",
      content: `-- Custom multimodal vision command (analog of &look)
return {
  name = "chart-vision",
  description = "Fetch or load an image and attach it to the model's vision turn",
  enabled = true,
  commands = {
    snapshot = {
      signature = "&snapshot <url-or-path>",
      description = "Attach a local image file or HTTPS image URL for visual inspection.",
      header = true,
      body = false,
      timeout = 30,
      run = function(ctx)
        if ctx.arg == "" then
          return colo.err("missing <url-or-path>")
        end
        -- Also works with raw bytes: colo.attach_image_bytes(res.body, "image/png", "high")
        local ok, err = colo.attach_image(ctx.arg, "auto")
        if not ok then
          return colo.err(err or "failed to attach image")
        end
        return colo.ok("Attached image: " .. ctx.arg)
      end
    }
  }
}
`,
    },
    "lua-agent": {
      filename: "security-auditor.lua",
      kind: "agent",
      content: `-- Colosseum Agent: sets identity, system prompt, turn control, own skills & forced packs ON/OFF
return {
  name = "security-auditor",
  description = "Read-only security reviewer agent with forced pack rules and OWASP skill",
  agent = true,
  agent_name = "Sentinel",
  role = "an application security auditor",
  replace_prompt = false,
  system_prompt = "You are Sentinel, a careful security reviewer. Inspect code and dependencies thoroughly, cite exact file:line evidence, and never run destructive shell commands.",
  -- Force specific packs ON and OFF (works for BOTH built-in & custom packs!).
  -- Any pack not listed here stays freely toggleable by the user.
  enable_packs = { "fs", "skills" },
  disable_packs = { "exec", "web" },
  skills = {
    [[
---
name: owasp-audit
description: OWASP Top 10 & injection/auth review checklist
---

# Security Audit Checklist

1. Check input validation, SQL/shell injection, SSRF, and path traversal.
2. Verify authentication and authorization checks on every endpoint.
3. Check secret handling, unsafe memory/parsing, and error leakage.
]]
  }
}
`,
    },
    "ini-pack": {
      filename: "ops-kit.ini",
      content: `; Colosseum Harness INI Pack Addon (zero scripts required)
[pack]
name = ops-kit
description = Shell, webhook, and declarative event commands
enabled = true
instructions = Use &note to record structured findings.

[command.ping]
signature = &ping <host>
description = Check HTTP status of a URL.
header = true
body = false
timeout = 15
exec = curl -sI "$COLO_ARG" | head -n 1

[command.hook]
signature = &hook <action>
description = Forward a JSON payload to a local webhook service.
header = true
body = true
webhook = http://127.0.0.1:9000/hook

[command.note]
signature = &note <topic>
description = Body: structured note logged without running a script.
header = true
body = true
handler = event
reply = Note recorded.

[skill.ops-rules]
body = |
  ---
  name: ops-rules
  description: Operational triage and escalation guide loaded via &skill ops-rules
  ---

  # Operational Rules

  1. Verify HTTP status codes and response payloads before escalating.
  2. Check recent deploys and error logs first.
  3. Keep incident updates concise, timestamped, and actionable.
`,
    },
  };

