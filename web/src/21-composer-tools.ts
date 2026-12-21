// ---------------------------------------------------------------------------
  // @ workspace file mentions, image attachments, and composer hints
  // ---------------------------------------------------------------------------

  function hideMentionMenu() {
    state.mentionItems = [];
    state.mentionTokenStart = -1;
    if ($("mention-menu")) $("mention-menu").hidden = true;
  }

  // Matches an @tag at a token boundary, optionally quoted for paths with spaces.
  const MENTION_RE = /(^|[\s(\[{])@(?:"([^"\n]+)"|([^\s@]+))/g;

  // Split trailing sentence punctuation off an unquoted mention token.
  function splitMentionToken(raw: string): { path: string; suffix: string } {
    const m = String(raw || "").match(/[.,;:!?)\]}]+$/);
    if (!m) return { path: String(raw || ""), suffix: "" };
    return { path: String(raw).slice(0, -m[0].length), suffix: m[0] };
  }

  function mentionLooksLikePath(path: string): boolean {
    const p = String(path || "");
    if (!p) return false;
    if (/[\\/]/.test(p)) return true;
    if (/^[A-Za-z]:/.test(p)) return true;
    if (p === "." || p === "..") return true;
    if (/\.[A-Za-z0-9_+-]{1,10}$/.test(p)) return true;
    return state.workspaceFiles.some((f) => f === p);
  }

  // Normalize a path for the model: workspace-relative inside the workspace,
  // absolute (forward slashes) otherwise.
  function normalizeMentionPath(raw: string): string {
    const p = String(raw || "").replace(/\\/g, "/");
    if (!p || p === "~" || p.startsWith("~/")) return p;
    const rootRaw = String((state.status && state.status.root) || "").replace(/\\/g, "/");
    const root = rootRaw.replace(/\/+$/, "");
    const isAbs = /^[A-Za-z]:\//.test(p) || p.startsWith("/");
    const full = isAbs || !root ? p : `${root}/${p}`;
    const parts: string[] = [];
    for (const seg of full.split("/")) {
      if (!seg || seg === ".") continue;
      if (seg === "..") {
        if (parts.length) parts.pop();
        continue;
      }
      parts.push(seg);
    }
    let prefix = "";
    if (/^[A-Za-z]:$/.test(parts[0] || "")) prefix = parts.shift() + "/";
    else if (full.startsWith("/")) prefix = "/";
    const resolved = prefix + parts.join("/");
    const fold = (v: string) => (/^[A-Za-z]:/.test(v) ? v.toLowerCase() : v);
    if (root && (fold(resolved) === fold(root) || fold(resolved).startsWith(fold(root) + "/"))) {
      return resolved.slice(root.length + 1) || ".";
    }
    return resolved;
  }

  function normalizeMentionsForModel(text: string): string {
    return String(text || "").replace(MENTION_RE, (whole: string, pre: string, quoted: any, bare: any) => {
      const rawSrc = quoted != null ? quoted : bare;
      const { path, suffix } = quoted != null ? { path: rawSrc, suffix: "" } : splitMentionToken(rawSrc);
      if (!mentionLooksLikePath(path)) return whole;
      const norm = normalizeMentionPath(path);
      const needsQuote = quoted != null || /\s/.test(norm);
      return `${pre}${needsQuote ? `"${norm}"` : norm}${suffix}`;
    });
  }

  // Mirror overlay behind the textarea so @file tags read as highlighted chips.
  function mentionHighlightMarkup(value: string): string {
    let out = "";
    let last = 0;
    const re = new RegExp(MENTION_RE.source, "g");
    let m: RegExpExecArray | null;
    while ((m = re.exec(value)) !== null) {
      const start = m.index + m[1].length;
      const token = m[0].slice(m[1].length);
      if (start > last) out += esc(value.slice(last, start));
      out += `<span class="mention-hl">${esc(token)}</span>`;
      last = re.lastIndex;
    }
    out += esc(value.slice(last));
    return out;
  }

  function updateMentionHighlight() {
    const ta = $("composer-input");
    const layer = $("composer-mention-layer");
    if (!ta || !layer) return;
    if (state.composerFullscreen) {
      layer.innerHTML = "";
      return;
    }
    layer.innerHTML = mentionHighlightMarkup(String(ta.value || "")) + "\u200b";
    layer.style.transform = `translateY(${-ta.scrollTop}px)`;
  }

  function syncComposerHint() {
    const hint = $("composer-hint");
    if (!hint) return;
    const ta = $("composer-input");
    const hasText = !!(ta && String(ta.value || "").trim().length);
    hint.hidden = hasText || state.attachments.length > 0;
  }

  function renderComposerAttachments() {
    const box = $("composer-attachments");
    syncComposerHint();
    if (!box) return;
    if (!state.attachments.length) {
      box.hidden = true;
      box.innerHTML = "";
      return;
    }
    box.hidden = false;
    box.innerHTML = state.attachments
      .map(
        (a, i) => `
          <div class="composer-attachment" title="${esc(a.path)}">
            <img src="${esc(a.preview)}" alt="${esc(a.name)}">
            <span class="composer-attachment-name">${esc(a.name)}</span>
            <button type="button" class="composer-attachment-x" data-attachment-remove="${i}" title="Remove attachment">&times;</button>
          </div>`
      )
      .join("");
  }

  function clearComposerAttachments() {
    state.attachments = [];
    renderComposerAttachments();
    syncComposerSendState();
  }

  function restoreComposerAttachments(items: any[]) {
    state.attachments = items.slice();
    renderComposerAttachments();
    syncComposerSendState();
  }

  function composeComposerMessage(text: string): string {
    const body = normalizeMentionsForModel(String(text || "").trim());
    if (!state.attachments.length) return body;
    const paths = state.attachments.map((a) => a.path).join("\n");
    const block = `Attached images (inspect with &look):\n${paths}`;
    return body ? `${body}\n\n${block}` : block;
  }

  function readFileAsDataUrl(file: File): Promise<string> {
    return new Promise<string>((resolve, reject) => {
      const reader = new FileReader();
      reader.onload = () => resolve(String(reader.result || ""));
      reader.onerror = () => reject(reader.error || new Error("Could not read file"));
      reader.readAsDataURL(file);
    });
  }

  let attachmentUploads = 0;

  async function addImageFiles(files: FileList | File[] | null | undefined) {
    if (!files) return;
    const list: File[] = (Array.from(files as any) as File[]).filter((f: any) => {
      if (!f || !String(f.type || "").startsWith("image/")) return false;
      if (f.size > 2.5 * 1024 * 1024) {
        toast(`Image '${f.name}' is too large (max ~2.5 MB)`, "err");
        return false;
      }
      return true;
    });
    if (!list.length) return;
    attachmentUploads += list.length;
    if ($("btn-attach-image")) $("btn-attach-image").disabled = true;
    for (const f of list) {
      try {
        const data = await readFileAsDataUrl(f);
        const res = await api("/api/attachments", {
          method: "POST",
          body: { filename: f.name, mime: f.type, data },
        });
        state.attachments.push({
          path: res.path,
          name: res.name || f.name,
          preview: data,
          bytes: res.bytes,
        });
        renderComposerAttachments();
        syncComposerSendState();
      } catch (e: any) {
        toast(e.message || `Could not attach ${f.name}`, "err");
      } finally {
        attachmentUploads = Math.max(0, attachmentUploads - 1);
        if (attachmentUploads === 0 && $("btn-attach-image")) {
          $("btn-attach-image").disabled = false;
        }
      }
    }
  }

  async function ensureWorkspaceFiles(force = false) {
    const now = Date.now();
    if (!force && state.workspaceFiles.length && now - state.workspaceFilesAt < 5000) {
      return state.workspaceFiles;
    }
    try {
      const res = await api("/api/workspace/files");
      state.workspaceFiles = Array.isArray(res.files) ? res.files : [];
      state.workspaceFilesAt = Date.now();
    } catch (_: any) {
      state.workspaceFiles = [];
    }
    return state.workspaceFiles;
  }

  function mentionToken() {
    const ta = $("composer-input");
    if (!ta) return null;
    const value = String(ta.value || "");
    const cur = typeof ta.selectionStart === "number" ? ta.selectionStart : value.length;
    let start = cur;
    while (start > 0 && !/\s/.test(value[start - 1])) start--;
    if (start >= cur || value[start] !== "@") return null;
    let query = value.slice(start + 1, cur);
    if (/[\r\n]/.test(query)) return null;
    if (query.startsWith('"')) query = query.endsWith('"') && query.length > 1 ? query.slice(1, -1) : query.slice(1);
    return { value, cur, start, query };
  }

  function updateMentionMenu() {
    const tok = mentionToken();
    const menu = $("mention-menu");
    if (!tok || !menu) {
      hideMentionMenu();
      return;
    }
    const q = tok.query.toLowerCase();
    ensureWorkspaceFiles(false).then((files) => {
      const cur = mentionToken();
      if (!cur || cur.start !== tok.start || cur.query !== tok.query) return;
      const matches = files.filter((f) => !q || String(f).toLowerCase().includes(q)).slice(0, 12);
      // Arbitrary typed paths (absolute, ../outside, etc.) can be accepted verbatim.
      if (tok.query && !matches.includes(tok.query) && /[\\/]|^[A-Za-z]:|^\./.test(tok.query)) {
        matches.unshift(tok.query);
      }
      state.mentionItems = matches;
      state.mentionTokenStart = tok.start;
      if (!matches.length) {
        menu.hidden = true;
        return;
      }
      state.mentionIndex = Math.max(0, Math.min(state.mentionIndex, matches.length - 1));
      menu.innerHTML = matches
        .map(
          (f, i) => `
            <button type="button" class="slash-item ${i === state.mentionIndex ? "active" : ""}" data-mention="${esc(f)}">
              <span class="slash-name mention-file">@${esc(f)}</span>
              <span class="slash-hint">${files.includes(f) ? "tag workspace file" : "use typed path"}</span>
            </button>`
        )
        .join("");
      menu.hidden = false;
      qsa("[data-mention]", menu).forEach((b: any) => {
        b.addEventListener("mousedown", (e: any) => {
          e.preventDefault();
          applyMentionPath(b.dataset.mention);
        });
      });
    });
    if (!state.mentionItems.length) menu.hidden = true;
  }

  function applyMentionPath(path: string) {
    const ta = $("composer-input");
    if (!ta || !path) return;
    const value = String(ta.value || "");
    const cur = typeof ta.selectionStart === "number" ? ta.selectionStart : value.length;
    const start = state.mentionTokenStart >= 0 ? state.mentionTokenStart : cur;
    const wasQuoted = value[start + 1] === '"';
    const insertPath = wasQuoted || /\s/.test(path) ? `"${path}"` : path;
    const insert = `@${insertPath} `;
    ta.value = value.slice(0, start) + insert + value.slice(cur);
    const pos = start + insert.length;
    ta.selectionStart = ta.selectionEnd = pos;
    hideMentionMenu();
    ta.focus();
    updateMentionHighlight();
    syncComposerHeight();
    syncComposerSendState();
    updateColosseumArt();
  }

  function handleMentionMenuKey(e: any): boolean {
    const menu = $("mention-menu");
    if (!menu || menu.hidden || !state.mentionItems.length) return false;
    if (e.key === "ArrowDown") {
      e.preventDefault();
      state.mentionIndex = (state.mentionIndex + 1) % state.mentionItems.length;
      updateMentionMenu();
      return true;
    }
    if (e.key === "ArrowUp") {
      e.preventDefault();
      state.mentionIndex =
        (state.mentionIndex + state.mentionItems.length - 1) % state.mentionItems.length;
      updateMentionMenu();
      return true;
    }
    if (e.key === "Enter" || e.key === "Tab") {
      e.preventDefault();
      e.stopImmediatePropagation();
      applyMentionPath(state.mentionItems[state.mentionIndex]);
      return true;
    }
    if (e.key === "Escape") {
      e.preventDefault();
      hideMentionMenu();
      return true;
    }
    return false;
  }

  function onWorkspaceChangedForComposer() {
    state.workspaceFiles = [];
    state.workspaceFilesAt = 0;
    hideMentionMenu();
    clearComposerAttachments();
  }

  function initComposerTools() {
    const ta = $("composer-input");
    const fileInp = $("composer-image-input");
    const attachBtn = $("btn-attach-image");
    if (attachBtn && fileInp) {
      attachBtn.addEventListener("click", () => fileInp.click());
      fileInp.addEventListener("change", (e: any) => {
        addImageFiles(tgt(e).files);
        tgt(e).value = "";
      });
    }
    if ($("composer-attachments")) {
      $("composer-attachments").addEventListener("click", (e: any) => {
        const rm = tgt(e).closest("[data-attachment-remove]");
        if (!rm) return;
        const idx = Number(rm.dataset.attachmentRemove);
        if (idx >= 0 && idx < state.attachments.length) {
          state.attachments.splice(idx, 1);
          renderComposerAttachments();
          syncComposerSendState();
        }
      });
    }
    if (ta) {
      ta.addEventListener("input", () => {
        syncComposerHint();
        updateMentionHighlight();
        updateMentionMenu();
      });
      ta.addEventListener("click", () => updateMentionMenu());
      ta.addEventListener("keyup", () => updateMentionMenu());
      ta.addEventListener("scroll", () => updateMentionHighlight());
      ta.addEventListener("blur", () => setTimeout(() => hideMentionMenu(), 120));
      ta.addEventListener("paste", (e: any) => {
        const files = e.clipboardData && e.clipboardData.files;
        if (files && files.length) {
          const images = Array.from(files).filter((f: any) => String(f.type || "").startsWith("image/"));
          if (images.length) {
            e.preventDefault();
            addImageFiles(images as File[]);
          }
        }
      });
      ta.addEventListener("dragover", (e: any) => {
        if (e.dataTransfer && Array.from(e.dataTransfer.files || []).some((f: any) => String(f.type || "").startsWith("image/"))) {
          e.preventDefault();
          ta.classList.add("drop-images");
        }
      });
      ta.addEventListener("dragleave", () => ta.classList.remove("drop-images"));
      ta.addEventListener("drop", (e: any) => {
        ta.classList.remove("drop-images");
        const files = e.dataTransfer && e.dataTransfer.files;
        if (files && files.length) {
          const images = Array.from(files).filter((f: any) => String(f.type || "").startsWith("image/"));
          if (images.length) {
            e.preventDefault();
            addImageFiles(images as File[]);
          }
        }
      });
    }
    document.addEventListener("click", (e: any) => {
      const menu = $("mention-menu");
      if (menu && !menu.hidden && !menu.contains(tgt(e)) && tgt(e) !== $("composer-input")) {
        hideMentionMenu();
      }
    });
    renderComposerAttachments();
    syncComposerHint();
    updateMentionHighlight();
  }

  // Boot
  initEvents();
  refreshAll()
    .then(() => {
      connectSSE();
      loadUpdateStatus(false);
    })
    .catch((e: any) => {
      $("conn-dot").classList.add("offline");
      toast(`Failed to load workspace: ${e.message}`, "err");
    });