  function renderDiffLines(text: any, defaultPath = "") {
    let curPath = defaultPath;
    let oldLn = 0;
    let newLn = 0;
    let hasHunk = false;
    return String(text || "")
      .split("\n")
      .map((ln) => {
        const dm = ln.match(/^diff --git a\/.+ b\/(.+)$/) || ln.match(/^\+\+\+ (?:b\/)?(.+)$/);
        if (dm) curPath = dm[1];
        const hm = ln.match(/^@@\s+-(\d+)(?:,\d+)?\s+\+(\d+)(?:,\d+)?\s+@@/);
        if (hm) {
          oldLn = Number(hm[1]);
          newLn = Number(hm[2]);
          hasHunk = true;
          return `<div class="diff-line diff-hunk">${esc(ln)}</div>`;
        }
        const isAdd = ln.startsWith("+") && !ln.startsWith("+++");
        const isDel = ln.startsWith("-") && !ln.startsWith("---");
        const isMeta = ln.startsWith("diff ") || ln.startsWith("+++") || ln.startsWith("---");
        if (isMeta) {
          return `<div class="diff-line diff-hunk">${esc(ln)}</div>`;
        }
        if (isAdd) {
          const num = hasHunk ? String(newLn++) : "";
          const codeHtml = highlightCode(ln.slice(1), curPath);
          return `<div class="diff-line diff-row diff-add"><span class="diff-ln">${esc(num)}</span><span class="diff-sign">+</span><span class="diff-tx">${codeHtml || " "}</span></div>`;
        }
        if (isDel) {
          const num = hasHunk ? String(oldLn++) : "";
          const codeHtml = highlightCode(ln.slice(1), curPath);
          return `<div class="diff-line diff-row diff-del"><span class="diff-ln">${esc(num)}</span><span class="diff-sign">-</span><span class="diff-tx">${codeHtml || " "}</span></div>`;
        }
        const num = hasHunk ? String(newLn++) : "";
        if (hasHunk) oldLn++;
        const raw = ln.startsWith(" ") ? ln.slice(1) : ln;
        return `<div class="diff-line diff-row"><span class="diff-ln">${esc(num)}</span><span class="diff-sign"> </span><span class="diff-tx">${highlightCode(raw, curPath) || " "}</span></div>`;
      })
      .join("");
  }

  // Parse a unified/git diff into one entry per file. The inspector shows a compact file list;
  // clicking a file opens a modal with only that file's patch.
  function parseUnifiedDiff(text: any) {
    const files: any[] = [];
    let cur: any = null;
    const flush = () => {
      if (cur && cur.lines.length) files.push(cur);
      cur = null;
    };
    for (const ln of String(text || "").split("\n")) {
      const dm = ln.match(/^diff --git a\/.+ b\/(.+)$/);
      if (dm) {
        flush();
        cur = { path: dm[1], lines: [], added: 0, removed: 0 };
        cur.lines.push(ln);
        continue;
      }
      if (!cur) {
        const pm = ln.match(/^\+\+\+ (?:b\/)?(.+)$/);
        if (pm && pm[1] !== "/dev/null") {
          cur = { path: pm[1], lines: [], added: 0, removed: 0 };
        } else {
          cur = { path: "(workspace diff)", lines: [], added: 0, removed: 0 };
        }
      }
      cur.lines.push(ln);
      if (ln.startsWith("+") && !ln.startsWith("+++")) cur.added++;
      else if (ln.startsWith("-") && !ln.startsWith("---")) cur.removed++;
    }
    flush();
    if (!files.length && String(text || "").trim()) {
      files.push({ path: "(workspace diff)", lines: String(text || "").split("\n"), added: 0, removed: 0 });
    }
    return files;
  }

  function renderDiffFileList(files: any[]) {
    if (!files.length) {
      return `<p class="muted-text">Working tree clean (or not a git repository).</p>`;
    }
    return `<div class="diff-file-list">${files
      .map(
        (f, i) => `
          <button type="button" class="diff-file-row" data-diff-file="${i}" title="${esc(f.path)}">
            <span class="diff-file-path">${esc(f.path)}</span>
            <span class="diff-file-stats"><span class="diff-plus">+${f.added}</span><span class="diff-minus">-${f.removed}</span></span>
          </button>`
      )
      .join("")}</div>`;
  }

  function openDiffModal(index: number) {
    const f = state.diffFiles[index];
    if (!f) return;
    $("diff-modal-title").textContent = f.path || "Workspace diff";
    $("diff-modal-sub").textContent = `+${f.added || 0} additions · -${f.removed || 0} deletions`;
    $("diff-modal-content").innerHTML = `<div class="diff-view diff-view-modal">${renderDiffLines(
      f.lines.join("\n"),
      f.path
    )}</div>`;
    $("diff-modal").hidden = false;
  }

  function renderEditBody(body: any, filePath = "") {
    // Parse &search / &replace pairs into a clean syntax-highlighted numbered diff preview.
    const lines = String(body || "").split("\n");
    let mode = "";
    let pairCount = 0;
    let delLn = 1;
    let addLn = 1;
    const out: string[] = [];
    for (const ln of lines) {
      if (ln.trim() === "&search") {
        if (pairCount > 0) out.push(`<div class="diff-sep"></div>`);
        pairCount++;
        mode = "del";
        delLn = 1;
        continue;
      }
      if (ln.trim() === "&replace") {
        mode = "add";
        addLn = 1;
        continue;
      }
      const hi = highlightCode(ln, filePath) || " ";
      if (mode === "del") {
        out.push(`<div class="diff-line diff-row diff-del"><span class="diff-ln">${delLn++}</span><span class="diff-sign">-</span><span class="diff-tx">${hi}</span></div>`);
      } else if (mode === "add") {
        out.push(`<div class="diff-line diff-row diff-add"><span class="diff-ln">${addLn++}</span><span class="diff-sign">+</span><span class="diff-tx">${hi}</span></div>`);
      } else {
        out.push(`<div class="diff-line diff-row"><span class="diff-ln"></span><span class="diff-sign"> </span><span class="diff-tx">${hi}</span></div>`);
      }
    }
    return `<div class="act-diff">${out.join("")}</div>`;
  }

  function renderActivityDetails(sid: any, entry: any) {
    const orderedTurns =
      entry && entry.allTurns && entry.allTurns.length
        ? entry.allTurns
        : entry && entry.turns
        ? entry.turns
        : [];
    const fallbackEvents = (entry && entry.events) || [];
    const html: string[] = [];

    for (const turn of orderedTurns) {
      const stepParts: string[] = [];
      const thList = (entry && entry.turnThoughts && entry.turnThoughts.get(turn)) || [];
      for (const th of thList) {
        stepParts.push(renderThoughtRow(th));
      }

      const hasActionTurn = entry && entry.turns && entry.turns.includes(turn);
      if (hasActionTurn) {
        if (!state.activityCache.has(`${sid}:${turn}`)) {
          if (state.activityLoading.has(`${sid}:${turn}`)) {
            stepParts.push(
              `<div class="sb-loading"><span class="spinner" aria-hidden="true"></span><span>Loading command details…</span></div>`
            );
          } else {
            for (const fe of fallbackEvents) {
              if (fe.turn !== turn || (fe.kind !== "out" && fe.kind !== "err")) continue;
              const head = (fe.body || "").split("\n")[0];
              stepParts.push(
                `<div class="act-cmd"><div class="act-cmd-head"><span class="step-dot ${fe.kind === "err" ? "err" : "ok"}"></span><span class="act-cmd-arg">${esc(head)}</span></div></div>`
              );
            }
          }
        } else {
          const evs = state.activityCache.get(`${sid}:${turn}`) || [];
          const cmdTotal = evs.filter((x) => x.kind === "command").length;
          for (let i = 0; i < evs.length; i++) {
            const ev = evs[i];
            if (ev.kind === "command") {
              const rawCall = ev.body || "";
              const nl = rawCall.indexOf("\n");
              const head = nl >= 0 ? rawCall.slice(0, nl) : rawCall;
              const cmdBody = nl >= 0 ? rawCall.slice(nl + 1) : "";
              const sp = head.indexOf(" ");
              const cmdName = sp >= 0 ? head.slice(0, sp) : head;
              const cmdArg = sp >= 0 ? head.slice(sp + 1).trim() : "";

              // Pair following out/err result if present
              let resEv = null;
              if (i + 1 < evs.length && (evs[i + 1].kind === "out" || evs[i + 1].kind === "err")) {
                resEv = evs[++i];
              }
              let diffEv = null;
              if (i + 1 < evs.length && evs[i + 1].kind === "diff") {
                diffEv = evs[++i];
              }

              const isErr = resEv && resEv.kind === "err";
              const resBody = resEv ? resEv.body || "" : "";
              const rnl = resBody.indexOf("\n");
              const resHead = rnl >= 0 ? resBody.slice(0, rnl) : resBody;
              const resRest = rnl >= 0 ? resBody.slice(rnl + 1) : "";
              const cmdKey = `cmd-${sid}-${turn}-${i}`;
              const rawCallLines = countLines(rawCall);
              const cmdOpen = state.openKeys.has(cmdKey) || (cmdTotal === 1 && !state.openKeys.has(`closed:${cmdKey}`));

              // Build subtle right-side result pill
              let badge = "";
              if (isErr) {
                badge = `<span class="step-meta err">error</span>`;
              } else if (cmdName === "&fetch") {
                const hm = resHead.match(/HTTP\s+(\d+)/);
                const rawTag = /\braw\b/.test(cmdArg) || !cmdBody.trim() ? " · raw" : " · aux reader";
                badge = `<span class="step-meta">${hm ? `HTTP ${esc(hm[1])}` : "ok"}${rawTag}</span>`;
              } else if (cmdName === "&bash" || cmdName === "&bg") {
                const em = resHead.match(/exit\s+(-?\d+)(?:\s+\(([^)]+)\))?/);
                if (em) {
                  const bad = em[1] !== "0";
                  badge = `<span class="step-meta ${bad ? "err" : ""}">exit ${esc(em[1])}${em[2] ? ` · ${esc(em[2])}` : ""}</span>`;
                }
              } else if (resRest) {
                const lc = countLines(resRest);
                badge = `<span class="step-meta">${lc} line${lc === 1 ? "" : "s"}</span>`;
              } else if (cmdBody) {
                const lc = countLines(cmdBody);
                badge = `<span class="step-meta">${lc} line${lc === 1 ? "" : "s"}</span>`;
              }

              // Always expose the exact literal tool call text sent by the agent (matching TUI).
              const rawSnippet = rawCall.length > 16000 ? rawCall.slice(0, 16000) + "\n… (truncated)" : rawCall;
              const rawCallBox = `
                <div class="act-call-box" data-raw-call="${esc(rawCall)}">
                  <div class="act-call-hdr">
                    <span>Tool call</span>
                    <button type="button" class="tiny-copy-btn" data-copy-call title="Copy literal tool call" aria-label="Copy literal tool call">${ICON_COPY}</button>
                  </div>
                  <pre class="act-code cmd-in">${esc(rawSnippet)}</pre>
                </div>`;
              let inner = "";
              if (rawCallLines > 28 && (cmdName === "&write" || cmdName === "&patch" || cmdName === "&lua")) {
                const openRaw = state.openKeys.has(`${cmdKey}-raw`);
                inner += `<details class="act-fold" data-key="${cmdKey}-raw"${openRaw ? " open" : ""}><summary><span>Raw tool call (${esc(cmdName)})</span><span class="muted-text">${rawCallLines} lines</span></summary>${rawCallBox}</details>`;
              } else {
                inner += rawCallBox;
              }

              // Assemble formatted result / diff view below the literal tool call
              const filePathArg = (cmdArg.split(/\s+/)[0] || "").replace(/^["']|["']$/g, "");
              if (cmdName === "&edit" && cmdBody) {
                inner += renderEditBody(cmdBody, filePathArg);
              } else if (cmdName === "&lua") {
                if (cmdBody) {
                  const lc = countLines(cmdBody);
                  const trimmed = cmdBody.length > 20000 ? cmdBody.slice(0, 20000) + "\n… (truncated)" : cmdBody;
                  const codeHtml = renderCodeViewer(trimmed, "lua", { numbered: true });
                  if (lc > 10) {
                    const openCode = state.openKeys.has(`${cmdKey}-code`);
                    inner += `<details class="act-fold" data-key="${cmdKey}-code"${openCode ? " open" : ""}><summary><span>Lua script</span><span class="muted-text">${lc} lines</span></summary>${codeHtml}</details>`;
                  } else {
                    inner += codeHtml;
                  }
                }
                if (resBody) {
                  const rlc = countLines(resBody);
                  const rtrim = resBody.length > 16000 ? resBody.slice(0, 16000) + "\n… (truncated)" : resBody;
                  if (rlc > 10) {
                    const openOut = state.openKeys.has(`${cmdKey}-out`);
                    inner += `<details class="act-fold" data-key="${cmdKey}-out"${openOut ? " open" : ""}><summary><span>${esc(resHead)}</span><span class="muted-text">${rlc} lines</span></summary><pre class="act-code${isErr ? " is-err" : ""}">${esc(rtrim)}</pre></details>`;
                  } else {
                    inner += `<pre class="act-code${isErr ? " is-err" : ""}">${esc(rtrim)}</pre>`;
                  }
                }
              } else if (cmdName === "&patch" && cmdBody) {
                inner += `<div class="act-diff">${renderDiffLines(cmdBody, filePathArg)}</div>`;
              } else if (cmdName === "&bash" || cmdName === "&bg") {
                if (resRest) {
                  const trimmed = resRest.length > 16000 ? resRest.slice(0, 16000) + "\n… (truncated)" : resRest;
                  inner += `<pre class="act-code${isErr ? " is-err" : ""}">${esc(trimmed)}</pre>`;
                } else if (isErr && resHead) {
                  inner += `<pre class="act-code is-err">${esc(resHead)}</pre>`;
                }
              } else if (cmdName === "&write" || cmdName === "&append") {
                if (cmdBody) {
                  const lc = countLines(cmdBody);
                  const trimmed = cmdBody.length > 20000 ? cmdBody.slice(0, 20000) + "\n… (truncated)" : cmdBody;
                  const codeHtml = renderCodeViewer(trimmed, filePathArg, { numbered: true });
                  if (lc > 10) {
                    const openCode = state.openKeys.has(`${cmdKey}-code`);
                    inner += `<details class="act-fold" data-key="${cmdKey}-code"${openCode ? " open" : ""}><summary><span>${esc(resHead || "File content")}</span><span class="muted-text">${lc} lines</span></summary>${codeHtml}</details>`;
                  } else {
                    inner += codeHtml;
                  }
                }
                if (isErr && resBody) inner += `<pre class="act-code is-err">${esc(resBody)}</pre>`;
              } else if (cmdName === "&read") {
                if (resRest) {
                  const lc = countLines(resRest);
                  const trimmed = resRest.length > 20000 ? resRest.slice(0, 20000) + "\n… (truncated)" : resRest;
                  const isDiff = /\.diff lines=|\.patch lines=/.test(resHead);
                  const bodyHtml = isDiff
                    ? `<div class="act-diff">${renderDiffLines(trimmed, filePathArg)}</div>`
                    : renderReadOutput(trimmed, filePathArg);
                  if (lc > 10) {
                    const openCode = state.openKeys.has(`${cmdKey}-out`);
                    inner += `<details class="act-fold" data-key="${cmdKey}-out"${openCode ? " open" : ""}><summary><span>${esc(resHead)}</span><span class="muted-text">${lc} lines</span></summary>${bodyHtml}</details>`;
                  } else {
                    inner += bodyHtml;
                  }
                } else if (resHead) {
                  inner += `<div class="act-note${isErr ? " is-err" : ""}">${esc(resHead)}</div>`;
                }
              } else if (cmdName === "&fetch" || cmdName === "&digest") {
                if (cmdBody && cmdBody.trim()) {
                  const qLbl =
                    cmdName === "&fetch"
                      ? "Extract prompt → auxiliary reader LLM (keeps main context compact)"
                      : "Digest question → auxiliary reader LLM";
                  inner += `<div class="act-sublabel">${qLbl}</div><div class="act-query">${esc(cmdBody.trim().slice(0, 4000))}</div>`;
                }
                if (isErr && resBody) {
                  inner += `<pre class="act-code is-err">${esc(resBody)}</pre>`;
                } else if (resRest) {
                  const lc = countLines(resRest);
                  const trimmed = resRest.length > 16000 ? resRest.slice(0, 16000) + "\n… (truncated)" : resRest;
                  const looksRaw = /\braw\b/.test(cmdArg) || !cmdBody.trim();
                  const outEl = looksRaw
                    ? `<pre class="act-code">${esc(trimmed)}</pre>`
                    : `<div class="act-md msg-body">${renderMarkdown(trimmed)}</div>`;
                  if (lc > 10) {
                    const openCode = state.openKeys.has(`${cmdKey}-out`);
                    inner += `<details class="act-fold" data-key="${cmdKey}-out"${openCode ? " open" : ""}><summary><span>${esc(looksRaw ? "Raw response" : "Extracted response")}</span><span class="muted-text">${lc} lines</span></summary>${outEl}</details>`;
                  } else {
                    inner += outEl;
                  }
                } else if (resHead) {
                  inner += `<div class="act-note">${esc(resHead)}</div>`;
                }
              } else if (resBody) {
                const lc = countLines(resBody);
                const trimmed = resBody.length > 16000 ? resBody.slice(0, 16000) + "\n… (truncated)" : resBody;
                if (lc > 10) {
                  const openCode = state.openKeys.has(`${cmdKey}-out`);
                  inner += `<details class="act-fold" data-key="${cmdKey}-out"${openCode ? " open" : ""}><summary><span>${esc(resHead)}</span><span class="muted-text">${lc} lines</span></summary><pre class="act-code${isErr ? " is-err" : ""}">${esc(trimmed)}</pre></details>`;
                } else {
                  inner += `<pre class="act-code${isErr ? " is-err" : ""}">${esc(trimmed)}</pre>`;
                }
              }
              if (diffEv && diffEv.body) {
                inner += `<div class="act-diff">${renderDiffLines(diffEv.body, filePathArg)}</div>`;
              }

              stepParts.push(`
                <details class="act-cmd" data-key="${cmdKey}"${cmdOpen ? " open" : ""}>
                  <summary class="act-cmd-head" title="Click to inspect exact tool call &amp; output">
                    <span class="step-dot ${isErr ? "err" : "ok"}"></span>
                    <span class="act-cmd-verb">${esc(cmdName)}</span>
                    ${cmdArg ? `<span class="act-cmd-arg" title="${esc(cmdArg)}">${esc(cmdArg)}</span>` : ""}
                    ${badge}
                    <span class="chev" aria-hidden="true"></span>
                  </summary>
                  <div class="act-cmd-body">${inner}</div>
                </details>`);
            } else if (ev.kind === "diff") {
              stepParts.push(`<div class="act-cmd"><div class="act-diff">${renderDiffLines(ev.body)}</div></div>`);
            } else if (ev.kind === "aborted") {
              stepParts.push(`<div class="act-cmd"><div class="act-cmd-head"><span class="step-dot skip"></span><span class="act-cmd-verb">skipped</span><span class="act-cmd-arg">${esc(ev.body)}</span></div></div>`);
            } else {
              const isErr = ev.kind === "err";
              const body = ev.body || "";
              const nl = body.indexOf("\n");
              const head = nl >= 0 ? body.slice(0, nl) : body;
              const rest = nl >= 0 ? body.slice(nl + 1) : "";
              const fallbackBodyHtml =
                !isErr && head.startsWith("read ") && rest
                  ? renderReadOutput(rest.slice(0, 12000), extractTokenAfter(head, "read "))
                  : `<pre class="act-code${isErr ? " is-err" : ""}">${esc(rest.slice(0, 12000))}</pre>`;
              stepParts.push(`
                <div class="act-cmd">
                  <div class="act-cmd-head">
                    <span class="step-dot ${isErr ? "err" : "ok"}"></span>
                    <span class="act-cmd-arg">${esc(head)}</span>
                  </div>
                  ${rest ? `<div class="act-cmd-body">${fallbackBodyHtml}</div>` : ""}
                </div>`);
            }
          }
        }
      }

      if (stepParts.length) {
        html.push(`<div class="sb-turn-step">${stepParts.join("")}</div>`);
      }
    }
    return html.length ? html.join("") : `<div class="act-note">No detailed command log for this block.</div>`;
  }

  async function ensureTurnsLoaded(sid: any, turns: any[], blockEl: any) {
    const entry = blockEl && blockEl.dataset.key ? state.statusEntries.get(blockEl.dataset.key) : null;
    const detailEl =
      blockEl && (qsel(blockEl, ".sb-details") || qsel(blockEl, ".sb-body"));
    const missing = turns.filter(
      (t) => !state.activityCache.has(`${sid}:${t}`) && !state.activityLoading.has(`${sid}:${t}`)
    );
    if (!missing.length) {
      if (detailEl && entry && state.activeSession && state.activeSession.id === sid) {
        detailEl.innerHTML = renderActivityDetails(sid, entry);
      }
      scrollChatBottom();
      return;
    }
    missing.forEach((t) => state.activityLoading.add(`${sid}:${t}`));
    if (detailEl && entry) {
      detailEl.innerHTML = renderActivityDetails(sid, entry);
    } else if (detailEl) {
      detailEl.innerHTML = `<div class="sb-loading"><span class="spinner" aria-hidden="true"></span><span>Loading command details…</span></div>`;
    }
    try {
      const res = await api(`/api/sessions/${sid}/activity?turns=${missing.join(",")}`);
      for (const t of res.turns || []) {
        state.activityCache.set(`${sid}:${t.turn}`, t.events || []);
      }
      // Mark any missing turn IDs empty so we don't re-fetch endlessly
      for (const mt of missing) {
        if (!state.activityCache.has(`${sid}:${mt}`)) {
          state.activityCache.set(`${sid}:${mt}`, []);
        }
      }
    } catch (e: any) {
      if (detailEl) detailEl.innerHTML = `<div class="act-note is-err">${esc(e.message)}</div>`;
      return;
    } finally {
      missing.forEach((t) => state.activityLoading.delete(`${sid}:${t}`));
    }
    if (detailEl && state.activeSession && state.activeSession.id === sid) {
      const fresh = blockEl && blockEl.dataset.key ? state.statusEntries.get(blockEl.dataset.key) : entry;
      detailEl.innerHTML = renderActivityDetails(
        sid,
        fresh || { turns, allTurns: turns, events: [], turnThoughts: new Map() }
      );
    }
    scrollChatBottom();
  }

  function renderThoughtRow(ev: any) {
    const key = `th-${ev.id}`;
    const open = state.openKeys.has(key);
    const text = (ev.body || "").trim();
    const preview = lastNonEmptyLine(text);
    const heading = ev.kind === "thoughts" ? "Thoughts" : "Thought";
    return `
      <details class="think" data-key="${key}"${open ? " open" : ""}>
        <summary class="think-head">
          <span class="think-title">${heading}</span>
          <span class="think-meta">${fmtChars(text.length)} chars</span>
          <span class="think-preview">${esc(preview)}</span>
          <span class="chev" aria-hidden="true"></span>
        </summary>
        <div class="think-body-wrap">
          <div class="think-body">${esc(text)}</div>
          <button type="button" class="tiny-copy-btn" data-copy-think title="Copy reasoning" aria-label="Copy reasoning">${ICON_COPY}</button>
        </div>
      </details>`;
  }

  function formatMetaCounts(text: any) {
    return esc(text).replace(/\b(\d+\s+errors?)\b/g, '<span class="meta-err">$1</span>');
  }

  function renderStatusBlock(sid: any, entry: any, compactLive = false) {
    const open = state.openKeys.has(entry.key);
    const dots =
      entry.explicitStatus && !/(\.\.\.|…)$/.test(entry.label) ? "..." : "";
    const dur = fmtDuration(entry.elapsedMs);
    const metaParts: string[] = [];
    if (compactLive) {
      if (entry.actionCount > 0) {
        metaParts.push(esc(`${entry.actionCount} action${entry.actionCount === 1 ? "" : "s"}`));
      }
      if (entry.errorCount > 0) {
        metaParts.push(`<span class="meta-err">${entry.errorCount} error${entry.errorCount === 1 ? "" : "s"}</span>`);
      }
      if (dur) metaParts.push(esc(dur));
    } else {
      if (entry.counts) metaParts.push(formatMetaCounts(entry.counts));
      else if (entry.actionCount > 0) {
        metaParts.push(esc(`${entry.actionCount} action${entry.actionCount === 1 ? "" : "s"}`));
      }
      if (dur) metaParts.push(esc(dur));
    }
    const metaHtml = metaParts.length
      ? `<span class="sb-meta">${metaParts.join(" · ")}</span>`
      : "";
    const hasTurns = entry.turns.length > 0;
    const hasThoughts = entry.thoughts && entry.thoughts.length > 0;
    if (!hasTurns && !hasThoughts) {
      return `
        <div class="status-block static">
          <div class="sb-head">
            <span class="sb-label">${esc(entry.label + dots)}</span>
            ${metaHtml}
          </div>
        </div>`;
    }
    const detailsHtml = open ? renderActivityDetails(sid, entry) : "";
    return `
      <details class="status-block${entry.hasError ? " has-err" : ""}" data-key="${entry.key}" data-turns="${entry.turns.join(",")}"${open ? " open" : ""}>
        <summary class="sb-head">
          <span class="sb-chev" aria-hidden="true"></span>
          <span class="sb-label">${esc(entry.label + dots)}</span>
          ${metaHtml}
        </summary>
        <div class="sb-body"><div class="sb-details">${detailsHtml}</div></div>
      </details>`;
  }

  function renderWorkSegment(sid: any, seg: any, isLiveTail: boolean) {
    if (!seg.items.length) return "";
    // During active execution, show concise statuses with action counts directly (thoughts hidden under statuses).
    if (isLiveTail) {
      const inner = seg.items
        .map((it: any) => (it.kind === "status" ? renderStatusBlock(sid, it.entry, true) : it.html))
        .join("");
      return `<div class="work-rail live">${inner}</div>`;
    }
    // Avoid double-nested duplicate <details> when there is 0 or 1 status block.
    const statusItems = seg.items.filter((it: any) => it.kind === "status");
    const stepCount = statusItems.length;
    if (stepCount <= 1) {
      const inner = seg.items
        .map((it: any) => (it.kind === "status" ? renderStatusBlock(sid, it.entry, false) : it.html))
        .join("");
      return `<div class="work-rail">${inner}</div>`;
    }
    // Completed multi-step work sequence -> collapse behind a single clean step-list toggle.
    let totalActions = 0;
    let totalErrors = 0;
    let totalMs = 0;
    for (const it of statusItems) {
      totalActions += it.entry.actionCount || 0;
      totalErrors += it.entry.errorCount || 0;
      totalMs += it.entry.elapsedMs || 0;
    }
    const summaryKey = `ws-${seg.firstKey}`;
    const open = state.openKeys.has(summaryKey);
    const title =
      stepCount > 1
        ? `${stepCount} steps`
        : stepCount === 1
        ? statusItems[0].entry.label
        : `${seg.items.length} activity items`;
    const metaParts: string[] = [];
    if (totalActions > 0) metaParts.push(esc(`${totalActions} action${totalActions === 1 ? "" : "s"}`));
    if (totalErrors > 0) metaParts.push(`<span class="meta-err">${totalErrors} error${totalErrors === 1 ? "" : "s"}</span>`);
    const dur = fmtDuration(totalMs);
    if (dur) metaParts.push(esc(dur));
    const inner = seg.items
      .map((it: any) => (it.kind === "status" ? renderStatusBlock(sid, it.entry, false) : it.html))
      .join("");
    return `
      <details class="work-summary${totalErrors > 0 ? " has-err" : ""}" data-key="${summaryKey}"${open ? " open" : ""}>
        <summary class="work-summary-head">
          <span class="sb-chev" aria-hidden="true"></span>
          <span class="work-summary-title">${esc(title)}</span>
          ${metaParts.length ? `<span class="work-summary-meta">${metaParts.join(" · ")}</span>` : ""}
        </summary>
        <div class="work-summary-body">${inner}</div>
      </details>`;
  }

