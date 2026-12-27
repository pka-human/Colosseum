  interface DiffRowItem {
    op: " " | "+" | "-";
    oldLn: number | null;
    newLn: number | null;
    text: string;
  }

  function renderSingleDiffRow(r: DiffRowItem, curPath: string) {
    const isAdd = r.op === "+";
    const isDel = r.op === "-";
    const cls = isAdd ? " diff-add" : isDel ? " diff-del" : "";
    const oldStr = r.oldLn != null ? String(r.oldLn) : "";
    const newStr = r.newLn != null ? String(r.newLn) : "";
    const hi = highlightCode(r.text, curPath) || " ";
    return `<div class="diff-line diff-row${cls}"><span class="diff-ln diff-ln-old">${esc(oldStr)}</span><span class="diff-ln diff-ln-new">${esc(newStr)}</span><span class="diff-sign">${r.op}</span><span class="diff-tx">${hi}</span></div>`;
  }

  function renderDiffRowsWithFolding(rows: DiffRowItem[], curPath: string, isSearchReplace = false) {
    if (!rows.length) return "";
    const ctx = 3;
    const out: string[] = [];
    let i = 0;
    while (i < rows.length) {
      if (rows[i].op !== " ") {
        out.push(renderSingleDiffRow(rows[i], curPath));
        i++;
        continue;
      }
      let j = i;
      while (j < rows.length && rows[j].op === " ") j++;
      const run = j - i;
      const atStart = i === 0;
      const atEnd = j === rows.length;
      const hasChanges = !(atStart && atEnd);

      const emitFold = (from: number, to: number) => {
        const count = to - from;
        if (count <= 0) return;
        const hiddenHtml = rows
          .slice(from, to)
          .map((r) => renderSingleDiffRow(r, curPath))
          .join("");
        out.push(
          `<div class="diff-fold-group"><button type="button" class="diff-fold-row" data-diff-expand>⋯ ${count} unchanged line${count === 1 ? "" : "s"} (click to expand)</button><div class="diff-fold-hidden" hidden>${hiddenHtml}</div></div>`
        );
      };

      if (!hasChanges && run > 6) {
        for (let k = i; k < i + ctx; k++) out.push(renderSingleDiffRow(rows[k], curPath));
        emitFold(i + ctx, j - ctx);
        for (let k = j - ctx; k < j; k++) out.push(renderSingleDiffRow(rows[k], curPath));
      } else if (isSearchReplace && (atStart || atEnd) && run > 4) {
        if (atStart) {
          emitFold(i, j - ctx);
          for (let k = j - ctx; k < j; k++) out.push(renderSingleDiffRow(rows[k], curPath));
        } else {
          for (let k = i; k < i + ctx; k++) out.push(renderSingleDiffRow(rows[k], curPath));
          emitFold(i + ctx, j);
        }
      } else if (!atStart && !atEnd && run > 6) {
        for (let k = i; k < i + ctx; k++) out.push(renderSingleDiffRow(rows[k], curPath));
        emitFold(i + ctx, j - ctx);
        for (let k = j - ctx; k < j; k++) out.push(renderSingleDiffRow(rows[k], curPath));
      } else {
        for (let k = i; k < j; k++) out.push(renderSingleDiffRow(rows[k], curPath));
      }
      i = j;
    }
    return out.join("");
  }

  function computeLineDiff(oldLines: string[], newLines: string[], startLn = 1): DiffRowItem[] {
    const oldN = oldLines.length;
    const newN = newLines.length;
    let prefix = 0;
    while (prefix < oldN && prefix < newN && oldLines[prefix] === newLines[prefix]) {
      prefix++;
    }
    let suffix = 0;
    while (
      suffix < oldN - prefix &&
      suffix < newN - prefix &&
      oldLines[oldN - 1 - suffix] === newLines[newN - 1 - suffix]
    ) {
      suffix++;
    }
    const rows: DiffRowItem[] = [];
    let oln = startLn;
    let nln = startLn;
    for (let i = 0; i < prefix; i++) {
      rows.push({ op: " ", oldLn: oln++, newLn: nln++, text: oldLines[i] });
    }
    const m = oldN - prefix - suffix;
    const k = newN - prefix - suffix;
    if (m > 0 && k > 0 && m * k <= 200000) {
      const cols = k + 1;
      const dp = new Int32Array((m + 1) * cols);
      for (let i = m - 1; i >= 0; i--) {
        const ol = oldLines[prefix + i];
        for (let j = k - 1; j >= 0; j--) {
          if (ol === newLines[prefix + j]) {
            dp[i * cols + j] = dp[(i + 1) * cols + (j + 1)] + 1;
          } else {
            const a = dp[(i + 1) * cols + j];
            const b = dp[i * cols + (j + 1)];
            dp[i * cols + j] = a >= b ? a : b;
          }
        }
      }
      let i = 0;
      let j = 0;
      while (i < m && j < k) {
        const ol = oldLines[prefix + i];
        const nl = newLines[prefix + j];
        if (ol === nl) {
          rows.push({ op: " ", oldLn: oln++, newLn: nln++, text: ol });
          i++;
          j++;
        } else if (dp[(i + 1) * cols + j] >= dp[i * cols + (j + 1)]) {
          rows.push({ op: "-", oldLn: oln++, newLn: null, text: ol });
          i++;
        } else {
          rows.push({ op: "+", oldLn: null, newLn: nln++, text: nl });
          j++;
        }
      }
      while (i < m) rows.push({ op: "-", oldLn: oln++, newLn: null, text: oldLines[prefix + i++] });
      while (j < k) rows.push({ op: "+", oldLn: null, newLn: nln++, text: newLines[prefix + j++] });
    } else {
      for (let i = 0; i < m; i++) {
        rows.push({ op: "-", oldLn: oln++, newLn: null, text: oldLines[prefix + i] });
      }
      for (let j = 0; j < k; j++) {
        rows.push({ op: "+", oldLn: null, newLn: nln++, text: newLines[prefix + j] });
      }
    }
    for (let i = oldN - suffix; i < oldN; i++) {
      rows.push({ op: " ", oldLn: oln++, newLn: nln++, text: oldLines[i] });
    }
    return rows;
  }

  function parseEditStartLines(resHead: string): number[] {
    const out: number[] = [];
    if (!resHead) return out;
    const m = resHead.match(/\(([^)]+)\)\s*$/);
    if (!m) return out;
    const re = /\bL(\d+)\b/g;
    let hit;
    while ((hit = re.exec(m[1])) !== null) {
      const n = Number(hit[1]);
      if (n > 0) out.push(n);
    }
    return out;
  }

  function renderDiffLines(text: any, defaultPath = "") {
    let curPath = defaultPath;
    let oldLn = 1;
    let newLn = 1;
    const out: string[] = [];
    let hunkRows: DiffRowItem[] = [];
    const flushHunk = () => {
      if (!hunkRows.length) return;
      out.push(renderDiffRowsWithFolding(hunkRows, curPath, false));
      hunkRows = [];
    };
    const rawLines = String(text || "").split("\n");
    for (let idx = 0; idx < rawLines.length; idx++) {
      const ln = rawLines[idx];
      const dm = ln.match(/^diff --git a\/.+ b\/(.+)$/) || ln.match(/^\+\+\+ (?:b\/)?(.+)$/);
      if (dm) {
        flushHunk();
        if (ln.startsWith("diff --git ")) {
          oldLn = 1;
          newLn = 1;
        }
        curPath = dm[1];
        out.push(`<div class="diff-line diff-hunk">${esc(ln)}</div>`);
        continue;
      }
      const hm = ln.match(/^@@\s+-(\d+)(?:,\d+)?\s+\+(\d+)(?:,\d+)?\s+@@/);
      if (hm) {
        flushHunk();
        oldLn = Number(hm[1]);
        newLn = Number(hm[2]);
        out.push(`<div class="diff-line diff-hunk">${esc(ln)}</div>`);
        continue;
      }
      if (ln.startsWith("diff ") || ln.startsWith("+++") || ln.startsWith("---")) {
        flushHunk();
        out.push(`<div class="diff-line diff-hunk">${esc(ln)}</div>`);
        continue;
      }
      if (ln === "" && idx === rawLines.length - 1) {
        continue;
      }
      const isAdd = ln.startsWith("+") && !ln.startsWith("+++");
      const isDel = ln.startsWith("-") && !ln.startsWith("---");
      if (isAdd) {
        hunkRows.push({ op: "+", oldLn: null, newLn: newLn++, text: ln.slice(1) });
      } else if (isDel) {
        hunkRows.push({ op: "-", oldLn: oldLn++, newLn: null, text: ln.slice(1) });
      } else {
        const raw = ln.startsWith(" ") ? ln.slice(1) : ln;
        hunkRows.push({ op: " ", oldLn: oldLn++, newLn: newLn++, text: raw });
      }
    }
    flushHunk();
    return out.join("");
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

  function parseEditBodyDiff(body: any, filePath = "", resHead = "") {
    const startLines = parseEditStartLines(resHead);
    const lines = String(body || "").split("\n");
    let mode = 0; // 0=none, 1=search, 2=replace
    let pairIdx = 0;
    let oldLines: string[] = [];
    let newLines: string[] = [];
    let added = 0;
    let removed = 0;
    const out: string[] = [];
    const flushPair = () => {
      if (mode === 0) return;
      if (pairIdx > 0) out.push(`<div class="diff-sep"></div>`);
      const st = startLines[pairIdx] || 1;
      const rows = computeLineDiff(oldLines, newLines, st);
      for (const r of rows) {
        if (r.op === "+") added++;
        else if (r.op === "-") removed++;
      }
      out.push(renderDiffRowsWithFolding(rows, filePath, true));
      oldLines = [];
      newLines = [];
      pairIdx++;
    };
    for (const ln of lines) {
      const tr = ln.trim();
      if (tr === "&search") {
        flushPair();
        mode = 1;
        continue;
      }
      if (tr === "&replace") {
        mode = 2;
        continue;
      }
      if (mode === 1) {
        oldLines.push(ln);
      } else if (mode === 2) {
        newLines.push(ln);
      } else {
        out.push(renderSingleDiffRow({ op: " ", oldLn: null, newLn: null, text: ln }, filePath));
      }
    }
    flushPair();
    return { html: `<div class="act-diff">${out.join("")}</div>`, added, removed };
  }

  function tokenizeToolArgs(arg: string): string[] {
    const out: string[] = [];
    const re = /"([^"]*)"|'([^']*)'|(\S+)/g;
    let m;
    while ((m = re.exec(arg || "")) !== null) {
      out.push(m[1] ?? m[2] ?? m[3]);
    }
    return out;
  }

  function extractLookTargets(cmdArg: string, resHead: string): string[] {
    const toks = tokenizeToolArgs(cmdArg).filter((t) => t && !t.startsWith("detail="));
    if (toks.length) return toks;
    if (resHead && resHead.startsWith("look attached:")) {
      return resHead
        .slice("look attached:".length)
        .split(",")
        .map((s) => s.trim())
        .filter(Boolean);
    }
    return [];
  }

  function buildLookImageUrl(target: string): string {
    if (/^https?:\/\//i.test(target) || /^data:image\//i.test(target)) return target;
    return `/api/look-image?path=${encodeURIComponent(target)}`;
  }

  function formatToolSummaryBadge(
    cmdName: string,
    cmdArg: string,
    cmdBody: string,
    resHead: string,
    resRest: string,
    isErr: boolean,
    preview: { metaPill?: string },
    isRunning = false
  ) {
    if (isRunning) return `<span class="step-meta running">running</span>`;
    if (isErr) return `<span class="step-meta err">error</span>`;
    if (cmdName === "&fetch") {
      const hm = resHead.match(/HTTP\s+(\d+)/);
      const rawTag = /\braw\b/.test(cmdArg) || !cmdBody.trim() ? " · raw" : " · aux reader";
      return `<span class="step-meta">${hm ? `HTTP ${esc(hm[1])}` : "ok"}${rawTag}</span>`;
    }
    if (cmdName === "&bash" || cmdName === "&bg") {
      const em = resHead.match(/exit\s+(-?\d+)(?:,\s*([^)]+)|\s+\(([^)]+)\))?/);
      if (em) {
        const bad = em[1] !== "0";
        const dur = em[2] || em[3] || "";
        return `<span class="step-meta ${bad ? "err" : ""}">exit ${esc(em[1])}${dur ? ` · ${esc(dur)}` : ""}</span>`;
      }
      if (cmdBody.trim()) {
        const lc = countLines(cmdBody);
        return `<span class="step-meta">${lc} line${lc === 1 ? "" : "s"}</span>`;
      }
      if (preview.metaPill) return `<span class="step-meta">${esc(preview.metaPill)}</span>`;
      if (resRest) {
        const lc = countLines(resRest);
        return `<span class="step-meta">${lc} line${lc === 1 ? "" : "s"}</span>`;
      }
      return "";
    }
    const preferCallBody =
      cmdBody.trim().length > 0 &&
      cmdName !== "&grep" &&
      cmdName !== "&fetch" &&
      cmdName !== "&digest";
    if (preferCallBody) {
      const lc = countLines(cmdBody);
      return `<span class="step-meta">${lc} line${lc === 1 ? "" : "s"}</span>`;
    }
    if (resRest) {
      const lc = countLines(resRest);
      return `<span class="step-meta">${lc} line${lc === 1 ? "" : "s"}</span>`;
    }
    if (cmdBody.trim()) {
      const lc = countLines(cmdBody);
      return `<span class="step-meta">${lc} line${lc === 1 ? "" : "s"}</span>`;
    }
    return "";
  }

  function previewToolSummaryArg(cmdName: string, cmdArg: string, cmdBody: string) {
    const cleanArg = (cmdArg || "").trim();
    const rawBody = cmdBody || "";
    if (cmdName === "&bash" || cmdName === "&bg") {
      if (rawBody.trim()) {
        const nonEmpty = rawBody
          .split(/\r?\n/)
          .map((l) => l.trim())
          .filter(Boolean);
        const firstCode = nonEmpty.find((l) => !l.startsWith("#")) || nonEmpty[0] || "";
        return {
          arg: firstCode,
          title: rawBody.trim().slice(0, 600),
          metaPill: cleanArg ? (/^\d+$/.test(cleanArg) ? `${cleanArg}s` : cleanArg) : "",
        };
      }
      return { arg: cleanArg, title: cleanArg, metaPill: "" };
    }
    if (cmdName === "&lua") {
      if (!cleanArg && rawBody.trim()) {
        const nonEmpty = rawBody
          .split(/\r?\n/)
          .map((l) => l.trim())
          .filter(Boolean);
        const first = nonEmpty[0] || "";
        return { arg: first, title: rawBody.trim().slice(0, 600), metaPill: "" };
      }
      return { arg: cleanArg, title: cleanArg, metaPill: "" };
    }
    if (cmdName === "&grep" && rawBody.trim()) {
      const first = rawBody.split(/\r?\n/)[0].trim();
      const pat = first ? `/${first}/` : "";
      const joined = cleanArg && pat ? `${cleanArg} · ${pat}` : cleanArg || pat;
      return { arg: joined, title: joined, metaPill: "" };
    }
    return { arg: cleanArg, title: cleanArg, metaPill: "" };
  }

  function renderToolPanel(opts: {
    label: string;
    meta?: string;
    bodyHtml: string;
    isErr?: boolean;
    extraCls?: string;
    copyText?: string;
  }) {
    const isErr = !!opts.isErr;
    const cls = `act-panel${isErr ? " is-err" : ""}${opts.extraCls ? ` ${opts.extraCls}` : ""}`;
    const metaText = opts.meta || "";
    const copyAttr = opts.copyText ? ` data-panel-copy="${esc(opts.copyText)}"` : "";
    const copyBtn = opts.copyText
      ? `<button type="button" class="tiny-copy-btn act-panel-copy" data-copy-panel title="Copy content" aria-label="Copy content">${ICON_COPY}</button>`
      : "";
    return `<div class="${cls}"${copyAttr}><div class="act-panel-hdr"><span class="act-panel-title">${esc(opts.label)}</span>${metaText ? `<span class="act-panel-meta">${esc(metaText)}</span>` : ""}${copyBtn}</div>${opts.bodyHtml}</div>`;
  }

  function parseToolHeadMeta(cmdName: string, resHead: string) {
    if (!resHead) return "";
    if (cmdName === "&lua") {
      const m = resHead.match(/\(([^)]+)\)/);
      return m ? m[1] : "";
    }
    if (cmdName === "&bash" || cmdName === "&bg") {
      const em = resHead.match(/exit\s+(-?\d+)(?:,\s*([^)]+)|\s+\(([^)]+)\))?/);
      if (em) {
        const dur = em[2] || em[3] || "";
        return `exit ${em[1]}${dur ? ` · ${dur}` : ""}`;
      }
    }
    return "";
  }

  function renderToolCardBody(opts: {
    cmdName: string;
    cmdArg: string;
    cmdBody: string;
    resHead: string;
    resRest: string;
    resBody: string;
    isErr: boolean;
    diffBody: string;
    isLive?: boolean;
  }) {
    const { cmdName, cmdArg, cmdBody, resHead, resRest, resBody, isErr, diffBody, isLive } = opts;
    const filePathArg = (cmdArg.split(/\s+/)[0] || "").replace(/^["']|["']$/g, "");
    const parts: string[] = [];
    const trimStr = (s: string, cap: number) => (s.length > cap ? s.slice(0, cap) + "\n… (truncated)" : s);
    const outErrCls = isErr ? " is-err" : "";

    const pushOutPanel = (label: string, text: string, extraMeta = "", mode: "pre" | "md" | "json" = "pre") => {
      if (!text) return;
      const lc = countLines(text);
      const trimmed = trimStr(text, 16000);
      const metaBits: string[] = [];
      if (extraMeta) metaBits.push(extraMeta);
      if (lc > 0) metaBits.push(`${lc} line${lc === 1 ? "" : "s"}`);
      const bodyHtml =
        mode === "md" && !isErr
          ? `<div class="act-md msg-body">${renderMarkdown(trimmed)}</div>`
          : mode === "json" && !isErr
          ? renderCodeViewer(trimmed, "json", { numbered: true })
          : renderCodeViewer(trimmed, "plain", { numbered: true, cls: isErr ? "is-err" : "" });
      parts.push(
        renderToolPanel({
          label,
          meta: metaBits.join(" · "),
          bodyHtml,
          isErr,
          copyText: text,
        })
      );
    };

    if (cmdName === "&lua") {
      if (cmdBody.trim()) {
        const lc = countLines(cmdBody);
        parts.push(
          renderToolPanel({
            label: "Lua script",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 20000), "lua", { numbered: true }),
            copyText: cmdBody,
          })
        );
      }
      if (resBody) {
        const headMeta = parseToolHeadMeta(cmdName, resHead);
        const outText = resRest || resHead;
        pushOutPanel(isErr ? "Error" : "Output", outText, headMeta);
      }
    } else if (cmdName === "&write" || cmdName === "&append") {
      if (cmdBody) {
        const lc = countLines(cmdBody);
        parts.push(
          renderToolPanel({
            label: "Content",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 20000), filePathArg, { numbered: true }),
            copyText: cmdBody,
          })
        );
      }
      if (isErr && resBody) {
        pushOutPanel("Error", resBody);
      } else if (resHead) {
        parts.push(`<div class="act-note">${esc(resHead)}</div>`);
      }
    } else if (cmdName === "&edit") {
      if (diffBody && !isErr) {
        parts.push(
          renderToolPanel({
            label: filePathArg ? `Diff · ${filePathArg}` : "Diff",
            bodyHtml: `<div class="act-diff">${renderDiffLines(diffBody, filePathArg)}</div>`,
            copyText: diffBody,
          })
        );
      } else if (cmdBody) {
        const ed = parseEditBodyDiff(cmdBody, filePathArg, resHead);
        const stats = ed.added || ed.removed ? `+${ed.added} -${ed.removed}` : "";
        parts.push(
          renderToolPanel({
            label: filePathArg ? `Edit · ${filePathArg}` : "Edit",
            meta: stats,
            bodyHtml: ed.html,
            copyText: cmdBody,
          })
        );
      }
      if (isErr && resBody) {
        pushOutPanel("Error", resBody);
      } else if (!isErr && resHead) {
        parts.push(`<div class="act-note">${esc(resHead)}</div>`);
      }
    } else if (cmdName === "&patch") {
      if (cmdBody) {
        const lc = countLines(cmdBody);
        parts.push(
          renderToolPanel({
            label: filePathArg ? `Patch · ${filePathArg}` : "Patch",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: `<div class="act-diff">${renderDiffLines(trimStr(cmdBody, 20000), filePathArg)}</div>`,
            copyText: cmdBody,
          })
        );
      }
      if (isErr && resBody) {
        pushOutPanel("Error", resBody);
      } else if (!isErr && resHead) {
        parts.push(`<div class="act-note">${esc(resHead)}</div>`);
      }
    } else if (cmdName === "&bash" || cmdName === "&bg") {
      if (cmdBody.trim()) {
        const lc = countLines(cmdBody);
        const shellMetaBits: string[] = [];
        const durMeta = cmdArg ? (/^\d+$/.test(cmdArg.trim()) ? `${cmdArg.trim()}s` : cmdArg.trim()) : "";
        if (durMeta) shellMetaBits.push(durMeta);
        if (lc > 0) shellMetaBits.push(`${lc} line${lc === 1 ? "" : "s"}`);
        parts.push(
          renderToolPanel({
            label: "Shell",
            meta: shellMetaBits.join(" · "),
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16000), "sh", { numbered: true }),
            copyText: cmdBody,
          })
        );
      }
      if (resRest) {
        pushOutPanel(isErr ? "Error" : "Output", resRest, parseToolHeadMeta(cmdName, resHead));
      } else if (isErr && resHead) {
        pushOutPanel("Error", resHead);
      }
    } else if (cmdName === "&read") {
      if (resRest) {
        const trimmed = trimStr(resRest, 20000);
        const lc = countLines(resRest);
        const isDiff = /\.diff lines=|\.patch lines=/.test(resHead);
        const rangeMatch = resHead.match(/\b(lines=\S+)/);
        const readLabel = rangeMatch ? `File · ${rangeMatch[1]}` : "File";
        const bodyHtml = isDiff
          ? `<div class="act-diff">${renderDiffLines(trimmed, filePathArg)}</div>`
          : renderReadOutput(trimmed, filePathArg);
        parts.push(
          renderToolPanel({
            label: readLabel,
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml,
            copyText: resRest,
          })
        );
      } else if (resHead) {
        parts.push(`<div class="act-note${outErrCls}">${esc(resHead)}</div>`);
      }
    } else if (cmdName === "&look") {
      if (isErr && resBody) {
        pushOutPanel("Error", resBody);
      } else {
        const targets = extractLookTargets(cmdArg, resHead);
        if (targets.length) {
          const gallery = targets
            .map((t) => {
              const url = buildLookImageUrl(t);
              const base = t.replace(/\\/g, "/").split("/").pop() || t;
              return `<button type="button" class="look-thumb-card" data-look-zoom data-look-src="${esc(url)}" data-look-caption="${esc(t)}" title="Click to enlarge ${esc(base)}"><div class="look-thumb-frame"><img class="look-thumb-img" src="${esc(url)}" alt="${esc(base)}" loading="lazy" onerror="this.closest('.look-thumb-card').classList.add('is-missing')"><span class="look-thumb-missing">Preview unavailable</span></div><div class="look-thumb-cap"><span class="look-thumb-name">${esc(base)}</span><span class="look-thumb-hint">Click to zoom</span></div></button>`;
            })
            .join("");
          parts.push(
            renderToolPanel({
              label: targets.length > 1 ? "Images" : "Image",
              meta: targets.length > 1 ? `${targets.length} images` : "",
              bodyHtml: `<div class="look-gallery">${gallery}</div>`,
              copyText: targets.join("\n"),
            })
          );
        } else if (resHead) {
          parts.push(`<div class="act-note">${esc(resHead)}</div>`);
        }
      }
      if (cmdBody.trim()) {
        const lc = countLines(cmdBody);
        parts.push(
          renderToolPanel({
            label: "Prompt",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 8000), "plain", { numbered: true }),
            copyText: cmdBody.trim(),
          })
        );
      }
    } else if (cmdName === "&grep") {
      if (cmdBody.trim()) {
        parts.push(
          `<div class="act-inline-kv"><span class="act-inline-k">Pattern</span><code>${esc(cmdBody.trim())}</code></div>`
        );
      }
      if (resRest) {
        pushOutPanel(isErr ? "Error" : "Matches", resRest);
      } else if (resHead) {
        if (isErr) {
          pushOutPanel("Error", resBody);
        } else {
          parts.push(`<div class="act-note">${esc(resHead)}</div>`);
        }
      }
    } else if (cmdName === "&fetch" || cmdName === "&digest") {
      if (cmdBody.trim()) {
        parts.push(
          renderToolPanel({
            label:
              cmdName === "&fetch"
                ? "Extract prompt · aux reader"
                : "Digest question · aux reader",
            bodyHtml: `<div class="act-query">${esc(cmdBody.trim().slice(0, 4000))}</div>`,
            copyText: cmdBody.trim(),
          })
        );
      }
      if (isErr && resBody) {
        pushOutPanel("Error", resBody);
      } else if (resRest) {
        const looksRaw = /\braw\b/.test(cmdArg) || !cmdBody.trim();
        pushOutPanel(
          looksRaw ? "Raw response" : "Extracted response",
          resRest,
          "",
          looksRaw ? "pre" : "md"
        );
      } else if (resHead) {
        parts.push(`<div class="act-note">${esc(resHead)}</div>`);
      }
    } else if (cmdName === "&mcp") {
      if (cmdBody.trim()) {
        const lc = countLines(cmdBody);
        parts.push(
          renderToolPanel({
            label: "Arguments",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16000), "json", { numbered: true }),
            copyText: cmdBody,
          })
        );
      }
      if (resBody) {
        const outText = resRest || resBody;
        const looksJson = /^\s*[\[{]/.test(outText);
        pushOutPanel(isErr ? "Error" : "Output", outText, "", looksJson ? "json" : "pre");
      }
    } else if (cmdName === "&browser") {
      if (cmdBody.trim()) {
        const isJs = /^(eval|js)\b/.test(cmdArg.trim());
        const lc = countLines(cmdBody);
        parts.push(
          renderToolPanel({
            label: isJs ? "JavaScript" : "Input",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16000), isJs ? "js" : "plain", {
              numbered: true,
              cls: isJs ? "" : "cmd-in",
            }),
            copyText: cmdBody,
          })
        );
      }
      if (resBody) {
        pushOutPanel(isErr ? "Error" : "Output", resRest || resBody);
      }
    } else if (cmdName === "&sub" || cmdName === "&submsg") {
      if (cmdBody.trim()) {
        const lc = countLines(cmdBody);
        parts.push(
          renderToolPanel({
            label: cmdName === "&sub" ? "Brief" : "Message",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16000), "plain", {
              numbered: true,
              cls: "cmd-in",
            }),
            copyText: cmdBody,
          })
        );
      }
      if (resBody) {
        if (!resRest && !isErr) {
          parts.push(`<div class="act-note">${esc(resHead)}</div>`);
        } else {
          pushOutPanel(isErr ? "Error" : "Output", resRest || resBody);
        }
      }
    } else if (cmdName === "&skill") {
      if (resBody) {
        const outText = resRest || resBody;
        const lc = countLines(outText);
        parts.push(
          renderToolPanel({
            label: "Skill",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: isErr
              ? renderCodeViewer(trimStr(outText, 16000), "plain", { numbered: true, cls: "is-err" })
              : renderCodeViewer(trimStr(outText, 16000), "md", { numbered: true }),
            isErr,
            copyText: outText,
          })
        );
      }
    } else {
      if (cmdBody.trim()) {
        const lc = countLines(cmdBody);
        parts.push(
          renderToolPanel({
            label: "Input",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16000), "plain", {
              numbered: true,
              cls: "cmd-in",
            }),
            copyText: cmdBody,
          })
        );
      }
      if (resRest || (resBody && countLines(resBody) > 1)) {
        pushOutPanel(isErr ? "Error" : resHead || "Output", resRest || resBody);
      } else if (resHead) {
        parts.push(`<div class="act-note${outErrCls}">${esc(resHead)}</div>`);
      }
    }

    if (diffBody && cmdName !== "&edit") {
      parts.push(
        renderToolPanel({
          label: "Diff",
          bodyHtml: `<div class="act-diff">${renderDiffLines(diffBody, filePathArg)}</div>`,
          copyText: diffBody,
        })
      );
    }

    if (!parts.length && isLive) {
      parts.push(`<div class="act-note">Running…</div>`);
    }
    return parts.join("");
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
        const inlineEvs =
          entry && entry.inlineDetails && entry.inlineDetails.has(turn)
            ? entry.inlineDetails.get(turn)
            : null;
        if (!inlineEvs && !state.activityCache.has(`${sid}:${turn}`)) {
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
          const evs = inlineEvs || state.activityCache.get(`${sid}:${turn}`) || [];
          const cmdTotal = evs.filter((x: any) => x.kind === "command").length;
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

              const isErr = !!(resEv && resEv.kind === "err");
              const resBody = resEv ? resEv.body || "" : "";
              const rnl = resBody.indexOf("\n");
              const resHead = rnl >= 0 ? resBody.slice(0, rnl) : resBody;
              const resRest = rnl >= 0 ? resBody.slice(rnl + 1) : "";
              const cmdKey = `cmd-${sid}-${turn}-${i}`;
              const cmdOpen = state.openKeys.has(cmdKey) || (cmdTotal === 1 && !state.openKeys.has(`closed:${cmdKey}`));
              const preview = previewToolSummaryArg(cmdName, cmdArg, cmdBody);

              // Build subtle right-side result pill
              const badge = formatToolSummaryBadge(
                cmdName,
                cmdArg,
                cmdBody,
                resHead,
                resRest,
                isErr,
                preview,
                false
              );

              const inner = renderToolCardBody({
                cmdName,
                cmdArg,
                cmdBody,
                resHead,
                resRest,
                resBody,
                isErr,
                diffBody: diffEv && diffEv.body ? diffEv.body : "",
              });

              stepParts.push(`
                <details class="act-cmd" data-key="${cmdKey}"${cmdOpen ? " open" : ""}>
                  <summary class="act-cmd-head" title="Click to inspect tool call &amp; output">
                    <span class="step-dot ${isErr ? "err" : "ok"}"></span>
                    <span class="act-cmd-verb">${esc(cmdName)}</span>
                    ${preview.arg ? `<span class="act-cmd-arg" title="${esc(preview.title)}">${esc(preview.arg)}</span>` : ""}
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
    if (state.viewingSubagent) {
      return;
    }
    const blockKey = blockEl && blockEl.dataset ? blockEl.dataset.key : "";
    const entry = blockKey ? state.statusEntries.get(blockKey) : null;
    const getDetailEl = () => {
      let el = blockEl && blockEl.isConnected ? blockEl : null;
      if (!el && blockKey) {
        el = qs(`details.status-block[data-key="${CSS.escape(blockKey)}"]`);
      }
      return el && (qsel(el, ".sb-details") || qsel(el, ".sb-body"));
    };
    const detailEl = getDetailEl();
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
        cacheActivity(`${sid}:${t.turn}`, t.events || []);
      }
      // Mark any missing turn IDs empty so we don't re-fetch endlessly
      for (const mt of missing) {
        if (!state.activityCache.has(`${sid}:${mt}`)) {
          cacheActivity(`${sid}:${mt}`, []);
        }
      }
    } catch (e: any) {
      const liveEl = getDetailEl();
      if (liveEl) liveEl.innerHTML = `<div class="act-note is-err">${esc(e.message)}</div>`;
      return;
    } finally {
      missing.forEach((t) => state.activityLoading.delete(`${sid}:${t}`));
    }
    const liveEl = getDetailEl();
    if (liveEl && state.activeSession && state.activeSession.id === sid) {
      const fresh = blockKey ? state.statusEntries.get(blockKey) : entry;
      liveEl.innerHTML = renderActivityDetails(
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
    const allOpen = open && statusItems.every((it: any) => state.openKeys.has(it.entry.key));
    return `
      <details class="work-summary${totalErrors > 0 ? " has-err" : ""}" data-key="${summaryKey}"${open ? " open" : ""}>
        <summary class="work-summary-head">
          <span class="sb-chev" aria-hidden="true"></span>
          <span class="work-summary-title">${esc(title)}</span>
          ${metaParts.length ? `<span class="work-summary-meta">${metaParts.join(" · ")}</span>` : ""}
          <button type="button" class="work-expand-btn" data-work-toggle-all title="Expand or collapse all steps">${allOpen ? "Collapse all" : "Expand all"}</button>
        </summary>
        <div class="work-summary-body">${inner}</div>
      </details>`;
  }

