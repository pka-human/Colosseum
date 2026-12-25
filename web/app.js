"use strict";
(() => {
  "use strict";
  const state = {
    status: null,
    profile: null,
    sessions: [],
    activeSession: null,
    draftSession: false,
    themes: [],
    themesMeta: { themes_dir: "", workspace_themes_dir: "" },
    activeThemeIdx: 0,
    themeFilter: "all",
    themeQuery: "",
    packs: [],
    packsMeta: { packs_dir: "", workspace_packs_dir: "" },
    personas: [],
    personasMeta: { personas_dir: "", workspace_personas_dir: "" },
    skills: [],
    skillsMeta: { skills_dir: "", workspace_skills_dir: "" },
    editorKind: "pack",
    editorFullscreen: false,
    skillEditorFullscreen: false,
    skillEditorReadonly: false,
    skillAiOpen: false,
    skillAiBusy: false,
    skillAiHistory: [],
    skillAiPrevCode: null,
    skillAiPrevFn: null,
    skillAiAbort: null,
    skillAiTimer: null,
    skillAiLive: null,
    skillAiThinkOpen: false,
    skillAiPendingAsk: null,
    aiBuilderOpen: false,
    aiBuilderBusy: false,
    aiBuilderHistory: [],
    aiBuilderPrevCode: null,
    aiBuilderPrevFn: null,
    aiBuilderAbort: null,
    aiBuilderTimer: null,
    aiBuilderLive: null,
    aiBuilderThinkOpen: false,
    aiBuilderPendingAsk: null,
    mcpServers: [],
    mcpMeta: { user_path: "", workspace_path: "" },
    mcpToolsCache: /* @__PURE__ */ new Map(),
    providers: [],
    models: [],
    recentModels: [],
    modelsForProvider: "",
    provFormModels: [],
    provModelsLoading: false,
    provModelsError: "",
    provModelFetchTimer: null,
    provSnapshot: null,
    routingSnapshot: null,
    pendingLeaveAction: null,
    wsBrowsePath: "",
    wsBrowseParent: "",
    wsBrowseHome: "",
    liveTools: [],
    streamSay: "",
    streamReasoning: "",
    queueLen: 0,
    queuedText: "",
    loadSessionSeq: 0,
    sseStreamSeq: 0,
    view: "chat",
    builtinLocked: false,
    justAddedSessionId: null,
    sse: null,
    snippetTab: "curl",
    editingPackName: null,
    editingMcpName: null,
    editingThemeId: null,
    openKeys: /* @__PURE__ */ new Set(),
    activityCache: /* @__PURE__ */ new Map(),
    activityLoading: /* @__PURE__ */ new Set(),
    statusEntries: /* @__PURE__ */ new Map(),
    liveStepOpen: false,
    liveThinkOpen: false,
    stick: true,
    busySince: 0,
    busyTimer: null,
    lastSseAt: 0,
    lastReconcileAt: 0,
    reconciling: false,
    wasOffline: false,
    bootId: "",
    updateInfo: null,
    updateModalShown: false,
    restartingForUpdate: false,
    sidebarCollapsed: localStorage.getItem("colo.sidebarCollapsed") === "1",
    studioTab: localStorage.getItem("colo.studioTab") || "packs",
    composerFullscreen: false,
    slashIndex: 0,
    slashMatches: [],
    mentionItems: [],
    mentionIndex: 0,
    mentionTokenStart: -1,
    workspaceFiles: [],
    workspaceFilesAt: 0,
    attachments: [],
    diffFiles: [],
    btwOpen: false,
    btwBusy: false,
    btwHistory: [],
    btwAbort: null
  };
  const $ = (id) => document.getElementById(id);
  const qs = (sel, root = document) => root.querySelector(sel);
  const qsa = (sel, root = document) => Array.from(root.querySelectorAll(sel));
  const tgt = (e) => e.target;
  const qsel = (root, sel) => root.querySelector(sel);
  const qselAll = (root, sel) => Array.from(root.querySelectorAll(sel));
  const esc = (s) => String(s ?? "").replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");
  function toast(msg, kind = "ok") {
    const stack = $("toast-stack");
    const el = document.createElement("div");
    el.className = `toast ${kind}`;
    el.textContent = msg;
    el.title = "Click to dismiss";
    el.addEventListener("click", () => el.remove());
    stack.appendChild(el);
    setTimeout(() => el.remove(), 3400);
  }
  const uiSelectCloseFns = [];
  function closeAllUiSelects() {
    uiSelectCloseFns.forEach((fn) => fn());
  }
  function enhanceSelect(sel) {
    if (!sel || sel.dataset.uiSelect) return;
    sel.dataset.uiSelect = "1";
    const wrap = document.createElement("div");
    wrap.className = "ui-select" + (sel.classList.contains("field-input") ? " ui-select-field" : "");
    sel.parentNode.insertBefore(wrap, sel);
    wrap.appendChild(sel);
    sel.classList.add("ui-select-native");
    sel.setAttribute("tabindex", "-1");
    wrap.insertAdjacentHTML(
      "beforeend",
      `<button type="button" class="ui-select-btn" aria-haspopup="listbox" aria-expanded="false">
         <span class="ui-select-label"></span>
         <svg class="ui-select-caret" viewBox="0 0 24 24" width="11" height="11" fill="none" stroke="currentColor" stroke-width="2.2" aria-hidden="true"><path d="m6 9 6 6 6-6"/></svg>
       </button>
       <div class="ui-select-menu" role="listbox" hidden></div>`
    );
    const btn = qsel(wrap, ".ui-select-btn");
    const menu = qsel(wrap, ".ui-select-menu");
    const label = qsel(wrap, ".ui-select-label");
    const syncLabel = () => {
      const opt = sel.selectedOptions && sel.selectedOptions[0];
      label.textContent = opt ? opt.textContent : "";
      btn.disabled = sel.disabled;
    };
    const closeMenu = () => {
      menu.hidden = true;
      btn.setAttribute("aria-expanded", "false");
      menu.classList.remove("floating");
      menu.style.top = "";
      menu.style.left = "";
      menu.style.maxHeight = "";
      menu.style.width = "";
      menu.style.minWidth = "";
    };
    const rebuild = () => {
      menu.innerHTML = "";
      Array.from(sel.options).forEach((opt) => {
        const item = document.createElement("button");
        item.type = "button";
        item.className = "ui-select-opt" + (opt.selected ? " active" : "");
        item.setAttribute("role", "option");
        item.textContent = opt.textContent;
        item.disabled = opt.disabled;
        item.addEventListener("click", () => {
          sel.value = opt.value;
          sel.dispatchEvent(new Event("change", { bubbles: true }));
          sel.dispatchEvent(new Event("input", { bubbles: true }));
          syncLabel();
          closeMenu();
        });
        menu.appendChild(item);
      });
    };
    const positionMenu = () => {
      const margin = 8;
      const gap = 6;
      const maxH = 280;
      const r = btn.getBoundingClientRect();
      const vw = document.documentElement.clientWidth || window.innerWidth;
      const vh = window.innerHeight;
      const maxW = Math.max(120, vw - margin * 2);
      const isField = wrap.classList.contains("ui-select-field");
      menu.classList.add("floating");
      menu.style.maxHeight = "";
      menu.style.width = "";
      menu.style.minWidth = "";
      if (isField) {
        const targetW = Math.min(Math.ceil(r.width), maxW);
        menu.style.width = `${targetW}px`;
        menu.style.minWidth = `${targetW}px`;
      } else {
        menu.style.minWidth = `${Math.min(Math.max(170, Math.ceil(r.width)), maxW)}px`;
        if (menu.offsetWidth > maxW) {
          menu.style.width = `${maxW}px`;
          menu.style.minWidth = "0";
        }
      }
      const mw = Math.min(menu.offsetWidth, maxW);
      const mh = Math.min(menu.offsetHeight, maxH);
      const spaceAbove = r.top - gap - margin;
      const spaceBelow = vh - r.bottom - gap - margin;
      const openUp = spaceBelow < mh && spaceAbove > spaceBelow;
      const avail = Math.max(48, openUp ? spaceAbove : spaceBelow);
      menu.style.maxHeight = `${Math.min(maxH, avail)}px`;
      const h = Math.min(mh, avail);
      menu.style.top = openUp ? `${Math.max(margin, r.top - gap - h)}px` : `${r.bottom + gap}px`;
      menu.style.left = `${Math.max(margin, Math.min(r.left, vw - margin - mw))}px`;
    };
    uiSelectCloseFns.push(closeMenu);
    btn.addEventListener("click", (e) => {
      e.preventDefault();
      e.stopPropagation();
      if (!menu.hidden) {
        closeMenu();
        return;
      }
      closeAllUiSelects();
      if (typeof closeProviderPopover === "function") closeProviderPopover();
      rebuild();
      menu.hidden = false;
      btn.setAttribute("aria-expanded", "true");
      positionMenu();
    });
    const closeOnViewportChange = () => {
      if (!menu.hidden) closeMenu();
    };
    window.addEventListener("resize", closeOnViewportChange);
    window.addEventListener("scroll", closeOnViewportChange, true);
    document.addEventListener("click", (e) => {
      if (!wrap.contains(tgt(e))) closeMenu();
    });
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape" && !menu.hidden) closeMenu();
    });
    sel.addEventListener("change", syncLabel);
    new MutationObserver(syncLabel).observe(sel, { childList: true, subtree: true, attributes: true });
    const desc = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, "value");
    Object.defineProperty(sel, "value", {
      configurable: true,
      get() {
        return desc.get.call(sel);
      },
      set(v) {
        desc.set.call(sel, v);
        syncLabel();
      }
    });
    syncLabel();
  }
  let uiDialogResolve = null;
  function uiDialogOpen(opts = {}) {
    return new Promise((resolve) => {
      uiDialogResolve = resolve;
      $("ui-dialog-title").textContent = opts.title || (opts.input ? "Edit" : "Confirm");
      $("ui-dialog-msg").textContent = opts.message || "";
      const inp = $("ui-dialog-input");
      inp.hidden = !opts.input;
      inp.value = opts.value || "";
      inp.placeholder = opts.placeholder || "";
      const ok = $("ui-dialog-ok");
      ok.textContent = opts.okLabel || "OK";
      ok.className = opts.danger ? "btn-danger" : "btn-primary";
      $("ui-dialog").hidden = false;
      requestAnimationFrame(() => (opts.input ? inp : ok).focus());
    });
  }
  function uiDialogFinish(result) {
    const resolve = uiDialogResolve;
    uiDialogResolve = null;
    $("ui-dialog").hidden = true;
    if (resolve) resolve(result);
  }
  function uiConfirm(message, opts = {}) {
    return uiDialogOpen({ message, ...opts });
  }
  function uiPrompt(title, value, opts = {}) {
    return uiDialogOpen({ title, value, input: true, okLabel: "Save", ...opts });
  }
  function setDockPane(pane, open) {
    if (!pane) return;
    const anyPane = pane;
    if (anyPane._dockTimer) {
      clearTimeout(anyPane._dockTimer);
      anyPane._dockTimer = 0;
    }
    if (open) {
      const wasHidden = !!pane.hidden;
      pane.hidden = false;
      if (wasHidden || pane.classList.contains("dock-collapsed")) {
        pane.classList.add("dock-collapsed");
        void pane.offsetWidth;
        requestAnimationFrame(() => pane.classList.remove("dock-collapsed"));
      }
    } else {
      if (pane.hidden) return;
      pane.classList.add("dock-collapsed");
      anyPane._dockTimer = setTimeout(() => {
        anyPane._dockTimer = 0;
        if (pane.classList.contains("dock-collapsed")) pane.hidden = true;
      }, 240);
    }
  }
  function syncComposerHeight() {
    const ta = $("composer-input");
    if (!ta) return;
    if (state.composerFullscreen) {
      ta.style.height = "";
      return;
    }
    ta.style.height = "auto";
    ta.style.height = Math.min(ta.scrollHeight, 200) + "px";
  }
  async function copyText(text) {
    const str = String(text ?? "");
    if (navigator.clipboard && window.isSecureContext) {
      try {
        await navigator.clipboard.writeText(str);
        return true;
      } catch (_) {
      }
    }
    try {
      const ta = document.createElement("textarea");
      ta.value = str;
      ta.setAttribute("readonly", "");
      ta.style.cssText = "position:fixed;top:-9999px;left:-9999px;opacity:0";
      document.body.appendChild(ta);
      ta.select();
      ta.setSelectionRange(0, str.length);
      const ok = document.execCommand("copy");
      ta.remove();
      return ok;
    } catch (_) {
      return false;
    }
  }
  async function api(path, opts = {}) {
    const headers = Object.assign({}, opts.headers || {});
    if (opts.body && !headers["Content-Type"]) {
      headers["Content-Type"] = "application/json";
    }
    const res = await fetch(path, {
      method: opts.method || "GET",
      headers,
      body: opts.body ? typeof opts.body === "string" ? opts.body : JSON.stringify(opts.body) : void 0
    });
    const ct = res.headers.get("content-type") || "";
    const data = ct.includes("application/json") ? await res.json() : await res.text();
    if (!res.ok) {
      const msg = data && data.error || typeof data === "string" && data || `HTTP ${res.status}`;
      throw new Error(msg);
    }
    return data;
  }
  const ICON_COPY = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><rect x="9" y="9" width="12" height="12" rx="2"/><path d="M5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1"/></svg>`;
  const ICON_CHECK = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M20 6 9 17l-5-5"/></svg>`;
  const ICON_UNDO = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M9 14 4 9l5-5"/><path d="M4 9h11a5 5 0 0 1 0 10h-4"/></svg>`;
  const ICON_REDO = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="m15 14 5-5-5-5"/><path d="M20 9H9a5 5 0 0 0 0 10h4"/></svg>`;
  function detectCodeLang(langOrPath) {
    if (!langOrPath) return "code";
    let s = String(langOrPath).trim().toLowerCase();
    s = s.replace(/:\d+(?:-\d+)?$/, "");
    const base = s.split(/[\\/]/).pop();
    if (base === "dockerfile") return "sh";
    if (base === "makefile" || base === "cmakelists.txt") return "sh";
    const dot = base.lastIndexOf(".");
    const key = dot > 0 ? base.slice(dot + 1) : base;
    if (["c", "h", "cpp", "cc", "cxx", "hpp", "hh", "objc", "m", "mm", "java", "cs", "kt", "swift", "zig"].includes(key)) return "c";
    if (["js", "jsx", "ts", "tsx", "mjs", "cjs", "javascript", "typescript"].includes(key)) return "js";
    if (["py", "pyw", "python"].includes(key)) return "py";
    if (["rs", "rust"].includes(key)) return "rust";
    if (["go", "golang"].includes(key)) return "go";
    if (["lua"].includes(key)) return "lua";
    if (["sh", "bash", "zsh", "fish", "shell", "ps1", "powershell", "cmd", "bat", "cmake", "make"].includes(key)) return "sh";
    if (["json", "jsonc", "jsonl"].includes(key)) return "json";
    if (["html", "htm", "xml", "svg", "xhtml"].includes(key)) return "html";
    if (["css", "scss", "sass", "less"].includes(key)) return "css";
    if (["sql", "sqlite"].includes(key)) return "sql";
    if (["ini", "cfg", "conf", "toml", "yaml", "yml", "env", "properties"].includes(key)) return "ini";
    if (["diff", "patch"].includes(key)) return "diff";
    if (["md", "markdown"].includes(key)) return "md";
    if (["txt", "text", "plain", "log", "out"].includes(key)) return "plain";
    return "code";
  }
  function highlightHtmlXml(code) {
    const re = /(<!--[\s\S]*?-->)|(<\/?[A-Za-z_][\w:-]*)|(\/?>)|(\s[A-Za-z_:][\w:.-]*(?=\s*=))|("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')/g;
    let out = "";
    let last = 0;
    let m;
    while ((m = re.exec(code)) !== null) {
      if (m.index > last) out += esc(code.slice(last, m.index));
      if (m[1]) out += `<span class="tok-com">${esc(m[1])}</span>`;
      else if (m[2] || m[3]) out += `<span class="tok-tag">${esc(m[2] || m[3])}</span>`;
      else if (m[4]) out += `<span class="tok-attr">${esc(m[4])}</span>`;
      else if (m[5]) out += `<span class="tok-str">${esc(m[5])}</span>`;
      last = re.lastIndex;
    }
    if (last < code.length) out += esc(code.slice(last));
    return out;
  }
  function highlightJson(code) {
    const re = /(\/\/[^\n]*|\/\*[\s\S]*?\*\/)|("(?:\\.|[^"\\])*"(?=\s*:))|("(?:\\.|[^"\\])*")|(\b(?:true|false|null)\b)|(-?\b\d+(?:\.\d+)?(?:[eE][+-]?\d+)?\b)/g;
    let out = "";
    let last = 0;
    let m;
    while ((m = re.exec(code)) !== null) {
      if (m.index > last) out += esc(code.slice(last, m.index));
      if (m[1]) out += `<span class="tok-com">${esc(m[1])}</span>`;
      else if (m[2]) out += `<span class="tok-fn">${esc(m[2])}</span>`;
      else if (m[3]) out += `<span class="tok-str">${esc(m[3])}</span>`;
      else if (m[4]) out += `<span class="tok-kw">${esc(m[4])}</span>`;
      else if (m[5]) out += `<span class="tok-num">${esc(m[5])}</span>`;
      last = re.lastIndex;
    }
    if (last < code.length) out += esc(code.slice(last));
    return out;
  }
  function highlightCss(code) {
    const re = /(\/\*[\s\S]*?\*\/)|("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')|(@[A-Za-z-]+)|(--[A-Za-z0-9_-]+)|([A-Za-z-]+(?=\s*:))|(#[0-9a-fA-F]{3,8}\b|\b\d+(?:\.\d+)?(?:px|em|rem|%|vh|vw|s|ms|deg|fr)?\b)/g;
    let out = "";
    let last = 0;
    let m;
    while ((m = re.exec(code)) !== null) {
      if (m.index > last) out += esc(code.slice(last, m.index));
      if (m[1]) out += `<span class="tok-com">${esc(m[1])}</span>`;
      else if (m[2]) out += `<span class="tok-str">${esc(m[2])}</span>`;
      else if (m[3]) out += `<span class="tok-kw">${esc(m[3])}</span>`;
      else if (m[4]) out += `<span class="tok-typ">${esc(m[4])}</span>`;
      else if (m[5]) out += `<span class="tok-fn">${esc(m[5])}</span>`;
      else if (m[6]) out += `<span class="tok-num">${esc(m[6])}</span>`;
      last = re.lastIndex;
    }
    if (last < code.length) out += esc(code.slice(last));
    return out;
  }
  function highlightIniYaml(code) {
    return code.split("\n").map((ln) => {
      if (/^\s*[#;]/.test(ln)) return `<span class="tok-com">${esc(ln)}</span>`;
      if (/^\s*\[[^\]]+\]\s*$/.test(ln)) return `<span class="tok-typ">${esc(ln)}</span>`;
      const kv = ln.match(/^(\s*[\w.-]+)(\s*[:=]\s*)(.*)$/);
      if (kv) {
        const val = kv[3];
        let vHtml = esc(val);
        if (/^(true|false|yes|no|null|on|off)$/i.test(val.trim())) {
          vHtml = `<span class="tok-kw">${esc(val)}</span>`;
        } else if (/^-?\d+(?:\.\d+)?$/.test(val.trim())) {
          vHtml = `<span class="tok-num">${esc(val)}</span>`;
        } else if (val.trim()) {
          vHtml = `<span class="tok-str">${esc(val)}</span>`;
        }
        return `<span class="tok-fn">${esc(kv[1])}</span>${esc(kv[2])}${vHtml}`;
      }
      return esc(ln);
    }).join("\n");
  }
  function highlightMdInline(text) {
    const re = /(`[^`\n]+`)|(\[[^\]\n]+\]\([^)\n]+\))|(\*\*[^*\n]+\*\*|__[^_\n]+__)|(\*[^*\n]+\*)|((?:^|\s)&[a-z_][a-z0-9_-]*)/g;
    let out = "";
    let last = 0;
    let m;
    while ((m = re.exec(text)) !== null) {
      if (m.index > last) out += esc(text.slice(last, m.index));
      if (m[1]) {
        out += `<span class="tok-str">${esc(m[1])}</span>`;
      } else if (m[2]) {
        const lm = m[2].match(/^(\[)([^\]]+)(\]\()([^)]+)(\))$/);
        if (lm) {
          out += `${esc(lm[1])}<span class="tok-fn">${esc(lm[2])}</span>${esc(lm[3])}<span class="tok-attr">${esc(lm[4])}</span>${esc(lm[5])}`;
        } else {
          out += `<span class="tok-fn">${esc(m[2])}</span>`;
        }
      } else if (m[3]) {
        out += `<span class="tok-typ">${esc(m[3])}</span>`;
      } else if (m[4]) {
        out += `<span class="tok-attr">${esc(m[4])}</span>`;
      } else if (m[5]) {
        const lead = m[5].startsWith("&") ? "" : m[5][0];
        const cmd = lead ? m[5].slice(1) : m[5];
        out += `${esc(lead)}<span class="tok-cmd">${esc(cmd)}</span>`;
      }
      last = re.lastIndex;
      if (m[0].length === 0) re.lastIndex++;
    }
    if (last < text.length) out += esc(text.slice(last));
    return out;
  }
  function highlightMarkdown(code) {
    const lines = String(code ?? "").split("\n");
    const out = [];
    let inFrontmatter = false;
    let inFence = false;
    let fenceLang = "";
    let fenceBuf = [];
    const flushFence = () => {
      if (!fenceBuf.length) return;
      const body = fenceBuf.join("\n");
      const hl = fenceLang ? highlightCode(body, fenceLang) : `<span class="tok-str">${esc(body)}</span>`;
      out.push(...splitHighlightedLines(hl));
      fenceBuf = [];
    };
    for (let i = 0; i < lines.length; i++) {
      const ln = lines[i];
      if (i === 0 && /^---\s*$/.test(ln)) {
        inFrontmatter = true;
        out.push(`<span class="tok-kw">${esc(ln)}</span>`);
        continue;
      }
      if (inFrontmatter) {
        if (/^(---|\.\.\.)\s*$/.test(ln)) {
          inFrontmatter = false;
          out.push(`<span class="tok-kw">${esc(ln)}</span>`);
        } else if (/^\s*#/.test(ln)) {
          out.push(`<span class="tok-com">${esc(ln)}</span>`);
        } else {
          const kv = ln.match(/^(\s*[\w.-]+)(\s*:\s*)(.*)$/);
          if (kv) {
            const val = kv[3];
            let vHtml = esc(val);
            if (/^[|>][-+]?\s*$/.test(val.trim())) {
              vHtml = `<span class="tok-kw">${esc(val)}</span>`;
            } else if (/^(true|false|yes|no|null)$/i.test(val.trim())) {
              vHtml = `<span class="tok-kw">${esc(val)}</span>`;
            } else if (/^-?\d+(?:\.\d+)?$/.test(val.trim())) {
              vHtml = `<span class="tok-num">${esc(val)}</span>`;
            } else if (val.trim()) {
              vHtml = `<span class="tok-str">${esc(val)}</span>`;
            }
            out.push(`<span class="tok-fn">${esc(kv[1])}</span>${esc(kv[2])}${vHtml}`);
          } else {
            out.push(`<span class="tok-str">${esc(ln)}</span>`);
          }
        }
        continue;
      }
      const fm = ln.match(/^(\s*```+|~~~+)(.*)$/);
      if (fm) {
        if (!inFence) {
          inFence = true;
          fenceLang = (fm[2] || "").trim().split(/\s+/)[0] || "";
          fenceBuf = [];
          out.push(`<span class="tok-kw">${esc(fm[1])}</span><span class="tok-typ">${esc(fm[2])}</span>`);
        } else {
          flushFence();
          inFence = false;
          fenceLang = "";
          out.push(`<span class="tok-kw">${esc(ln)}</span>`);
        }
        continue;
      }
      if (inFence) {
        fenceBuf.push(ln);
        continue;
      }
      const hm = ln.match(/^(\s*#{1,6})(\s+.*)$/);
      if (hm) {
        out.push(`<span class="tok-kw">${esc(hm[1])}</span><span class="tok-typ">${esc(hm[2])}</span>`);
        continue;
      }
      if (/^\s*([-*_])(?:\s*\1){2,}\s*$/.test(ln)) {
        out.push(`<span class="tok-com">${esc(ln)}</span>`);
        continue;
      }
      const qm = ln.match(/^(\s*>\s?)(.*)$/);
      if (qm) {
        out.push(`<span class="tok-kw">${esc(qm[1])}</span><span class="tok-com">${highlightMdInline(qm[2])}</span>`);
        continue;
      }
      const lm = ln.match(/^(\s*(?:[-*+]|\d+\.)\s+)(\[[ xX~]\]\s+)?(.*)$/);
      if (lm) {
        const chk = lm[2] ? `<span class="tok-num">${esc(lm[2])}</span>` : "";
        out.push(`<span class="tok-kw">${esc(lm[1])}</span>${chk}${highlightMdInline(lm[3])}`);
        continue;
      }
      out.push(highlightMdInline(ln));
    }
    if (inFence) flushFence();
    return out.join("\n");
  }
  function highlightCode(code, langOrPath) {
    const src = String(code ?? "");
    if (!src) return "";
    const lang = detectCodeLang(langOrPath);
    if (lang === "plain") return esc(src);
    if (lang === "html") return highlightHtmlXml(src);
    if (lang === "json") return highlightJson(src);
    if (lang === "css") return highlightCss(src);
    if (lang === "ini") return highlightIniYaml(src);
    if (lang === "md") return highlightMarkdown(src);
    if (lang === "diff") {
      return src.split("\n").map((ln) => {
        if (ln.startsWith("+") && !ln.startsWith("+++")) return `<span class="tok-str">${esc(ln)}</span>`;
        if (ln.startsWith("-") && !ln.startsWith("---")) return `<span class="tok-err">${esc(ln)}</span>`;
        if (ln.startsWith("@@") || ln.startsWith("diff ")) return `<span class="tok-typ">${esc(ln)}</span>`;
        return esc(ln);
      }).join("\n");
    }
    const commentRe = lang === "lua" ? "--\\[\\[[\\s\\S]*?\\]\\]|--[^\\n]*" : lang === "sql" ? "--[^\\n]*|/\\*[\\s\\S]*?\\*/" : lang === "py" || lang === "sh" ? "#[^\\n]*" : lang === "c" ? "//[^\\n]*|/\\*[\\s\\S]*?\\*/" : "//[^\\n]*|#[^\\n]*|/\\*[\\s\\S]*?\\*/";
    const prepRe = lang === "c" ? "|(^\\s*#[a-z]+\\b)" : "|(^&[a-z]+\\b)";
    const re = new RegExp(
      `(${commentRe})|("(?:\\\\.|[^"\\\\\\n])*"|'(?:\\\\.|[^'\\\\\\n])*'|\`(?:\\\\.|[^\`\\\\])*\`)${prepRe}|(\\b(?:async|await|def|class|import|from|if|else|elseif|elif|elsif|for|while|loop|repeat|until|return|raise|throw|try|catch|finally|assert|in|not|and|or|with|as|int|long|short|unsigned|signed|double|float|bool|char|const|constexpr|void|static|extern|inline|typedef|struct|enum|union|sizeof|typeof|auto|let|var|function|export|default|new|delete|this|self|super|fn|pub|mod|use|impl|trait|match|where|case|switch|break|continue|do|then|fi|esac|done|end|local|select|from|join|left|right|inner|outer|on|group|order|by|having|limit|insert|into|values|update|set|create|table|drop|alter|distinct|package|chan|go|defer|range|interface|map|True|False|None|true|false|null|nil|nullptr|NULL|undefined)\\b)|(\\b(?:0x[0-9a-fA-F]+|0b[01]+|[0-9]+(?:\\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)\\b)|(\\b[A-Za-z_]\\w*(?=\\s*\\())|(\\b[A-Z][A-Za-z_0-9]*\\b)`,
      "gm"
    );
    let out = "";
    let last = 0;
    let m;
    while ((m = re.exec(src)) !== null) {
      if (m.index > last) out += esc(src.slice(last, m.index));
      if (m[1]) out += `<span class="tok-com">${esc(m[1])}</span>`;
      else if (m[2]) out += `<span class="tok-str">${esc(m[2])}</span>`;
      else if (m[3]) out += `<span class="tok-cmd">${esc(m[3])}</span>`;
      else if (m[4]) out += `<span class="tok-kw">${esc(m[4])}</span>`;
      else if (m[5]) out += `<span class="tok-num">${esc(m[5])}</span>`;
      else if (m[6]) out += `<span class="tok-fn">${esc(m[6])}</span>`;
      else if (m[7]) out += `<span class="tok-typ">${esc(m[7])}</span>`;
      last = re.lastIndex;
      if (m[0].length === 0) {
        re.lastIndex++;
      }
    }
    if (last < src.length) out += esc(src.slice(last));
    return out;
  }
  function splitHighlightedLines(highlightedHtml) {
    const rawLines = highlightedHtml.split("\n");
    const out = [];
    let openTag = "";
    for (const ln of rawLines) {
      let cur = openTag + ln;
      const re = /<span class="([^"]+)">|<\/span>/g;
      let m;
      let nextOpen = openTag;
      while ((m = re.exec(ln)) !== null) {
        nextOpen = m[1] ? `<span class="${m[1]}">` : "";
      }
      if (nextOpen) cur += "</span>";
      out.push(cur);
      openTag = nextOpen;
    }
    return out;
  }
  function renderCodeViewer(code, langOrPath, opts = {}) {
    const lines = String(code ?? "").split("\n");
    if (lines.length > 1 && lines[lines.length - 1] === "") lines.pop();
    const startNum = opts.startLine || 1;
    const nums = opts.lineNumbers || null;
    const showNums = opts.numbered !== false;
    const htmlLines = splitHighlightedLines(highlightCode(lines.join("\n"), langOrPath));
    if (!showNums) {
      return `<pre class="act-code${opts.cls ? ` ${opts.cls}` : ""}">${htmlLines.join("\n")}</pre>`;
    }
    const rows = htmlLines.map((hl, idx) => {
      const lnNum = nums ? nums[idx] ?? "" : String(startNum + idx);
      return `<div class="code-row"><span class="code-ln">${esc(lnNum)}</span><span class="code-tx">${hl || " "}</span></div>`;
    }).join("");
    return `<div class="act-code code-numbered${opts.cls ? ` ${opts.cls}` : ""}">${rows}</div>`;
  }
  function renderReadOutput(text, filePath) {
    const lines = String(text || "").split("\n");
    const numberedCount = lines.filter((l) => /^\d+\t/.test(l)).length;
    if (numberedCount >= Math.max(1, Math.floor(lines.length * 0.5))) {
      const nums = [];
      const codeLines = [];
      for (const l of lines) {
        const m = l.match(/^(\d+)\t(.*)$/);
        if (m) {
          nums.push(m[1]);
          codeLines.push(m[2]);
        } else {
          nums.push("");
          codeLines.push(l);
        }
      }
      return renderCodeViewer(codeLines.join("\n"), filePath, { numbered: true, lineNumbers: nums });
    }
    return renderCodeViewer(text, "plain", { numbered: true });
  }
  function sanitizeHref(url) {
    const u = String(url || "").trim();
    if (/^(https?:\/\/|mailto:|#|\/)/i.test(u)) return u;
    return "";
  }
  function sanitizeImgSrc(url) {
    const u = String(url || "").trim();
    if (/^(https?:\/\/|data:image\/(png|jpeg|jpg|gif|webp|svg\+xml);base64,|\/)/i.test(u)) return u;
    return "";
  }
  function splitTableRowCells(row) {
    let s = row.trim();
    if (s.startsWith("|")) s = s.slice(1);
    if (s.endsWith("|") && !s.endsWith("\\|")) s = s.slice(0, -1);
    const out = [];
    let cur = "";
    let inCode = false;
    for (let i = 0; i < s.length; i++) {
      const ch = s[i];
      if (ch === "\\" && s[i + 1] === "|") {
        cur += "|";
        i++;
      } else if (ch === "`") {
        inCode = !inCode;
        cur += ch;
      } else if (ch === "|" && !inCode) {
        out.push(cur.trim());
        cur = "";
      } else {
        cur += ch;
      }
    }
    out.push(cur.trim());
    return out;
  }
  function renderInline(text) {
    const slots = [];
    const stash = (html) => {
      slots.push(html);
      return `\0${slots.length - 1}\0`;
    };
    let s = String(text ?? "");
    s = s.replace(/``([\s\S]+?)``/g, (_, c) => stash(`<code>${esc(c.trim())}</code>`));
    s = s.replace(/`([^`\n]+)`/g, (_, c) => stash(`<code>${esc(c)}</code>`));
    s = s.replace(/\\([\\`*_{}[\]()#+\-.!|~>])/g, (_, ch) => stash(esc(ch)));
    s = s.replace(/!\[([^\]]*)\]\(([^)\s]+(?:\([^)\s]*\)[^)\s]*)*)(?:\s+"([^"]*)")?\)/g, (_, alt, url, title) => {
      const safe = sanitizeImgSrc(url);
      if (!safe) return esc(alt || url);
      return stash(
        `<img class="md-img" src="${esc(safe)}" alt="${esc(alt)}"${title ? ` title="${esc(title)}"` : ""} loading="lazy">`
      );
    });
    s = s.replace(/\[([^\]]+)\]\(([^)\s]+(?:\([^)\s]*\)[^)\s]*)*)(?:\s+"([^"]*)")?\)/g, (_, label, url, title) => {
      const safe = sanitizeHref(url);
      if (!safe) return esc(label);
      const ext = /^https?:\/\//i.test(safe) ? ' target="_blank" rel="noopener"' : "";
      return stash(
        `<a href="${esc(safe)}"${ext}${title ? ` title="${esc(title)}"` : ""}>${renderInline(label)}</a>`
      );
    });
    s = s.replace(
      /<(https?:\/\/[^\s<>]+)>/g,
      (_, url) => stash(`<a href="${esc(url)}" target="_blank" rel="noopener">${esc(url)}</a>`)
    );
    s = s.replace(/(^|[\s(\[{])@(?:"([^"\n]+)"|([^\s@<>]+))/g, (_whole, pre, quoted, bare) => {
      const token = quoted != null ? `@"${quoted}"` : `@${bare}`;
      return pre + stash(`<span class="md-mention">${esc(token)}</span>`);
    });
    s = esc(s);
    s = s.replace(/\*\*\*([^*\n]+)\*\*\*/g, "<strong><em>$1</em></strong>");
    s = s.replace(/(^|[^\w])___([^_\n]+)___(?!\w)/g, "$1<strong><em>$2</em></strong>");
    s = s.replace(/\*\*([^*\n]+(?:\*(?!\*)[^*\n]*)*)\*\*/g, "<strong>$1</strong>");
    s = s.replace(/(^|[^\w])__([^_\n]+)__(?!\w)/g, "$1<strong>$2</strong>");
    s = s.replace(/(^|[^*\w])\*([^*\n]+)\*(?!\w)/g, "$1<em>$2</em>");
    s = s.replace(/(^|[^\w])_([^_\n]+)_(?!\w)/g, "$1<em>$2</em>");
    s = s.replace(/~~([^~\n]+)~~/g, "<del>$1</del>");
    s = s.replace(/(^|[\s(])(https?:\/\/[^\s<)]+[^\s<).,;:!?'"])/g, '$1<a href="$2" target="_blank" rel="noopener">$2</a>');
    s = s.replace(/\u0000(\d+)\u0000/g, (_, i) => slots[Number(i)]);
    return s;
  }
  function renderTable(rows) {
    const head = splitTableRowCells(rows[0]);
    const sep = splitTableRowCells(rows[1]);
    const aligns = sep.map((c) => {
      const t = c.trim();
      const l = t.startsWith(":");
      const r = t.endsWith(":");
      if (l && r) return "center";
      if (r) return "right";
      return "left";
    });
    const body = rows.slice(2).map(splitTableRowCells);
    const thHtml = head.map((h, i) => `<th style="text-align:${aligns[i] || "left"}">${renderInline(h)}</th>`).join("");
    const tbHtml = body.map(
      (r) => `<tr>${head.map((_, i) => `<td style="text-align:${aligns[i] || "left"}">${renderInline(r[i] ?? "")}</td>`).join("")}</tr>`
    ).join("");
    return `<div class="md-table-wrap"><table class="md-table"><thead><tr>${thHtml}</tr></thead><tbody>${tbHtml}</tbody></table></div>`;
  }
  function renderMarkdown(md) {
    if (!md) return "";
    const src = String(md).replace(/\r\n/g, "\n");
    const lines = src.split("\n");
    let html = "";
    const listStack = [];
    let para = [];
    const closePara = () => {
      if (para.length) html += `<p>${para.map(renderInline).join("<br>")}</p>`;
      para = [];
    };
    const closeListsTo = (minIndent = -1) => {
      while (listStack.length && listStack[listStack.length - 1].indent > minIndent) {
        html += `</${listStack.pop().tag}>`;
      }
    };
    for (let i = 0; i < lines.length; i++) {
      const line = lines[i];
      const fenceOpen = line.match(/^\s{0,3}(`{3,}|~{3,})([^\n]*)$/);
      if (fenceOpen) {
        closePara();
        closeListsTo(-1);
        const fence = fenceOpen[1];
        const fenceCh = fence[0];
        const fenceLen = fence.length;
        const lang = (fenceOpen[2] || "").trim().split(/\s+/)[0] || "text";
        const codeLines = [];
        i++;
        const closeRe = new RegExp(`^\\s{0,3}${fenceCh}{${fenceLen},}\\s*$`);
        while (i < lines.length && !closeRe.test(lines[i])) {
          codeLines.push(lines[i++]);
        }
        const rawCode = codeLines.join("\n");
        const hiCode = highlightCode(rawCode, lang);
        html += `<div class="code-block-wrap"><div class="code-block-hdr"><span>${esc(lang)}</span><button type="button" class="chip-btn copy-code-btn" title="Copy code" aria-label="Copy code">${ICON_COPY}</button></div><pre><code>${hiCode}</code></pre></div>`;
        continue;
      }
      if (line.includes("|") && i + 1 < lines.length && /^\s*\|?\s*:?-{2,}:?\s*(\|\s*:?-{2,}:?\s*)*\|?\s*$/.test(lines[i + 1]) && lines[i + 1].includes("|")) {
        closePara();
        closeListsTo(-1);
        const rows = [line, lines[i + 1]];
        i += 2;
        while (i < lines.length && lines[i].trim() && lines[i].includes("|")) rows.push(lines[i++]);
        i--;
        html += renderTable(rows);
        continue;
      }
      const h = line.match(/^\s{0,3}(#{1,6})\s+(.*?)(?:\s+#+\s*)?$/);
      if (h) {
        closePara();
        closeListsTo(-1);
        const lvl = h[1].length;
        html += `<h${lvl}>${renderInline(h[2])}</h${lvl}>`;
        continue;
      }
      if (/^\s{0,3}([-*_])(\s*\1){2,}\s*$/.test(line)) {
        closePara();
        closeListsTo(-1);
        html += "<hr>";
        continue;
      }
      if (/^\s{0,3}>\s?/.test(line)) {
        closePara();
        closeListsTo(-1);
        const bqLines = [];
        while (i < lines.length && /^\s{0,3}>\s?/.test(lines[i])) {
          bqLines.push(lines[i++].replace(/^\s{0,3}>\s?/, ""));
        }
        i--;
        html += `<blockquote>${renderMarkdown(bqLines.join("\n"))}</blockquote>`;
        continue;
      }
      const lm = line.match(/^(\s*)(?:([-*+])|(\d+)[.)])\s+(.*)$/);
      if (lm) {
        closePara();
        const indent = lm[1].replace(/\t/g, "  ").length;
        const want = lm[2] ? "ul" : "ol";
        while (listStack.length && listStack[listStack.length - 1].indent > indent) {
          html += `</${listStack.pop().tag}>`;
        }
        if (!listStack.length || listStack[listStack.length - 1].indent < indent || listStack[listStack.length - 1].tag !== want) {
          if (listStack.length && listStack[listStack.length - 1].indent === indent) {
            html += `</${listStack.pop().tag}>`;
          }
          const startAttr = want === "ol" && lm[3] && lm[3] !== "1" ? ` start="${Number(lm[3])}"` : "";
          html += `<${want}${startAttr}>`;
          listStack.push({ tag: want, indent });
        }
        const itemRaw = lm[4];
        const task = itemRaw.match(/^\[([ xX~])\]\s+(.*)$/);
        if (task) {
          const ch = task[1];
          const cls = ch === " " ? "" : ch === "~" ? "wip" : "done";
          const sym = ch === " " ? "\u25CB" : ch === "~" ? "\u25D0" : "\u2713";
          html += `<li class="task"><span class="md-task ${cls}">${sym}</span> ${renderInline(task[2])}</li>`;
        } else {
          html += `<li>${renderInline(itemRaw)}</li>`;
        }
        continue;
      }
      if (!line.trim()) {
        closePara();
        closeListsTo(-1);
        continue;
      }
      closeListsTo(-1);
      para.push(line);
    }
    closePara();
    closeListsTo(-1);
    return html;
  }
  function applyTheme(theme) {
    if (!theme || !theme.colors) return;
    const root = document.documentElement;
    for (const [k, v] of Object.entries(theme.colors)) {
      root.style.setProperty(`--${k}`, v);
    }
    const mode = theme.is_light ? "light" : "dark";
    root.dataset.themeMode = mode;
    root.style.colorScheme = mode;
    readColoArtColors();
    if (coloArt.canvas && coloArt.reduced) coloArtRender();
    const cyc = $("btn-cycle-theme");
    if (cyc) cyc.title = `Theme: ${theme.name} \u2014 click for next`;
  }
  const THEME_COLOR_KEYS = [
    ["ink", "Background"],
    ["panel", "Panel"],
    ["raised", "Elevated"],
    ["border", "Border"],
    ["muted", "Muted"],
    ["text", "Text"],
    ["accent", "Accent"],
    ["added", "Added / OK"],
    ["removed", "Removed / Err"],
    ["comment", "Comment"],
    ["keyword", "Keyword"],
    ["function", "Function"],
    ["string", "String"],
    ["number", "Number"],
    ["type", "Type"],
    ["heading", "Heading"],
    ["link", "Link"],
    ["code", "Code"],
    ["emphasis", "Emphasis"]
  ];
  function renderThemesGallery() {
    const grid = $("themes-grid");
    const pathsEl = $("themes-paths");
    if (pathsEl && state.themesMeta) {
      renderPathRows("themes-paths", [
        { label: "Global", path: state.themesMeta.themes_dir },
        { label: "Workspace", path: state.themesMeta.workspace_themes_dir }
      ]);
    }
    const q = state.themeQuery.trim().toLowerCase();
    const list = state.themes.filter((t) => {
      if (state.themeFilter === "dark" && t.is_light) return false;
      if (state.themeFilter === "light" && !t.is_light) return false;
      if (state.themeFilter === "custom" && !t.custom) return false;
      if (q && !t.name.toLowerCase().includes(q) && !t.id.toLowerCase().includes(q)) return false;
      return true;
    });
    if (!list.length) {
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">${state.themeFilter === "custom" ? "No custom themes yet. Click <strong>+ Custom Theme</strong> or <strong>Import JSON</strong> to create one (works in both Web UI and TUI)." : `No themes match "${esc(state.themeQuery)}".`}</p></div>`;
      return;
    }
    grid.innerHTML = list.map((t) => {
      const c = t.colors;
      const active = t.index === state.activeThemeIdx;
      return `
          <div class="theme-card-wrap">
            <button type="button" class="theme-card ${active ? "active" : ""}" data-theme-idx="${t.index}">
              <div class="theme-preview" style="background:${c.ink};color:${c.text}">
                <div class="tp-lines">
                  <div><span style="color:${c.keyword}">&amp;read</span> <span style="color:${c.string}">src/agent.c</span></div>
                  <div style="color:${c.muted}">\xA7out 128 lines &middot; 92% cache</div>
                </div>
                <div class="tp-swatches">
                  <span class="tp-swatch" style="background:${c.panel}"></span>
                  <span class="tp-swatch" style="background:${c.raised}"></span>
                  <span class="tp-swatch" style="background:${c.accent}"></span>
                  <span class="tp-swatch" style="background:${c.added}"></span>
                  <span class="tp-swatch" style="background:${c.removed}"></span>
                </div>
              </div>
              <div class="theme-card-foot">
                <span class="theme-card-name">${esc(t.name)}${t.custom ? ` <span class="pack-kind custom">custom</span>` : ""}</span>
                <span class="theme-mode-tag ${active ? "active" : ""}">${active ? "active" : t.is_light ? "light" : "dark"}</span>
              </div>
            </button>
            <div class="theme-card-acts">
              ${t.custom ? `<button type="button" class="chip-btn th-edit-btn" data-tid="${esc(t.id)}">Edit</button>` : `<button type="button" class="chip-btn th-clone-btn" data-tid="${esc(t.id)}">Customize</button>`}
              <button type="button" class="chip-btn th-export-btn" data-tid="${esc(t.id)}">Export</button>
              ${t.custom ? `<button type="button" class="chip-btn th-del-btn" data-tid="${esc(t.id)}" style="color:var(--removed)">Delete</button>` : ""}
            </div>
          </div>`;
    }).join("");
    qselAll(grid, ".theme-card").forEach((btn) => {
      btn.addEventListener("click", () => selectTheme(Number(btn.dataset.themeIdx)));
    });
    qselAll(grid, ".th-edit-btn").forEach((btn) => {
      btn.addEventListener("click", () => {
        const th = state.themes.find((x) => x.id === btn.dataset.tid);
        if (th) openThemeModal(th, false);
      });
    });
    qselAll(grid, ".th-clone-btn").forEach((btn) => {
      btn.addEventListener("click", () => {
        const th = state.themes.find((x) => x.id === btn.dataset.tid);
        if (th) openThemeModal(th, true);
      });
    });
    qselAll(grid, ".th-export-btn").forEach((btn) => {
      btn.addEventListener("click", () => {
        window.open(`/api/themes/${encodeURIComponent(btn.dataset.tid)}/export`, "_blank");
      });
    });
    qselAll(grid, ".th-del-btn").forEach((btn) => {
      btn.addEventListener("click", async () => {
        if (!await uiConfirm(`Delete custom theme '${btn.dataset.tid}'?`, { danger: true, okLabel: "Delete" })) return;
        try {
          const res = await api(`/api/themes/${encodeURIComponent(btn.dataset.tid)}`, { method: "DELETE" });
          state.themes = res.themes || [];
          state.activeThemeIdx = res.active || 0;
          $("badge-themes").textContent = String(state.themes.length);
          if (res.theme) applyTheme(res.theme);
          renderThemesGallery();
          toast(`Deleted theme '${btn.dataset.tid}'`);
        } catch (e) {
          toast(e.message, "err");
        }
      });
    });
  }
  function updateThemeEditorPreview() {
    const prev = $("th-live-preview");
    if (!prev) return;
    const vals = {};
    qsa("#th-color-grid .color-field").forEach((f) => {
      vals[f.dataset.key] = qsel(f, ".color-field-hex").value.trim() || "#000000";
    });
    prev.style.background = vals.ink || "#101010";
    prev.style.color = vals.text || "#ffffff";
    prev.style.borderColor = vals.border || "#2c2c2c";
    prev.innerHTML = `
      <div style="display:flex;justify-content:space-between;align-items:center;padding:6px 8px;border-radius:4px;background:${esc(vals.panel)}">
        <span style="color:${esc(vals.heading)};font-weight:600">Colosseum</span>
        <span style="color:${esc(vals.accent)}">active \xB7 94% cache</span>
      </div>
      <div style="padding:6px 8px;border-radius:4px;background:${esc(vals.raised)}">
        <span style="color:${esc(vals.keyword)}">&amp;edit</span> <span style="color:${esc(vals.string)}">src/themes.c</span>
        <div style="color:${esc(vals.added)}">+ added custom theme support</div>
        <div style="color:${esc(vals.removed)}">- hardcoded palette limit</div>
        <div style="color:${esc(vals.muted)}">/* Works in both Web UI &amp; native TUI */</div>
      </div>`;
  }
  function fillThemeEditorColors(colors) {
    const grid = $("th-color-grid");
    grid.innerHTML = THEME_COLOR_KEYS.map(([key, label]) => {
      const hex = colors && colors[key] || "#101010";
      return `
        <div class="color-field" data-key="${key}">
          <input type="color" value="${esc(hex)}" aria-label="${esc(label)}">
          <div class="color-field-meta">
            <span class="color-field-name">${esc(label)}</span>
            <input type="text" class="color-field-hex" value="${esc(hex)}" maxlength="7" spellcheck="false">
          </div>
        </div>`;
    }).join("");
    qselAll(grid, ".color-field").forEach((f) => {
      const picker = qsel(f, 'input[type="color"]');
      const hexInp = qsel(f, ".color-field-hex");
      picker.addEventListener("input", () => {
        hexInp.value = picker.value;
        updateThemeEditorPreview();
      });
      hexInp.addEventListener("input", () => {
        const v = hexInp.value.trim();
        if (/^#[0-9a-fA-F]{6}$/.test(v)) picker.value = v;
        updateThemeEditorPreview();
      });
    });
    updateThemeEditorPreview();
  }
  function openThemeModal(baseTheme = null, asClone = false) {
    const baseSel = $("th-base");
    baseSel.innerHTML = state.themes.map((t) => `<option value="${esc(t.id)}">${esc(t.name)}${t.custom ? " (custom)" : ""}</option>`).join("");
    const src = baseTheme || state.themes[state.activeThemeIdx] || state.themes[0];
    state.editingThemeId = baseTheme && baseTheme.custom && !asClone ? baseTheme.id : null;
    $("theme-modal-title").textContent = state.editingThemeId ? `Edit Custom Theme: ${baseTheme.name}` : "Create Custom Theme";
    $("th-name").value = state.editingThemeId ? baseTheme.name : asClone && baseTheme ? `${baseTheme.name} Custom` : "";
    $("th-light").checked = !!(src && src.is_light);
    $("th-scope").value = baseTheme && baseTheme.source_path && baseTheme.source_path.includes(".colosseum") ? "workspace" : "global";
    if (src) baseSel.value = src.id;
    fillThemeEditorColors(src && src.colors || {});
    $("theme-modal").hidden = false;
  }
  async function selectTheme(idx) {
    try {
      const res = await api("/api/theme", { method: "POST", body: { index: idx } });
      state.activeThemeIdx = res.theme.index;
      applyTheme(res.theme);
      renderThemesGallery();
      toast(`Theme set to ${res.theme.name}`);
    } catch (e) {
      toast(e.message, "err");
    }
  }
  const coloArt = {
    canvas: null,
    ctx: null,
    colors: { accent: "#ffc799", mint: "#99ffe4" },
    yaw: 0.24,
    raf: 0,
    lastFrame: 0,
    dpr: 1,
    vpW: 0,
    vpH: 0,
    plateW: 0,
    plateH: 0,
    pixels: new Uint8Array(0),
    step: 4,
    bays: Array.from({ length: 32 }, () => ({ index: 0, depth: 0 })),
    reduced: false,
    visible: false
  };
  const COLO_ART_SPEED = 0.095;
  const COLO_ART_FRAME_MS = 33;
  const COLO_ART_K_RY = 0.2;
  const COLO_ART_K_TIER = 0.24426;
  const COLO_ART_SPAN = 2 * COLO_ART_K_RY + 3 * COLO_ART_K_TIER;
  function readColoArtColors() {
    const cs = getComputedStyle(document.documentElement);
    coloArt.colors.accent = (cs.getPropertyValue("--accent") || "#ffc799").trim();
    coloArt.colors.mint = (cs.getPropertyValue("--added") || "#99ffe4").trim();
  }
  function coloArtResize() {
    const c = coloArt.canvas;
    if (!c || c.classList.contains("hidden-art")) return;
    const cw = Math.min(c.clientWidth, Math.max(1, window.innerWidth));
    const ch = Math.min(c.clientHeight, Math.max(1, window.innerHeight));
    if (!cw || !ch) return;
    coloArt.dpr = Math.min(window.devicePixelRatio || 1, 2);
    coloArt.vpW = cw;
    coloArt.vpH = ch;
    c.width = Math.floor(cw * coloArt.dpr);
    c.height = Math.floor(ch * coloArt.dpr);
    coloArt.step = cw < 260 ? 3 : cw < 420 ? 4 : 5;
    coloArt.plateW = Math.max(24, Math.floor(cw / coloArt.step));
    coloArt.plateH = Math.max(18, Math.floor(ch / coloArt.step));
    coloArt.pixels = new Uint8Array(coloArt.plateW * coloArt.plateH);
    coloArtRender();
  }
  function coloArtProject(p, angle, height, radius) {
    const x = Math.cos(angle) * radius;
    const z = Math.sin(angle) * radius;
    return {
      x: p.cx + p.rx * (x * p.cosine - z * p.sine),
      y: p.cy + p.ry * (x * p.sine + z * p.cosine) - height * p.tier
    };
  }
  function coloArtStroke(p, a, b, ink) {
    const n = Math.ceil(Math.max(Math.abs(b.x - a.x), Math.abs(b.y - a.y)));
    const pw = p.w;
    const ph = p.h;
    const buf = p.pixels;
    if (n === 0) {
      const x = Math.round(a.x);
      const y = Math.round(a.y);
      if (x >= 0 && x < pw && y >= 0 && y < ph) buf[y * pw + x] = ink;
      return;
    }
    const dx = (b.x - a.x) / n;
    const dy = (b.y - a.y) / n;
    for (let i = 0; i <= n; i++) {
      const x = Math.round(a.x + dx * i);
      const y = Math.round(a.y + dy * i);
      if (x >= 0 && x < pw && y >= 0 && y < ph) buf[y * pw + x] = ink;
    }
  }
  function coloArtArc(p, a, b, z, r, ink, segs) {
    const steps = segs || 9;
    let prev = coloArtProject(p, a, z, r);
    for (let i = 1; i <= steps; i++) {
      const next = coloArtProject(p, a + (b - a) * (i / steps), z, r);
      coloArtStroke(p, prev, next, ink);
      prev = next;
    }
  }
  function coloArtBayTiers(index) {
    const n = (index % 32 + 32) % 32;
    return n < 10 || n >= 28 ? 1 : n < 13 || n >= 25 ? 2 : 3;
  }
  function coloArtColumn(p, angle, tiers, pen) {
    for (let floor = 0; floor < tiers; floor++) {
      coloArtStroke(
        p,
        coloArtProject(p, angle, floor, 1),
        coloArtProject(p, angle, floor + 0.86, 1),
        pen === 3 ? 2 : pen
      );
    }
    coloArtStroke(p, coloArtProject(p, angle, tiers, 1), coloArtProject(p, angle, tiers, 0.94), 3);
  }
  function coloArtDrawBay(p, index, tiers, pen) {
    const a = index * Math.PI / 16;
    const b = (index + 1) * Math.PI / 16;
    const maskCols = Math.max(32, Math.ceil(p.rx * (b - a) * 1.45));
    for (let i = 0; i <= maskCols; i++) {
      const t = a + (b - a) * (i / maskCols);
      coloArtStroke(p, coloArtProject(p, t, 0, 1), coloArtProject(p, t, tiers, 1), 0);
    }
    for (let floor = 0; floor < tiers; floor++) {
      coloArtArc(p, a, b, floor, 1, pen, 9);
      let prev = coloArtProject(p, a + (b - a) * 0.18, floor + 0.08, 1);
      for (let i = 0; i <= 12; i++) {
        const t = Math.PI * i / 12;
        const next = coloArtProject(
          p,
          a + (b - a) * (0.5 - 0.32 * Math.cos(t)),
          floor + 0.47 + 0.33 * Math.sin(t),
          1
        );
        coloArtStroke(p, prev, next, pen);
        prev = next;
      }
      coloArtStroke(p, prev, coloArtProject(p, a + (b - a) * 0.82, floor + 0.08, 1), pen);
    }
    coloArtArc(p, a, b, tiers, 1, 3, 9);
    coloArtArc(p, a, b, tiers, 0.94, pen, 9);
    const edgeLeft = Math.max(tiers, coloArtBayTiers(index - 1));
    const edgeRight = Math.max(tiers, coloArtBayTiers(index + 1));
    coloArtColumn(p, a, edgeLeft, pen);
    coloArtColumn(p, b, edgeRight, pen);
  }
  function coloArtRender() {
    const { plateW, plateH, pixels, ctx } = coloArt;
    if (!plateW || !plateH || !ctx) return;
    pixels.fill(0);
    const angle = coloArt.yaw;
    const cosine = Math.cos(angle);
    const sine = Math.sin(angle);
    const maxRx = (plateW - 4) * 0.46;
    const maxRy = (plateH - 4) / COLO_ART_SPAN;
    const r = 0.94 * Math.min(maxRx, maxRy);
    const cx = (plateW - 1) * 0.5;
    const cy = (plateH - 1) * 0.54 + 1.45 * (r * COLO_ART_K_TIER);
    const p = {
      w: plateW,
      h: plateH,
      pixels,
      cx,
      rx: r,
      ry: r * COLO_ART_K_RY,
      tier: r * COLO_ART_K_TIER,
      cy,
      cosine,
      sine
    };
    for (let i = 0; i < 32; i++) {
      const a = (i + 0.5) * Math.PI / 16;
      coloArt.bays[i].index = i;
      coloArt.bays[i].depth = Math.cos(a) * sine + Math.sin(a) * cosine;
    }
    coloArt.bays.sort((l, r2) => l.depth - r2.depth);
    coloArtArc(p, 0, Math.PI, 0.16, 0.5, 4, 24);
    coloArtArc(p, Math.PI, 2 * Math.PI, 0.16, 0.5, 4, 24);
    for (let rr = 6; rr <= 8; rr++) {
      coloArtArc(p, 0, Math.PI, 0.16, rr * 0.1, 1, 24);
      coloArtArc(p, Math.PI, 2 * Math.PI, 0.16, rr * 0.1, 1, 24);
    }
    for (let i = 0; i < 32; i++) {
      const n = coloArt.bays[i].index;
      coloArtDrawBay(p, n, coloArtBayTiers(n), coloArt.bays[i].depth < 0 ? 1 : 2);
    }
    ctx.setTransform(coloArt.dpr, 0, 0, coloArt.dpr, 0, 0);
    ctx.clearRect(0, 0, coloArt.vpW, coloArt.vpH);
    const step = coloArt.step;
    const dotSize = step <= 2 ? 1.15 : step <= 3 ? 1.5 : step <= 4 ? 1.8 : 2.2;
    const offset = (step - dotSize) * 0.5;
    const haloSize = dotSize + 2.2;
    const haloOffset = (step - haloSize) * 0.5;
    const { accent, mint } = coloArt.colors;
    const buckets = [[], [], [], [], []];
    for (let y = 0; y < plateH; y++) {
      const row = y * plateW;
      for (let x = 0; x < plateW; x++) {
        const ink = pixels[row + x];
        if (ink) {
          const arr = buckets[ink];
          arr.push(x, y);
        }
      }
    }
    const paint = (ink, color, alpha, size, off) => {
      const arr = buckets[ink];
      if (!arr.length) return;
      ctx.fillStyle = color;
      ctx.globalAlpha = alpha;
      ctx.beginPath();
      for (let i = 0; i < arr.length; i += 2) {
        ctx.rect(arr[i] * step + off, arr[i + 1] * step + off, size, size);
      }
      ctx.fill();
    };
    paint(1, accent, 0.26, dotSize, offset);
    paint(4, mint, 0.24, dotSize, offset);
    paint(2, accent, 0.52, dotSize, offset);
    paint(3, accent, 0.12, haloSize, haloOffset);
    paint(3, accent, 0.9, dotSize, offset);
    ctx.globalAlpha = 1;
  }
  function coloArtTick(now) {
    coloArt.raf = 0;
    const c = coloArt.canvas;
    if (!c || document.hidden || c.classList.contains("hidden-art")) return;
    if (!coloArt.lastFrame) coloArt.lastFrame = now;
    const elapsed = now - coloArt.lastFrame;
    if (elapsed >= COLO_ART_FRAME_MS) {
      const dt = Math.min(0.08, elapsed / 1e3);
      coloArt.lastFrame = now;
      coloArt.yaw += COLO_ART_SPEED * dt;
      coloArtRender();
    }
    coloArt.raf = requestAnimationFrame(coloArtTick);
  }
  function coloArtStart() {
    if (coloArt.raf || coloArt.reduced || document.hidden) return;
    coloArt.lastFrame = performance.now();
    coloArt.raf = requestAnimationFrame(coloArtTick);
  }
  function coloArtStop() {
    if (coloArt.raf) cancelAnimationFrame(coloArt.raf);
    coloArt.raf = 0;
  }
  function updateColosseumArt() {
    const c = coloArt.canvas;
    if (!c) return;
    const inChat = state.view === "chat";
    const hasContent = !!(state.activeSession && state.activeSession.events && state.activeSession.events.length || state.streamSay || state.streamReasoning || state.liveTools.length);
    const show = inChat && !hasContent;
    const wasVisible = coloArt.visible;
    coloArt.visible = show;
    c.classList.toggle("hidden-art", !show);
    if (show) {
      if (!wasVisible) coloArtResize();
      coloArtStart();
    } else {
      coloArtStop();
    }
  }
  function initColosseumArt() {
    const c = $("colosseum-art");
    if (!c) return;
    coloArt.canvas = c;
    coloArt.ctx = c.getContext("2d", { alpha: true });
    if (!coloArt.ctx) return;
    coloArt.reduced = !!(window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches);
    readColoArtColors();
    if (window.ResizeObserver) {
      new ResizeObserver(() => {
        coloArtResize();
        if (coloArt.reduced) coloArtRender();
      }).observe(c);
    }
    window.addEventListener("resize", () => {
      coloArtResize();
    });
    document.addEventListener("visibilitychange", () => {
      if (document.hidden) coloArtStop();
      else if (!c.classList.contains("hidden-art")) coloArtStart();
    });
    coloArtResize();
    if (coloArt.reduced) coloArtRender();
    updateColosseumArt();
  }
  const NAV_GROUP_KEY = "colo.navGroups";
  function readNavGroups() {
    try {
      return JSON.parse(localStorage.getItem(NAV_GROUP_KEY) || "{}") || {};
    } catch (_) {
      return {};
    }
  }
  function initNavGroups() {
    const saved = readNavGroups();
    qsa(".nav-group").forEach((g) => {
      const collapsed = !!saved[g.dataset.group];
      g.classList.toggle("collapsed", collapsed);
      const h = qsel(g, ".nav-group-hdr");
      if (h) h.setAttribute("aria-expanded", collapsed ? "false" : "true");
    });
    qsa(".nav-group-hdr").forEach((h) => {
      h.addEventListener("click", () => {
        const g = h.closest(".nav-group");
        const collapsed = g.classList.toggle("collapsed");
        h.setAttribute("aria-expanded", collapsed ? "false" : "true");
        const st = readNavGroups();
        st[g.dataset.group] = collapsed;
        localStorage.setItem(NAV_GROUP_KEY, JSON.stringify(st));
      });
    });
  }
  function applySidebarCollapsed() {
    const shell = $("app");
    if (!shell) return;
    shell.classList.toggle("sidebar-collapsed", !!state.sidebarCollapsed);
    const btn = $("btn-sidebar-collapse");
    if (btn) btn.title = state.sidebarCollapsed ? "Expand sidebar" : "Collapse sidebar";
  }
  function setSidebarOpen(open) {
    $("sidebar").classList.toggle("open", open);
    const bd = $("sidebar-backdrop");
    if (bd) bd.hidden = !open;
  }
  function setStudioTab(name) {
    if (!["modes", "personas", "packs", "skills"].includes(name)) name = "packs";
    state.studioTab = name;
    localStorage.setItem("colo.studioTab", name);
    qsa("#studio-tabs .seg-btn").forEach((b) => {
      const on = b.dataset.tab === name;
      b.classList.toggle("active", on);
      b.setAttribute("aria-selected", on ? "true" : "false");
    });
    qsa("[data-studio]").forEach((el) => {
      el.hidden = el.dataset.studio !== name;
    });
  }
  function startDraftSession() {
    state.draftSession = true;
    state.activeSession = null;
    state.streamSay = "";
    state.streamReasoning = "";
    state.liveTools = [];
    state.liveThinkOpen = false;
    updateRedoAvailability();
    $("topbar-title").textContent = "New conversation";
    $("topbar-title").title = "New conversation";
    updateQueueUI(0, "");
    renderSessionsList();
    renderChat();
    renderInspector();
    switchViewNow("chat");
    $("composer-input").focus();
  }
  function switchViewNow(name) {
    if (name !== "chat" && state.composerFullscreen) setComposerFullscreen(false);
    state.view = name;
    qsa(".nav-item").forEach((b) => b.classList.toggle("active", b.dataset.view === name));
    qsa(".view").forEach((v) => v.classList.toggle("active", v.id === `view-${name}`));
    setSidebarOpen(false);
    if (name === "chat") $("composer-input").focus();
    if (name === "packs") {
      setStudioTab(state.studioTab || "packs");
      loadProfile();
      loadPacks();
    }
    if (name === "mcp") loadMcpServers();
    if (name === "themes") renderThemesGallery();
    if (name === "providers") loadProviders();
    if (name === "backend") renderBackendView();
    updateColosseumArt();
  }
  function switchView(name, opts = {}) {
    if (name === state.view) {
      setSidebarOpen(false);
      return;
    }
    if (!opts.force && state.view === "providers" && getProvidersDirtyInfo().any) {
      confirmLeaveProviders(() => switchViewNow(name));
      return;
    }
    switchViewNow(name);
  }
  function renderSessionsList() {
    const q = $("session-search").value.trim().toLowerCase();
    const el = $("session-list");
    const items = state.sessions.filter((s) => !q || (s.title || `Session #${s.id}`).toLowerCase().includes(q));
    if (!items.length) {
      el.innerHTML = `<div class="session-empty">${q ? "No matching sessions" : "No sessions yet"}</div>`;
      return;
    }
    el.innerHTML = items.map((s) => {
      const title = s.title || `Session #${s.id}`;
      const justAdded = state.justAddedSessionId === s.id ? " just-added" : "";
      const isActive = s.active && !state.draftSession;
      return `
          <div class="session-row ${isActive ? "active" : ""}${justAdded}" data-sid="${s.id}" title="${esc(title)} (#${s.id})">
            <span class="session-rail-id">#${s.id}</span>
            <div class="session-info">
              <span class="session-title">${esc(title)}</span>
              <span class="session-meta">#${s.id} &middot; ${s.turns} turn${s.turns === 1 ? "" : "s"}</span>
            </div>
            <div class="session-acts">
              <button type="button" class="tiny-btn" data-act="rename" title="Rename"><svg viewBox="0 0 24 24" width="12" height="12" fill="none" stroke="currentColor" stroke-width="2"><path d="M12 20h9"/><path d="M16.5 3.5a2.1 2.1 0 0 1 3 3L7 19l-4 1 1-4Z"/></svg></button>
              <button type="button" class="tiny-btn danger" data-act="delete" title="Delete"><svg viewBox="0 0 24 24" width="12" height="12" fill="none" stroke="currentColor" stroke-width="2"><path d="M18 6 6 18M6 6l12 12"/></svg></button>
            </div>
          </div>`;
    }).join("");
    state.justAddedSessionId = null;
    qselAll(el, ".session-row").forEach((row) => {
      const sid = Number(row.dataset.sid);
      row.addEventListener("click", async (ev) => {
        const actBtn = tgt(ev).closest("[data-act]");
        if (actBtn) {
          ev.stopPropagation();
          if (actBtn.dataset.act === "rename") {
            const cur = state.sessions.find((x) => x.id === sid);
            const next = await uiPrompt("Rename Session", cur && cur.title || "", { okLabel: "Rename" });
            if (next && next.trim()) {
              await api(`/api/sessions/${sid}`, { method: "PATCH", body: { title: next.trim() } });
              await refreshAll();
            }
          } else if (actBtn.dataset.act === "delete") {
            if (await uiConfirm(`Delete session #${sid}?`, { danger: true, okLabel: "Delete" })) {
              try {
                await api(`/api/sessions/${sid}`, { method: "DELETE" });
                await refreshAll();
              } catch (e) {
                toast(e.message, "err");
              }
            }
          }
          return;
        }
        confirmLeaveProviders(async () => {
          if (state.activeSession && state.activeSession.id === sid) {
            setSidebarOpen(false);
            switchViewNow("chat");
            return;
          }
          try {
            await loadSession(sid);
            switchViewNow("chat");
          } catch (e) {
            toast(e.message, "err");
          }
        });
      });
    });
  }
  function countLines(s) {
    if (!s) return 0;
    const t = String(s).replace(/\n+$/, "");
    return t ? t.split("\n").length : 0;
  }
  function fmtChars(n) {
    return n >= 1e3 ? `${(n / 1e3).toFixed(n >= 1e4 ? 0 : 1)}k` : String(n);
  }
  function fmtDuration(ms) {
    if (!ms || ms < 1) return "";
    if (ms < 1e3) return `${Math.round(ms)}ms`;
    const s = ms / 1e3;
    if (s < 10) return `${s.toFixed(1)}s`;
    if (s < 60) return `${Math.round(s)}s`;
    return `${Math.floor(s / 60)}m ${Math.round(s % 60)}s`;
  }
  function shortPath(p, maxLen = 40) {
    if (!p) return "";
    const norm = String(p).replace(/\\/g, "/").replace(/\/+$/, "");
    if (norm.length <= maxLen) return norm;
    const parts = norm.split("/").filter(Boolean);
    return parts.length >= 2 ? parts.slice(-2).join("/") : norm.slice(-maxLen);
  }
  function lastNonEmptyLine(text) {
    const lines = String(text || "").split("\n").map((l) => l.trim()).filter(Boolean);
    return lines.length ? lines[lines.length - 1] : "";
  }
  function isProtocolErrorBody(body) {
    if (!body) return false;
    return /^(parse|cut|truncated|trailing):/.test(body);
  }
  function extractTokenAfter(s, prefix) {
    if (!s || !s.startsWith(prefix)) return "";
    let rest = s.slice(prefix.length).trimStart();
    if (!rest) return "";
    rest = rest.split(/\r?\n/)[0];
    const cut = rest.search(/(?::(?:\s|$)|\slines=|\s\()/);
    const tok = (cut >= 0 ? rest.slice(0, cut) : rest).trim();
    return tok ? shortPath(tok, 38) : "";
  }
  function deriveSingleLabel(ev) {
    const b = ev.body || "";
    if (ev.kind === "err") {
      if (b.startsWith("parse:")) return "Protocol parse error";
      if (b.startsWith("cut:")) return "Cut error (forged \xA7)";
      if (b.startsWith("truncated:")) return "Truncated output";
      if (b.startsWith("wait cancelled")) return "Wait cancelled";
      const snip = b.split(/\r?\n/)[0].slice(0, 52);
      return `Error: ${snip}`;
    }
    if (b.startsWith("read ")) {
      const p = extractTokenAfter(b, "read ");
      return p ? `Read ${p}` : "Read file";
    }
    if (b.startsWith("write ")) {
      const p = extractTokenAfter(b, "write ");
      return p ? `Write ${p}` : "Write file";
    }
    if (b.startsWith("edit ")) {
      const p = extractTokenAfter(b, "edit ");
      return p ? `Edit ${p}` : "Edit file";
    }
    if (b.startsWith("patch ")) {
      const p = extractTokenAfter(b, "patch ");
      return p ? `Patch ${p}` : "Patch file";
    }
    if (b.startsWith("bash ")) return "Shell command";
    if (b.startsWith("bg ") || b.startsWith("bglog ") || b.startsWith("bgkill ")) return "Background job";
    if (b.startsWith("look attached:") || b.startsWith("look ")) {
      if (b.includes(",")) return "Inspected images";
      const img = extractTokenAfter(b, "look attached:") || extractTokenAfter(b, "look ");
      if (img) {
        const base = img.split("/").pop();
        return `Inspected ${base}`;
      }
      return "Inspected image";
    }
    if (b.startsWith("grep ")) return "Search workspace";
    if (b.startsWith("find ")) return "Find files";
    if (b.startsWith("sub ")) {
      const name = extractTokenAfter(b, "sub ");
      const rm = b.match(/role=([^,)\s]+)/);
      if (name && rm) return `Spawned ${rm[1]} subagent ${name}`;
      return name ? `Spawned subagent ${name}` : "Spawned subagent";
    }
    if (b.startsWith("submsg ")) {
      const name = extractTokenAfter(b, "submsg ");
      return name ? `Messaged subagent ${name}` : "Messaged subagent";
    }
    if (b.startsWith("subfree:")) return "Freed subagent";
    if (b.startsWith("wait:") || b.startsWith("wait ") || b.startsWith("\xA7from ")) {
      const idx = b.startsWith("\xA7from ") ? 0 : b.indexOf("\xA7from ");
      if (idx >= 0) {
        const fr = b.slice(idx + 6);
        const name = (fr.match(/^(\S+)/) || [])[1];
        const verdict = (fr.match(/verdict=(\S+)/) || [])[1];
        const status = (fr.match(/status=(\S+)/) || [])[1];
        const turns = (fr.match(/turns=(\S+)/) || [])[1];
        if (name) {
          const badge = verdict || (status && status !== "done" ? status : "");
          if (badge && turns) return `Subagent ${name} finished (${badge} \xB7 ${turns} turns)`;
          if (badge) return `Subagent ${name} finished (${badge})`;
          if (turns) return `Subagent ${name} finished (${turns} turns)`;
          return `Subagent ${name} finished`;
        }
      }
      if (b.includes("interrupted")) return "Wait interrupted by message";
      if (b.includes("timeout")) return "Wait timed out";
      return "Waited for subagent";
    }
    if (b.startsWith("web ")) return "Web search";
    if (b.startsWith("fetch ")) return "Fetch page";
    if (b.startsWith("skill ")) {
      const sk = extractTokenAfter(b, "skill ");
      return sk ? `Load skill ${sk}` : "Load skill";
    }
    if (b.startsWith("digest ")) {
      const p = extractTokenAfter(b, "digest ");
      return p ? `Digest ${p}` : "Digest file";
    }
    if (b.startsWith("mv ")) return "Move file";
    if (b.startsWith("rm ")) return "Remove file";
    const firstWord = b.split(/[\s:\n]/)[0];
    if (firstWord && /^[A-Za-z_][\w-]{1,20}$/.test(firstWord)) {
      return `${firstWord.charAt(0).toUpperCase()}${firstWord.slice(1)}`;
    }
    return "Tool action";
  }
  function deriveActivityLabel(evs) {
    let nAll = 0, nReads = 0, nWrites = 0, nBash = 0, nLook = 0, nSub = 0, nWait = 0, nErr = 0;
    let onlyEv = null, waitEv = null;
    for (const e of evs) {
      if (e.kind !== "out" && e.kind !== "err") continue;
      onlyEv = e;
      nAll++;
      if (e.kind === "err") nErr++;
      const b = e.body || "";
      if (b.startsWith("read ")) nReads++;
      else if (/^(write|edit|patch|mv|rm) /.test(b)) nWrites++;
      else if (/^(bash|bg) /.test(b)) nBash++;
      else if (b.startsWith("look ")) nLook++;
      else if (/^(sub |submsg |subfree:)/.test(b)) nSub++;
      else if (/^(wait:|wait |§from )/.test(b)) {
        nWait++;
        waitEv = e;
      }
    }
    const hasError = nErr > 0;
    if (nAll === 1 && onlyEv) return { label: deriveSingleLabel(onlyEv), hasError };
    if (nWait === 1 && waitEv && nErr === 0 && nAll === nSub + nWait) {
      return { label: deriveSingleLabel(waitEv), hasError };
    }
    if (nAll > 0 && nErr === nAll) return { label: "Tool errors", hasError: true };
    if (nReads === nAll) return { label: `Read ${nReads} files`, hasError };
    if (nWrites === nAll) return { label: `Edited ${nWrites} files`, hasError };
    if (nBash === nAll) return { label: `Ran ${nBash} commands`, hasError };
    if (nLook === nAll) return { label: "Inspected images", hasError };
    const parts = [];
    if (nWait) parts.push("wait");
    if (nSub) parts.push("subagent");
    if (nReads) parts.push("read");
    if (nWrites) parts.push("edit");
    if (nBash) parts.push("shell");
    if (nLook) parts.push("inspect");
    const label = parts.length ? parts.join(" & ").replace(/^./, (c) => c.toUpperCase()) : "Tool actions";
    return { label, hasError };
  }
  function activitySummary(evs) {
    let edits = 0, tools = 0, errors = 0;
    for (const e of evs) {
      const isOut = e.kind === "out";
      const isErr = e.kind === "err";
      if (!isOut && !isErr) continue;
      if (isErr) errors++;
      const b = e.body || "";
      if (/^(edit|write|patch|mv|rm) /.test(b)) edits++;
      else if (isOut) tools++;
    }
    const out = [];
    if (edits) out.push(`${edits} edit${edits === 1 ? "" : "s"}`);
    if (tools) out.push(`${tools} tool${tools === 1 ? "" : "s"}`);
    if (errors) out.push(`${errors} error${errors === 1 ? "" : "s"}`);
    return out.join(", ");
  }
  function projectChat(events) {
    const entries = [];
    let group = null;
    for (let first = 0; first < events.length; ) {
      const head = events[first];
      let end = first;
      let hasWorkInTurn = false;
      let hasSayInTurn = false;
      while (end < events.length && events[end].turn === head.turn) {
        const e = events[end];
        if (e.kind === "status" || e.kind === "out" || e.kind === "err") {
          hasWorkInTurn = true;
        } else if (e.kind === "say") {
          hasSayInTurn = true;
        }
        end++;
      }
      const pendingThoughts = [];
      let timedTurn = 0;
      const attachPendingThoughtsToGroup = (g, turn) => {
        if (!pendingThoughts.length) return;
        g.thoughts.push(...pendingThoughts);
        const list = g.turnThoughts.get(turn) || [];
        list.push(...pendingThoughts);
        g.turnThoughts.set(turn, list);
        if (!g.allTurns.includes(turn)) g.allTurns.push(turn);
        pendingThoughts.length = 0;
      };
      const flushPendingThoughtsAsMessages = () => {
        if (!pendingThoughts.length) return;
        for (const th of pendingThoughts) {
          entries.push({ type: "message", event: th });
        }
        pendingThoughts.length = 0;
      };
      for (let i = first; i < end; i++) {
        const e = events[i];
        if (e.kind === "thoughts" || e.kind === "reasoning") {
          if (e.body && e.body.trim()) {
            if (hasWorkInTurn && !hasSayInTurn) {
              pendingThoughts.push(e);
            } else {
              entries.push({ type: "message", event: e });
              group = null;
            }
          }
          continue;
        }
        if (e.kind === "say" || e.kind === "user" || e.kind === "partial" || e.kind === "compact" || e.kind === "ask") {
          flushPendingThoughtsAsMessages();
          entries.push({ type: "message", event: e });
          group = null;
          continue;
        }
        const isStatus = e.kind === "status";
        if (!isStatus && e.kind !== "out" && e.kind !== "err") continue;
        const protoErr = e.kind === "err" && isProtocolErrorBody(e.body);
        if (!group || protoErr || isStatus && group.status !== e.body) {
          group = {
            type: "status",
            key: `sb-${e.turn}-${e.id}`,
            status: isStatus ? e.body : "",
            explicitStatus: isStatus,
            events: [],
            thoughts: [],
            turnThoughts: /* @__PURE__ */ new Map(),
            allTurns: [],
            turns: [],
            elapsedMs: 0,
            actionCount: 0,
            errorCount: 0,
            hasError: false
          };
          entries.push(group);
        }
        attachPendingThoughtsToGroup(group, e.turn);
        group.events.push(e);
        if (e.kind === "out" || e.kind === "err") {
          group.actionCount++;
          if (e.kind === "err") group.errorCount++;
        }
        if (!isStatus && !group.turns.includes(e.turn)) {
          group.turns.push(e.turn);
        }
        if (!isStatus && !group.allTurns.includes(e.turn)) {
          group.allTurns.push(e.turn);
        }
        if (isStatus || timedTurn !== e.turn) {
          group.elapsedMs += e.elapsed_ms || 0;
          timedTurn = e.turn;
        }
        if (protoErr) group = null;
      }
      flushPendingThoughtsAsMessages();
      first = end;
    }
    for (const entry of entries) {
      if (entry.type !== "status") continue;
      const derived = deriveActivityLabel(entry.events);
      if (!entry.explicitStatus) {
        entry.label = derived.label;
        entry.hasError = derived.hasError;
      } else {
        entry.label = entry.status;
        entry.hasError = entry.events.some((ev) => ev.kind === "err");
      }
      entry.counts = activitySummary(entry.events);
    }
    return entries;
  }
  function renderSingleDiffRow(r, curPath) {
    const isAdd = r.op === "+";
    const isDel = r.op === "-";
    const cls = isAdd ? " diff-add" : isDel ? " diff-del" : "";
    const oldStr = r.oldLn != null ? String(r.oldLn) : "";
    const newStr = r.newLn != null ? String(r.newLn) : "";
    const hi = highlightCode(r.text, curPath) || " ";
    return `<div class="diff-line diff-row${cls}"><span class="diff-ln diff-ln-old">${esc(oldStr)}</span><span class="diff-ln diff-ln-new">${esc(newStr)}</span><span class="diff-sign">${r.op}</span><span class="diff-tx">${hi}</span></div>`;
  }
  function renderDiffRowsWithFolding(rows, curPath, isSearchReplace = false) {
    if (!rows.length) return "";
    const ctx = 3;
    const out = [];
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
      const emitFold = (from, to) => {
        const count = to - from;
        if (count <= 0) return;
        const hiddenHtml = rows.slice(from, to).map((r) => renderSingleDiffRow(r, curPath)).join("");
        out.push(
          `<div class="diff-fold-group"><button type="button" class="diff-fold-row" data-diff-expand>\u22EF ${count} unchanged line${count === 1 ? "" : "s"} (click to expand)</button><div class="diff-fold-hidden" hidden>${hiddenHtml}</div></div>`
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
  function computeLineDiff(oldLines, newLines, startLn = 1) {
    const oldN = oldLines.length;
    const newN = newLines.length;
    let prefix = 0;
    while (prefix < oldN && prefix < newN && oldLines[prefix] === newLines[prefix]) {
      prefix++;
    }
    let suffix = 0;
    while (suffix < oldN - prefix && suffix < newN - prefix && oldLines[oldN - 1 - suffix] === newLines[newN - 1 - suffix]) {
      suffix++;
    }
    const rows = [];
    let oln = startLn;
    let nln = startLn;
    for (let i = 0; i < prefix; i++) {
      rows.push({ op: " ", oldLn: oln++, newLn: nln++, text: oldLines[i] });
    }
    const m = oldN - prefix - suffix;
    const k = newN - prefix - suffix;
    if (m > 0 && k > 0 && m * k <= 2e5) {
      const cols = k + 1;
      const dp = new Int32Array((m + 1) * cols);
      for (let i2 = m - 1; i2 >= 0; i2--) {
        const ol = oldLines[prefix + i2];
        for (let j2 = k - 1; j2 >= 0; j2--) {
          if (ol === newLines[prefix + j2]) {
            dp[i2 * cols + j2] = dp[(i2 + 1) * cols + (j2 + 1)] + 1;
          } else {
            const a = dp[(i2 + 1) * cols + j2];
            const b = dp[i2 * cols + (j2 + 1)];
            dp[i2 * cols + j2] = a >= b ? a : b;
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
  function parseEditStartLines(resHead) {
    const out = [];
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
  function renderDiffLines(text, defaultPath = "") {
    let curPath = defaultPath;
    let oldLn = 1;
    let newLn = 1;
    const out = [];
    let hunkRows = [];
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
  function parseUnifiedDiff(text) {
    const files = [];
    let cur = null;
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
  function renderDiffFileList(files) {
    if (!files.length) {
      return `<p class="muted-text">Working tree clean (or not a git repository).</p>`;
    }
    return `<div class="diff-file-list">${files.map(
      (f, i) => `
          <button type="button" class="diff-file-row" data-diff-file="${i}" title="${esc(f.path)}">
            <span class="diff-file-path">${esc(f.path)}</span>
            <span class="diff-file-stats"><span class="diff-plus">+${f.added}</span><span class="diff-minus">-${f.removed}</span></span>
          </button>`
    ).join("")}</div>`;
  }
  function openDiffModal(index) {
    const f = state.diffFiles[index];
    if (!f) return;
    $("diff-modal-title").textContent = f.path || "Workspace diff";
    $("diff-modal-sub").textContent = `+${f.added || 0} additions \xB7 -${f.removed || 0} deletions`;
    $("diff-modal-content").innerHTML = `<div class="diff-view diff-view-modal">${renderDiffLines(
      f.lines.join("\n"),
      f.path
    )}</div>`;
    $("diff-modal").hidden = false;
  }
  function parseEditBodyDiff(body, filePath = "", resHead = "") {
    const startLines = parseEditStartLines(resHead);
    const lines = String(body || "").split("\n");
    let mode = 0;
    let pairIdx = 0;
    let oldLines = [];
    let newLines = [];
    let added = 0;
    let removed = 0;
    const out = [];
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
  function tokenizeToolArgs(arg) {
    const out = [];
    const re = /"([^"]*)"|'([^']*)'|(\S+)/g;
    let m;
    while ((m = re.exec(arg || "")) !== null) {
      out.push(m[1] ?? m[2] ?? m[3]);
    }
    return out;
  }
  function extractLookTargets(cmdArg, resHead) {
    const toks = tokenizeToolArgs(cmdArg).filter((t) => t && !t.startsWith("detail="));
    if (toks.length) return toks;
    if (resHead && resHead.startsWith("look attached:")) {
      return resHead.slice("look attached:".length).split(",").map((s) => s.trim()).filter(Boolean);
    }
    return [];
  }
  function buildLookImageUrl(target) {
    if (/^https?:\/\//i.test(target) || /^data:image\//i.test(target)) return target;
    const tok = state.token;
    return `/api/look-image?path=${encodeURIComponent(target)}${tok ? `&token=${encodeURIComponent(tok)}` : ""}`;
  }
  function formatToolSummaryBadge(cmdName, cmdArg, cmdBody, resHead, resRest, isErr, preview, isRunning = false) {
    if (isRunning) return `<span class="step-meta running">running</span>`;
    if (isErr) return `<span class="step-meta err">error</span>`;
    if (cmdName === "&fetch") {
      const hm = resHead.match(/HTTP\s+(\d+)/);
      const rawTag = /\braw\b/.test(cmdArg) || !cmdBody.trim() ? " \xB7 raw" : " \xB7 aux reader";
      return `<span class="step-meta">${hm ? `HTTP ${esc(hm[1])}` : "ok"}${rawTag}</span>`;
    }
    if (cmdName === "&bash" || cmdName === "&bg") {
      const em = resHead.match(/exit\s+(-?\d+)(?:,\s*([^)]+)|\s+\(([^)]+)\))?/);
      if (em) {
        const bad = em[1] !== "0";
        const dur = em[2] || em[3] || "";
        return `<span class="step-meta ${bad ? "err" : ""}">exit ${esc(em[1])}${dur ? ` \xB7 ${esc(dur)}` : ""}</span>`;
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
    const preferCallBody = cmdBody.trim().length > 0 && cmdName !== "&grep" && cmdName !== "&fetch" && cmdName !== "&digest";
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
  function previewToolSummaryArg(cmdName, cmdArg, cmdBody) {
    const cleanArg = (cmdArg || "").trim();
    const rawBody = cmdBody || "";
    if (cmdName === "&bash" || cmdName === "&bg") {
      if (rawBody.trim()) {
        const nonEmpty = rawBody.split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
        const firstCode = nonEmpty.find((l) => !l.startsWith("#")) || nonEmpty[0] || "";
        return {
          arg: firstCode,
          title: rawBody.trim().slice(0, 600),
          metaPill: cleanArg ? /^\d+$/.test(cleanArg) ? `${cleanArg}s` : cleanArg : ""
        };
      }
      return { arg: cleanArg, title: cleanArg, metaPill: "" };
    }
    if (cmdName === "&lua") {
      if (!cleanArg && rawBody.trim()) {
        const nonEmpty = rawBody.split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
        const first = nonEmpty[0] || "";
        return { arg: first, title: rawBody.trim().slice(0, 600), metaPill: "" };
      }
      return { arg: cleanArg, title: cleanArg, metaPill: "" };
    }
    if (cmdName === "&grep" && rawBody.trim()) {
      const first = rawBody.split(/\r?\n/)[0].trim();
      const pat = first ? `/${first}/` : "";
      const joined = cleanArg && pat ? `${cleanArg} \xB7 ${pat}` : cleanArg || pat;
      return { arg: joined, title: joined, metaPill: "" };
    }
    return { arg: cleanArg, title: cleanArg, metaPill: "" };
  }
  function renderToolPanel(opts) {
    const isErr = !!opts.isErr;
    const cls = `act-panel${isErr ? " is-err" : ""}${opts.extraCls ? ` ${opts.extraCls}` : ""}`;
    const metaText = opts.meta || "";
    const copyAttr = opts.copyText ? ` data-panel-copy="${esc(opts.copyText)}"` : "";
    const copyBtn = opts.copyText ? `<button type="button" class="tiny-copy-btn act-panel-copy" data-copy-panel title="Copy content" aria-label="Copy content">${ICON_COPY}</button>` : "";
    return `<div class="${cls}"${copyAttr}><div class="act-panel-hdr"><span class="act-panel-title">${esc(opts.label)}</span>${metaText ? `<span class="act-panel-meta">${esc(metaText)}</span>` : ""}${copyBtn}</div>${opts.bodyHtml}</div>`;
  }
  function parseToolHeadMeta(cmdName, resHead) {
    if (!resHead) return "";
    if (cmdName === "&lua") {
      const m = resHead.match(/\(([^)]+)\)/);
      return m ? m[1] : "";
    }
    if (cmdName === "&bash" || cmdName === "&bg") {
      const em = resHead.match(/exit\s+(-?\d+)(?:,\s*([^)]+)|\s+\(([^)]+)\))?/);
      if (em) {
        const dur = em[2] || em[3] || "";
        return `exit ${em[1]}${dur ? ` \xB7 ${dur}` : ""}`;
      }
    }
    return "";
  }
  function renderToolCardBody(opts) {
    const { cmdName, cmdArg, cmdBody, resHead, resRest, resBody, isErr, diffBody, isLive } = opts;
    const filePathArg = (cmdArg.split(/\s+/)[0] || "").replace(/^["']|["']$/g, "");
    const parts = [];
    const trimStr = (s, cap) => s.length > cap ? s.slice(0, cap) + "\n\u2026 (truncated)" : s;
    const outErrCls = isErr ? " is-err" : "";
    const pushOutPanel = (label, text, extraMeta = "", mode = "pre") => {
      if (!text) return;
      const lc = countLines(text);
      const trimmed = trimStr(text, 16e3);
      const metaBits = [];
      if (extraMeta) metaBits.push(extraMeta);
      if (lc > 0) metaBits.push(`${lc} line${lc === 1 ? "" : "s"}`);
      const bodyHtml = mode === "md" && !isErr ? `<div class="act-md msg-body">${renderMarkdown(trimmed)}</div>` : mode === "json" && !isErr ? renderCodeViewer(trimmed, "json", { numbered: true }) : renderCodeViewer(trimmed, "plain", { numbered: true, cls: isErr ? "is-err" : "" });
      parts.push(
        renderToolPanel({
          label,
          meta: metaBits.join(" \xB7 "),
          bodyHtml,
          isErr,
          copyText: text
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
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 2e4), "lua", { numbered: true }),
            copyText: cmdBody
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
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 2e4), filePathArg, { numbered: true }),
            copyText: cmdBody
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
            label: filePathArg ? `Diff \xB7 ${filePathArg}` : "Diff",
            bodyHtml: `<div class="act-diff">${renderDiffLines(diffBody, filePathArg)}</div>`,
            copyText: diffBody
          })
        );
      } else if (cmdBody) {
        const ed = parseEditBodyDiff(cmdBody, filePathArg, resHead);
        const stats = ed.added || ed.removed ? `+${ed.added} -${ed.removed}` : "";
        parts.push(
          renderToolPanel({
            label: filePathArg ? `Edit \xB7 ${filePathArg}` : "Edit",
            meta: stats,
            bodyHtml: ed.html,
            copyText: cmdBody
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
            label: filePathArg ? `Patch \xB7 ${filePathArg}` : "Patch",
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml: `<div class="act-diff">${renderDiffLines(trimStr(cmdBody, 2e4), filePathArg)}</div>`,
            copyText: cmdBody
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
        const shellMetaBits = [];
        const durMeta = cmdArg ? /^\d+$/.test(cmdArg.trim()) ? `${cmdArg.trim()}s` : cmdArg.trim() : "";
        if (durMeta) shellMetaBits.push(durMeta);
        if (lc > 0) shellMetaBits.push(`${lc} line${lc === 1 ? "" : "s"}`);
        parts.push(
          renderToolPanel({
            label: "Shell",
            meta: shellMetaBits.join(" \xB7 "),
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16e3), "sh", { numbered: true }),
            copyText: cmdBody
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
        const trimmed = trimStr(resRest, 2e4);
        const lc = countLines(resRest);
        const isDiff = /\.diff lines=|\.patch lines=/.test(resHead);
        const rangeMatch = resHead.match(/\b(lines=\S+)/);
        const readLabel = rangeMatch ? `File \xB7 ${rangeMatch[1]}` : "File";
        const bodyHtml = isDiff ? `<div class="act-diff">${renderDiffLines(trimmed, filePathArg)}</div>` : renderReadOutput(trimmed, filePathArg);
        parts.push(
          renderToolPanel({
            label: readLabel,
            meta: `${lc} line${lc === 1 ? "" : "s"}`,
            bodyHtml,
            copyText: resRest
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
          const gallery = targets.map((t) => {
            const url = buildLookImageUrl(t);
            const base = t.replace(/\\/g, "/").split("/").pop() || t;
            return `<button type="button" class="look-thumb-card" data-look-zoom data-look-src="${esc(url)}" data-look-caption="${esc(t)}" title="Click to enlarge ${esc(base)}"><div class="look-thumb-frame"><img class="look-thumb-img" src="${esc(url)}" alt="${esc(base)}" loading="lazy" onerror="this.closest('.look-thumb-card').classList.add('is-missing')"><span class="look-thumb-missing">Preview unavailable</span></div><div class="look-thumb-cap"><span class="look-thumb-name">${esc(base)}</span><span class="look-thumb-hint">Click to zoom</span></div></button>`;
          }).join("");
          parts.push(
            renderToolPanel({
              label: targets.length > 1 ? "Images" : "Image",
              meta: targets.length > 1 ? `${targets.length} images` : "",
              bodyHtml: `<div class="look-gallery">${gallery}</div>`,
              copyText: targets.join("\n")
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
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 8e3), "plain", { numbered: true }),
            copyText: cmdBody.trim()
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
            label: cmdName === "&fetch" ? "Extract prompt \xB7 aux reader" : "Digest question \xB7 aux reader",
            bodyHtml: `<div class="act-query">${esc(cmdBody.trim().slice(0, 4e3))}</div>`,
            copyText: cmdBody.trim()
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
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16e3), "json", { numbered: true }),
            copyText: cmdBody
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
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16e3), isJs ? "js" : "plain", {
              numbered: true,
              cls: isJs ? "" : "cmd-in"
            }),
            copyText: cmdBody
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
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16e3), "plain", {
              numbered: true,
              cls: "cmd-in"
            }),
            copyText: cmdBody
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
            bodyHtml: isErr ? renderCodeViewer(trimStr(outText, 16e3), "plain", { numbered: true, cls: "is-err" }) : renderCodeViewer(trimStr(outText, 16e3), "md", { numbered: true }),
            isErr,
            copyText: outText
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
            bodyHtml: renderCodeViewer(trimStr(cmdBody, 16e3), "plain", {
              numbered: true,
              cls: "cmd-in"
            }),
            copyText: cmdBody
          })
        );
      }
      if (resRest || resBody && countLines(resBody) > 1) {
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
          copyText: diffBody
        })
      );
    }
    if (!parts.length && isLive) {
      parts.push(`<div class="act-note">Running\u2026</div>`);
    }
    return parts.join("");
  }
  function renderActivityDetails(sid, entry) {
    const orderedTurns = entry && entry.allTurns && entry.allTurns.length ? entry.allTurns : entry && entry.turns ? entry.turns : [];
    const fallbackEvents = entry && entry.events || [];
    const html = [];
    for (const turn of orderedTurns) {
      const stepParts = [];
      const thList = entry && entry.turnThoughts && entry.turnThoughts.get(turn) || [];
      for (const th of thList) {
        stepParts.push(renderThoughtRow(th));
      }
      const hasActionTurn = entry && entry.turns && entry.turns.includes(turn);
      if (hasActionTurn) {
        if (!state.activityCache.has(`${sid}:${turn}`)) {
          if (state.activityLoading.has(`${sid}:${turn}`)) {
            stepParts.push(
              `<div class="sb-loading"><span class="spinner" aria-hidden="true"></span><span>Loading command details\u2026</span></div>`
            );
          } else {
            for (const fe of fallbackEvents) {
              if (fe.turn !== turn || fe.kind !== "out" && fe.kind !== "err") continue;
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
              const cmdOpen = state.openKeys.has(cmdKey) || cmdTotal === 1 && !state.openKeys.has(`closed:${cmdKey}`);
              const preview = previewToolSummaryArg(cmdName, cmdArg, cmdBody);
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
                diffBody: diffEv && diffEv.body ? diffEv.body : ""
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
              const fallbackBodyHtml = !isErr && head.startsWith("read ") && rest ? renderReadOutput(rest.slice(0, 12e3), extractTokenAfter(head, "read ")) : `<pre class="act-code${isErr ? " is-err" : ""}">${esc(rest.slice(0, 12e3))}</pre>`;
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
  async function ensureTurnsLoaded(sid, turns, blockEl) {
    const entry = blockEl && blockEl.dataset.key ? state.statusEntries.get(blockEl.dataset.key) : null;
    const detailEl = blockEl && (qsel(blockEl, ".sb-details") || qsel(blockEl, ".sb-body"));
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
      detailEl.innerHTML = `<div class="sb-loading"><span class="spinner" aria-hidden="true"></span><span>Loading command details\u2026</span></div>`;
    }
    try {
      const res = await api(`/api/sessions/${sid}/activity?turns=${missing.join(",")}`);
      for (const t of res.turns || []) {
        state.activityCache.set(`${sid}:${t.turn}`, t.events || []);
      }
      for (const mt of missing) {
        if (!state.activityCache.has(`${sid}:${mt}`)) {
          state.activityCache.set(`${sid}:${mt}`, []);
        }
      }
    } catch (e) {
      if (detailEl) detailEl.innerHTML = `<div class="act-note is-err">${esc(e.message)}</div>`;
      return;
    } finally {
      missing.forEach((t) => state.activityLoading.delete(`${sid}:${t}`));
    }
    if (detailEl && state.activeSession && state.activeSession.id === sid) {
      const fresh = blockEl && blockEl.dataset.key ? state.statusEntries.get(blockEl.dataset.key) : entry;
      detailEl.innerHTML = renderActivityDetails(
        sid,
        fresh || { turns, allTurns: turns, events: [], turnThoughts: /* @__PURE__ */ new Map() }
      );
    }
    scrollChatBottom();
  }
  function renderThoughtRow(ev) {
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
  function formatMetaCounts(text) {
    return esc(text).replace(/\b(\d+\s+errors?)\b/g, '<span class="meta-err">$1</span>');
  }
  function renderStatusBlock(sid, entry, compactLive = false) {
    const open = state.openKeys.has(entry.key);
    const dots = entry.explicitStatus && !/(\.\.\.|…)$/.test(entry.label) ? "..." : "";
    const dur = fmtDuration(entry.elapsedMs);
    const metaParts = [];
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
    const metaHtml = metaParts.length ? `<span class="sb-meta">${metaParts.join(" \xB7 ")}</span>` : "";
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
  function renderWorkSegment(sid, seg, isLiveTail) {
    if (!seg.items.length) return "";
    if (isLiveTail) {
      const inner2 = seg.items.map((it) => it.kind === "status" ? renderStatusBlock(sid, it.entry, true) : it.html).join("");
      return `<div class="work-rail live">${inner2}</div>`;
    }
    const statusItems = seg.items.filter((it) => it.kind === "status");
    const stepCount = statusItems.length;
    if (stepCount <= 1) {
      const inner2 = seg.items.map((it) => it.kind === "status" ? renderStatusBlock(sid, it.entry, false) : it.html).join("");
      return `<div class="work-rail">${inner2}</div>`;
    }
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
    const title = stepCount > 1 ? `${stepCount} steps` : stepCount === 1 ? statusItems[0].entry.label : `${seg.items.length} activity items`;
    const metaParts = [];
    if (totalActions > 0) metaParts.push(esc(`${totalActions} action${totalActions === 1 ? "" : "s"}`));
    if (totalErrors > 0) metaParts.push(`<span class="meta-err">${totalErrors} error${totalErrors === 1 ? "" : "s"}</span>`);
    const dur = fmtDuration(totalMs);
    if (dur) metaParts.push(esc(dur));
    const inner = seg.items.map((it) => it.kind === "status" ? renderStatusBlock(sid, it.entry, false) : it.html).join("");
    const allOpen = open && statusItems.every((it) => state.openKeys.has(it.entry.key));
    return `
      <details class="work-summary${totalErrors > 0 ? " has-err" : ""}" data-key="${summaryKey}"${open ? " open" : ""}>
        <summary class="work-summary-head">
          <span class="sb-chev" aria-hidden="true"></span>
          <span class="work-summary-title">${esc(title)}</span>
          ${metaParts.length ? `<span class="work-summary-meta">${metaParts.join(" \xB7 ")}</span>` : ""}
          <button type="button" class="work-expand-btn" data-work-toggle-all title="Expand or collapse all steps">${allOpen ? "Collapse all" : "Expand all"}</button>
        </summary>
        <div class="work-summary-body">${inner}</div>
      </details>`;
  }
  function renderChat() {
    const sess = state.activeSession;
    const sid = sess ? sess.id : 0;
    const events = sess && sess.events || [];
    const hero = $("welcome-hero");
    const box = $("chat-messages");
    const busy = !!(state.status && state.status.busy);
    const hasContent = events.length > 0 || state.streamSay || state.streamReasoning || state.liveTools.length > 0;
    hero.hidden = hasContent;
    const entries = projectChat(events);
    state.statusEntries = /* @__PURE__ */ new Map();
    const blocks = [];
    let curSeg = null;
    let lastUserTurn = 0;
    const flushSeg = () => {
      if (curSeg && curSeg.items.length) {
        blocks.push({ type: "rail", seg: curSeg });
      }
      curSeg = null;
    };
    const pushRailItem = (key, item) => {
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
          html: `<div class="status-block static"><div class="sb-head"><span class="sb-label">${esc(txt)} <span class="muted-text">(incomplete)</span></span></div></div>`
        });
        continue;
      }
      if (e.kind === "ask") {
        const nl = (e.body || "").indexOf("\n");
        const q = (nl >= 0 ? e.body.slice(0, nl) : e.body || "").replace(/ \[multi\]$/, "");
        pushRailItem(`ask-${e.id}`, {
          kind: "other",
          html: `<div class="ask-line"><span class="ask-q">? ${esc(q)}</span>${e.answer ? `<span class="ask-a">\u21B3 ${esc(e.answer)}</span>` : ""}</div>`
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
          </article>`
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
          const cycle = e.cycle_ms ? `Cycle \xB7 ${fmtDuration(e.cycle_ms)}` : e.elapsed_ms ? fmtDuration(e.elapsed_ms) : "";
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
            </article>`
          });
        }
      }
    }
    flushSeg();
    const html = blocks.map((blk, i) => {
      if (blk.type === "html") return blk.html;
      const isLiveTail = busy && i === blocks.length - 1;
      return renderWorkSegment(sid, blk.seg, isLiveTail);
    }).join("");
    box.innerHTML = html;
    qselAll(box, "details.status-block[open]").forEach((d) => {
      const turns = (d.dataset.turns || "").split(",").map(Number).filter(Boolean);
      if (turns.length && sid) ensureTurnsLoaded(sid, turns, d);
    });
    renderLiveRegion();
    renderAskBanner();
    updateColosseumArt();
    scrollChatBottom();
  }
  function liveToolRowHtml(t, idx) {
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
      isLive: st === "run"
    });
    return `
      <details class="act-cmd live" data-key="${key}"${open ? " open" : ""}>
        <summary class="act-cmd-head" title="Click to inspect tool call &amp; output">${head}<span class="chev" aria-hidden="true"></span></summary>
        <div class="act-cmd-body">${inner}</div>
      </details>`;
  }
  function liveToolsSignature() {
    return state.liveTools.map((t, i) => `${i}|${t.name}|${t.argument}|${t.kind}|${(t.output || "").length}|${state.openKeys.has(`live-${i}`) ? 1 : 0}`).join(";");
  }
  function ensureLiveRegionShell(el) {
    if (qsel(el, "[data-live-rail]")) return;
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
        <span class="agent-dot live" aria-hidden="true">\u25CF</span>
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
  function fmtSubElapsed(ms) {
    if (!ms || ms < 100) return "";
    if (ms < 1e3) return `${ms}ms`;
    const s = ms / 1e3;
    if (s < 60) return `${s.toFixed(1)}s`;
    return `${Math.floor(s / 60)}m ${Math.floor(s % 60)}s`;
  }
  function subagentCardHtml(s, opts = {}) {
    const compact = !!opts.compact;
    const key = `sub:${compact ? "live:" : "insp:"}${s.name}:${s.review_round || 0}`;
    const isOpen = state.openKeys.has(key);
    const isWork = s.state === "working";
    const isAborted = s.state === "aborted";
    const isIdle = s.state === "idle";
    const stateCls = isWork ? "working" : isAborted ? "aborted" : isIdle ? "idle" : "freed";
    const statusDot = isWork ? `<span class="spinner accent" aria-hidden="true"></span>` : `<span class="sub-dot ${stateCls}" aria-hidden="true"></span>`;
    const metaBits = [];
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
        ${metaBits.length ? `<div class="sub-meta">${esc(metaBits.join(" \xB7 "))}</div>` : ""}
        ${s.live_status ? `<div class="sub-live-line${isWork ? " active" : ""}">${esc(s.live_status)}</div>` : ""}
        ${!isOpen && lastTrace && lastTrace !== s.live_status ? `<div class="sub-trace-peek">${esc(lastTrace)}</div>` : ""}
        ${isOpen && hasDetails ? `<div class="sub-details">
                ${s.owns ? `<div class="sub-det-row"><span class="muted-text">Owns:</span> <code>${esc(s.owns)}</code></div>` : ""}
                ${s.brief ? `<div class="sub-det-sec"><div class="sub-det-lbl">Brief</div><pre class="sub-det-pre">${esc(s.brief)}</pre></div>` : ""}
                ${trace.length ? `<div class="sub-det-sec"><div class="sub-det-lbl">Activity (${trace.length})</div><div class="sub-trace-list">${trace.map((t) => `<div class="sub-trace-item">${esc(t)}</div>`).join("")}</div></div>` : ""}
                ${files.length ? `<div class="sub-det-sec"><div class="sub-det-lbl">Changed Files</div><div class="sub-files">${files.map((f) => `<code>${esc(f)}</code>`).join(" ")}</div></div>` : ""}
                ${s.report_body ? `<div class="sub-det-sec"><div class="sub-det-lbl">Report${s.report_status ? ` (${esc(s.report_status)})` : ""}</div><pre class="sub-det-pre">${esc(s.report_body)}</pre></div>` : ""}
              </div>` : ""}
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
  async function stopSubagentByName(name) {
    if (!name) return;
    try {
      const res = await api(`/api/subagents/${encodeURIComponent(name)}/stop`, { method: "POST" });
      if (state.activeSession && Array.isArray(res.subagents)) {
        state.activeSession.subagents = res.subagents;
      }
      renderInspector();
      renderLiveRegion();
      toast(res.message || `Stopped subagent ${name}`);
    } catch (e) {
      toast(e.message, "err");
    }
  }
  function renderLiveRegion() {
    const el = $("live-region");
    const busy = !!(state.status && state.status.busy);
    const allSubs = state.activeSession && state.activeSession.subagents || [];
    const activeSubs = allSubs.filter((s) => s.state === "working" || busy && s.state === "idle");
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
    const lbl = state.status && state.status.live_status || (hasThink ? "Thinking" : "Working");
    const dots = /(\.\.\.|…)$/.test(lbl) ? "" : "...";
    const fullLabel = lbl + dots;
    const metaLabel = actCount > 0 ? `${actCount} action${actCount === 1 ? "" : "s"}` : "";
    const canExpand = actCount > 0;
    const showThinkingOnly = hasThink && !state.streamSay && actCount === 0 && !activeSubs.length && (!state.status || !state.status.live_status || /^Thinking/i.test(state.status.live_status));
    const showRail = busy && !showThinkingOnly || canExpand || activeSubs.length > 0;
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
        const justOpened = !wasOpen && state.liveThinkOpen;
        const atBottom = tWin.scrollHeight - tWin.scrollTop - tWin.clientHeight <= 24;
        const shouldStick = !state.liveThinkOpen || justOpened || tWin.dataset.stick !== "0" && atBottom;
        const thinkChanged = tWin.textContent !== state.streamReasoning;
        if (thinkChanged) tWin.textContent = state.streamReasoning;
        if (justOpened || !state.liveThinkOpen) tWin.dataset.stick = "1";
        if (thinkChanged && shouldStick || justOpened || !state.liveThinkOpen && wasOpen) {
          tWin.scrollTop = tWin.scrollHeight;
        }
      }
    }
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
        const subsSig = activeSubs.map(
          (s) => `${s.name}|${s.state}|${s.turns}|${s.total_tokens}|${s.live_status || ""}|${s.trace && s.trace.length || 0}|${s.verdict || ""}|${state.openKeys.has(`sub:live:${s.name}:${s.review_round || 0}`) ? 1 : 0}`
        ).join(";");
        if (el.dataset.subsSig !== subsSig) {
          el.dataset.subsSig = subsSig;
          subBox.innerHTML = activeSubs.length ? `<div class="live-subagents-hdr"><span>Subagents (${activeSubs.filter((x) => x.state === "working").length} working / ${activeSubs.length})</span></div>${activeSubs.map((s) => subagentCardHtml(s, { compact: true })).join("")}` : "";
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
    const ask = state.activeSession && state.activeSession.pending_ask || state.status && state.status.pending_ask;
    if (!ask || !ask.question) {
      banner.hidden = true;
      return;
    }
    banner.hidden = false;
    const isMulti = /\s\[multi\]\s*$/i.test(ask.question) || /\smulti\s*$/i.test(ask.question);
    const cleanQ = ask.question.replace(/\s+\[?multi\]?\s*$/i, "");
    const opts = (ask.body || "").split("\n").map((l) => l.trim()).filter(Boolean);
    const selected = /* @__PURE__ */ new Set();
    banner.innerHTML = `
      <div class="ask-hdr-row">
        <strong>Agent Question:</strong> ${esc(cleanQ)}
        ${isMulti ? `<span class="muted-text"> (select one or more)</span>` : ""}
      </div>
      <div class="ask-options">
        ${opts.map((line) => {
      const [lbl, desc] = line.split("|").map((x) => x.trim());
      return `<button type="button" class="ask-opt-btn" data-ans="${esc(lbl)}">${isMulti ? `<span class="ask-chk" aria-hidden="true">\u25CB</span> ` : ""}<strong>${esc(lbl)}</strong>${desc ? ` <span class="muted-text">\u2014 ${esc(desc)}</span>` : ""}</button>`;
    }).join("")}
      </div>
      <div class="ask-foot-row">
        <span class="muted-text">You can also reply with custom text in the composer below.</span>
        ${isMulti ? `<button type="button" class="btn-primary ask-submit-multi" disabled>Submit selection</button>` : ""}
      </div>`;
    const submitAnswer = async (ans) => {
      try {
        await api(`/api/sessions/${state.activeSession.id}/ask`, {
          method: "POST",
          body: { answer: ans }
        });
        banner.hidden = true;
        updateBusyUI(true, "Resuming after answer...");
      } catch (e) {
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
          if (chk) chk.textContent = "\u25CB";
        } else {
          selected.add(val);
          b.classList.add("selected");
          const chk = qsel(b, ".ask-chk");
          if (chk) chk.textContent = "\u2713";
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
  function scrollChatBottom(force = false) {
    const sc = $("chat-scroll");
    if (!sc) return;
    if (force) state.stick = true;
    if (!state.stick) return;
    const prev = sc.style.scrollBehavior;
    sc.style.scrollBehavior = "auto";
    sc.scrollTop = sc.scrollHeight;
    sc.style.scrollBehavior = prev;
  }
  function flashCopied(btn) {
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
      const gap = sc.scrollHeight - sc.scrollTop - sc.clientHeight;
      state.stick = gap < 80;
      jump.hidden = state.stick;
      updateColosseumArt();
    });
    jump.addEventListener("click", () => {
      scrollChatBottom(true);
      jump.hidden = true;
    });
    const syncWorkExpandBtn = (summary) => {
      if (!summary) return;
      const btn = qsel(summary, "[data-work-toggle-all]");
      if (!btn) return;
      const blocks = qselAll(summary, "details.status-block");
      const allExpanded = summary.open && blocks.length > 0 && blocks.every((b) => b.open);
      btn.textContent = allExpanded ? "Collapse all" : "Expand all";
    };
    sc.addEventListener(
      "toggle",
      (ev) => {
        const d = tgt(ev);
        if (!(d instanceof HTMLDetailsElement) || !d.dataset.key) return;
        if (d.open) {
          state.openKeys.add(d.dataset.key);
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
            state.openKeys.add(`closed:${d.dataset.key}`);
          }
        }
        if (d.classList.contains("work-summary")) {
          syncWorkExpandBtn(d);
        } else if (d.classList.contains("status-block")) {
          syncWorkExpandBtn(d.closest("details.work-summary"));
        }
        scrollChatBottom();
      },
      true
    );
    sc.addEventListener("click", (ev) => {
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
        copyText(panel && panel.dataset.panelCopy || "");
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
          const allExpanded = summary.open && blocks.length > 0 && blocks.every((b) => b.open);
          const shouldOpen = !allExpanded;
          if (shouldOpen) {
            summary.open = true;
            if (summary.dataset.key) state.openKeys.add(summary.dataset.key);
          }
          blocks.forEach((b) => {
            b.open = shouldOpen;
            const k = b.dataset.key;
            if (k) {
              if (shouldOpen) {
                state.openKeys.add(k);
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
        const img = $("lightbox-img");
        if (modal && img && src && !lookZoom.classList.contains("is-missing")) {
          img.classList.remove("zoomed");
          $("lightbox-title").textContent = cap;
          $("lightbox-meta").textContent = "Loading\u2026";
          img.onload = () => {
            $("lightbox-meta").textContent = `${img.naturalWidth} \xD7 ${img.naturalHeight} px \xB7 click image to zoom`;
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
        copyText(card && card.dataset.raw || "");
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
        else state.openKeys.add(k);
        renderLiveRegion();
        renderInspector();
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
        body: { ...turn > 0 ? { turn } : {}, ...force ? { force: true } : {} }
      });
      if (state.activeSession) state.activeSession.redo_available = !!res.redo_available;
      await loadSession(state.activeSession.id);
      refreshDiff();
      if (res.prompt) {
        $("composer-input").value = res.prompt;
        $("composer-input").dispatchEvent(new Event("input"));
        $("composer-input").focus();
      }
      const base = `Undid ${res.turns_removed || 1} turn(s) (${res.files_restored || 0} file(s) restored)`;
      toast(res.notice ? `${base} \xB7 ${res.notice}` : base);
    } catch (e) {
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
    } catch (e) {
      toast(e.message, "err");
    }
  }
  async function reconcileBusyState(force = false) {
    if (state.reconciling || !state.status || !state.status.busy) return;
    const now = Date.now();
    if (!force && (now - state.lastSseAt < 4e3 || now - state.lastReconcileAt < 3500)) return;
    state.reconciling = true;
    state.lastReconcileAt = now;
    try {
      const st = await api("/api/status");
      const wasBusy = !!(state.status && state.status.busy);
      state.status = st;
      if (wasBusy && !st.busy) {
        state.streamSay = "";
        state.streamReasoning = "";
        state.liveTools = [];
        state.liveStepOpen = false;
        updateBusyUI(false);
        await loadSessions();
        if (state.activeSession) {
          await loadSession(state.activeSession.id);
        }
      } else if (st.busy) {
        if (st.live_status) {
          updateBusyUI(true, st.live_status);
        }
        if (state.activeSession) {
          const s = await api(`/api/sessions/${state.activeSession.id}`);
          if (!s.busy) {
            state.streamSay = "";
            state.streamReasoning = "";
            state.liveTools = [];
            state.liveStepOpen = false;
            updateBusyUI(false);
            state.activeSession = s;
            renderChat();
            renderInspector();
            await loadSessions();
          } else {
            if (s.stream_say && s.stream_say.length > (state.streamSay || "").length) {
              state.streamSay = s.stream_say;
            }
            if (s.stream_reasoning && s.stream_reasoning.length > (state.streamReasoning || "").length) {
              state.streamReasoning = s.stream_reasoning;
            }
            renderLiveRegion();
          }
        }
      }
    } catch (_) {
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
    const s = Math.floor((Date.now() - state.busySince) / 1e3);
    el.textContent = s < 60 ? `${s}s` : `${Math.floor(s / 60)}m ${String(s % 60).padStart(2, "0")}s`;
    if (Date.now() - state.lastSseAt >= 4500) {
      reconcileBusyState(false);
    }
  }
  function fmtCompact(n) {
    const v = Number(n) || 0;
    if (Math.abs(v) >= 1e6) return `${(v / 1e6).toFixed(v >= 1e7 ? 0 : 1)}M`;
    if (Math.abs(v) >= 1e3) return `${(v / 1e3).toFixed(v >= 1e5 ? 0 : 1)}k`;
    return String(v);
  }
  function renderInspector() {
    const sess = state.activeSession;
    const todoRaw = sess && sess.todo || "";
    const todoEl = $("insp-todo");
    const todoLines = todoRaw.split("\n").map((l) => l.trim()).filter(Boolean);
    const todoCnt = $("tab-cnt-todo");
    if (!todoLines.length) {
      if (todoCnt) todoCnt.textContent = "";
      todoEl.innerHTML = `<p class="muted-text">No active checklist yet. Multi-step tasks appear here automatically via <code>&amp;todo</code>.</p>`;
    } else {
      const done = todoLines.filter((l) => l.startsWith("[x]")).length;
      const pct = Math.round(done * 100 / todoLines.length);
      if (todoCnt) todoCnt.textContent = `${done}/${todoLines.length}`;
      todoEl.innerHTML = `
        <div class="section-row"><strong>Progress</strong><span class="muted-text">${done}/${todoLines.length} (${pct}%)</span></div>
        <div class="todo-progress"><div class="todo-progress-fill" style="width:${pct}%"></div></div>
        ${todoLines.map((l) => {
        const isDone = l.startsWith("[x]");
        const isAct = l.startsWith("[~]");
        const mark = isDone ? "\u2713" : isAct ? "\u25B6" : "\u25CB";
        const txt = l.replace(/^\[[ x~]\]\s*/, "");
        return `<div class="todo-row ${isDone ? "done" : isAct ? "active" : ""}"><span class="todo-mark">${mark}</span><span>${esc(txt)}</span></div>`;
      }).join("")}`;
    }
    const planRaw = sess && sess.plan || "";
    $("insp-plan").innerHTML = planRaw ? `<div class="msg-body">${renderMarkdown(planRaw)}</div>` : `<p class="muted-text">No active plan yet. Non-trivial tasks record their technical blueprint here via <code>&amp;plan</code>.</p>`;
    const subs = sess && sess.subagents || [];
    const workingCount = subs.filter((s) => s.state === "working").length;
    const agCnt = $("tab-cnt-agents");
    if (agCnt) {
      agCnt.textContent = subs.length ? workingCount ? `${workingCount}/${subs.length}` : String(subs.length) : "";
      agCnt.classList.toggle("working", workingCount > 0);
    }
    const agPane = $("insp-agents");
    agPane.innerHTML = !subs.length ? `<p class="muted-text">No subagents spawned in this session.</p>` : subs.map((s) => subagentCardHtml(s, { compact: false })).join("");
    const st = sess && sess.stats || !state.draftSession && state.status && state.status.stats || {};
    const effCtx = state.status && state.status.effective_context_window || 128e3;
    const ctxAuto = !state.status || state.status.context_window_auto !== false;
    const lastPrompt = st.last_prompt_tokens || 0;
    const ctxPct = effCtx > 0 && lastPrompt > 0 ? Math.min(100, Math.round(lastPrompt * 100 / effCtx)) : 0;
    const ctxTrigger = Math.floor(effCtx * 85 / 100);
    if ($("topbar-context-text")) {
      $("topbar-context-text").textContent = `ctx ${ctxPct}% \xB7 ${fmtCompact(effCtx)} window`;
      $("topbar-context-pill").title = `Context window: ${lastPrompt.toLocaleString()} / ${effCtx.toLocaleString()} tokens (${ctxPct}%, ${ctxAuto ? "auto" : "manual"}) \xB7 auto-compact at 85%`;
    }
    const cachePct = st.cache_hit_pct || 0;
    $("topbar-cache-text").textContent = `${cachePct}% cache`;
    $("topbar-cache-text").hidden = !cachePct;
    $("topbar-cache-sep").hidden = !cachePct;
    $("insp-stats").innerHTML = `
      <div class="stat-grid">
        <div class="stat-tile"><div class="stat-label">KV Cache Hit</div><div class="stat-val">${st.cache_hit_pct || 0}%</div><div class="stat-sub">${fmtCompact(st.total_cached_tokens)} cached / ${fmtCompact(st.total_prompt_tokens)}</div></div>
        <div class="stat-tile"><div class="stat-label">Epoch / Steps</div><div class="stat-val">${st.epoch || 1} / ${st.steps || 0}</div><div class="stat-sub">${st.compactions || 0} compactions</div></div>
        <div class="stat-tile"><div class="stat-label">Context ${ctxPct}% \xB7 ${ctxAuto ? "auto" : "manual"}</div><div class="stat-val">${fmtCompact(lastPrompt)} / ${fmtCompact(effCtx)}</div><div class="stat-sub">${ctxPct}% used</div></div>
        <div class="stat-tile"><div class="stat-label">Auto-Compact</div><div class="stat-val">${st.compactions || 0}\xD7</div><div class="stat-sub">85% \xB7 ~${fmtCompact(ctxTrigger)}</div></div>
        <div class="stat-tile"><div class="stat-label">Prompt Tokens</div><div class="stat-val">${fmtCompact(st.total_prompt_tokens)}</div><div class="stat-sub">${(st.total_prompt_tokens || 0).toLocaleString()} exact</div></div>
        <div class="stat-tile"><div class="stat-label">Cached Tokens</div><div class="stat-val">${fmtCompact(st.total_cached_tokens)}</div><div class="stat-sub">${st.cache_hit_pct || 0}% hit rate</div></div>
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
    } catch (e) {
      $("diff-content").innerHTML = `<p class="muted-text">${esc(e.message)}</p>`;
    }
  }
  function modeDisplayLabel(mode) {
    if (!mode || mode === "agent-coding") return "Agent Coding";
    if (mode === "chat") return "Chat";
    if (mode === "custom") return "Custom";
    return mode;
  }
  function renderProfileStudio() {
    const prof = state.profile;
    if (!prof) return;
    const mode = prof.mode || "agent-coding";
    const isChat = !!prof.plain_chat;
    const isCoding = mode === "agent-coding";
    const hintEl = $("active-mode-hint");
    if (hintEl) {
      hintEl.textContent = isChat ? "Pure LLM Chat (no &-protocol, no packs)" : isCoding ? "Agent Coding (default coding harness)" : mode === "custom" ? "Custom (full manual control)" : `Persona: ${mode}`;
    }
    const grid = $("mode-cards-grid");
    if (grid) {
      const cards = [
        {
          id: "agent-coding",
          name: "Agent Coding",
          badge: "default",
          desc: "Standard coding agent with & protocol, filesystem, shell, web, vision, subagents & MCP."
        },
        {
          id: "chat",
          name: "Chat",
          badge: "plain LLM",
          desc: "Pure conversation with any system prompt \u2014 zero packs and zero &-protocol overhead."
        },
        {
          id: "custom",
          name: "Custom",
          badge: "manual",
          desc: "Unlock full manual control over packs, individual commands, identity & system prompt."
        }
      ];
      grid.innerHTML = cards.map(
        (c) => `
          <button type="button" class="mode-card ${mode === c.id ? "active" : ""}" data-mode="${esc(c.id)}">
            <div class="mode-card-top">
              <span class="mode-card-name">${esc(c.name)}</span>
              <span class="mode-card-badge">${mode === c.id ? "active" : esc(c.badge)}</span>
            </div>
            <div class="mode-card-desc">${esc(c.desc)}</div>
          </button>`
      ).join("");
      qselAll(grid, ".mode-card").forEach((btn) => {
        btn.addEventListener("click", () => switchAgentMode(btn.dataset.mode));
      });
    }
    const idRow = $("prof-identity-row");
    const protoOpts = $("prof-protocol-opts");
    const chatBanner = $("chat-mode-banner");
    const packsWrap = $("packs-lists-wrap");
    const isCustom = mode === "custom";
    const isPersonaMode = !isCoding && !isChat && !isCustom;
    state.builtinLocked = isCoding;
    const editorCard = $("profile-editor-card");
    if (editorCard) editorCard.hidden = !isCustom && !isChat;
    const lockBanner = $("builtin-mode-banner");
    if (lockBanner) {
      lockBanner.hidden = isCustom || isChat;
      if (!isCustom && !isChat) {
        const msg = isPersonaMode ? `Persona <strong>${esc(modeDisplayLabel(mode))}</strong> is active \u2014 it sets agent identity, prompt &amp; own skills, and locks only the packs it forces ON/OFF. Non-forced packs remain freely toggleable below.` : `<strong>Agent Coding</strong> is a built-in preset \u2014 built-in packs are fixed while custom packs can be toggled freely. Switch to <strong>Custom</strong> to edit everything.`;
        lockBanner.innerHTML = `<div class="banner-text">${msg}</div><button type="button" class="btn-ghost btn-sm" id="btn-switch-custom">Switch to Custom</button>`;
        const swBtn = qsel(lockBanner, "#btn-switch-custom");
        if (swBtn) swBtn.addEventListener("click", () => switchAgentMode("custom"));
      }
    }
    const builtinHint = $("builtin-packs-hint");
    if (builtinHint) {
      builtinHint.textContent = isCoding ? "Managed by Agent Coding (read-only)" : isPersonaMode ? `Packs forced by ${modeDisplayLabel(mode)} are locked; others can be toggled freely` : "Toggle any pack or individual &command below";
    }
    if (idRow) idRow.hidden = isChat;
    if (protoOpts) protoOpts.hidden = isChat;
    if (chatBanner) chatBanner.hidden = !isChat;
    if (packsWrap) packsWrap.hidden = isChat;
    const pTitle = $("profile-editor-title");
    const pSub = $("profile-editor-sub");
    const pLbl = $("prof-prompt-label");
    if (pTitle) pTitle.textContent = isChat ? "Chat System Prompt" : "Identity & System Prompt";
    if (pSub) {
      pSub.textContent = isChat ? "Sent directly as the model's system message (leave empty for no system prompt)." : "Full control over agent identity, custom system prompt, and core protocol commands.";
    }
    if (pLbl) pLbl.textContent = isChat ? "System Prompt (sent verbatim)" : "Custom System Prompt";
    if ($("prof-agent-name")) $("prof-agent-name").value = prof.agent_name || "";
    if ($("prof-agent-role")) $("prof-agent-role").value = prof.role_description || "";
    if ($("prof-system-prompt")) $("prof-system-prompt").value = prof.system_prompt || "";
    if ($("prof-replace-prompt")) $("prof-replace-prompt").checked = !!prof.replace_system_prompt;
    if (prof.personas) {
      state.personas = prof.personas;
      renderPersonasGrid();
    }
  }
  function renderPathRows(containerId, rows) {
    const box = $(containerId);
    if (!box) return;
    box.innerHTML = rows.filter((r) => r.path).map(
      (r) => `<div class="path-row"><span class="path-key">${esc(r.label)}</span><code class="path-val" title="Click to copy" data-copy-path="${esc(r.path)}">${esc(r.path)}</code></div>`
    ).join("");
    qselAll(box, "[data-copy-path]").forEach((el) => {
      el.addEventListener("click", async () => {
        const ok = await copyText(el.dataset.copyPath || "");
        toast(ok ? "Path copied" : "Failed to copy path", ok ? "ok" : "err");
      });
    });
  }
  function splitCsvNames(s) {
    return String(s || "").split(",").map((x) => x.trim()).filter(Boolean);
  }
  function renderPersonasGrid() {
    const grid = $("personas-grid");
    if (!grid) return;
    const personas = state.personas || [];
    const activeMode = state.profile && state.profile.mode || "agent-coding";
    const cnt = $("personas-count");
    if (cnt) cnt.textContent = `${personas.length} persona${personas.length === 1 ? "" : "s"}`;
    renderPathRows("personas-paths", [
      { label: "Global", path: state.personasMeta.personas_dir },
      { label: "Workspace", path: state.personasMeta.workspace_personas_dir }
    ]);
    if (!personas.length) {
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">No custom personas yet. Drop a <code>.lua</code> / <code>.ini</code> persona file above, click <strong>Upload File\u2026</strong>, or use <strong>AI Build Persona</strong> to create one with custom identity, skills, and forced pack rules.</p></div>`;
      return;
    }
    grid.innerHTML = personas.map((ps) => {
      const isActive = activeMode.toLowerCase() === (ps.name || "").toLowerCase();
      const forcedOn = [.../* @__PURE__ */ new Set([...splitCsvNames(ps.force_enable_packs), ...splitCsvNames(ps.preset_packs).filter((x) => x !== "none")])];
      const forcedOff = splitCsvNames(ps.force_disable_packs);
      const skills = ps.skills || [];
      const cmds = ps.commands || [];
      const rulesHtml = [
        ...forcedOn.map((n) => `<span class="rule-chip on" title="Forced ON when persona is active">+${esc(n)}</span>`),
        ...forcedOff.map((n) => `<span class="rule-chip off" title="Forced OFF when persona is active">-${esc(n)}</span>`),
        ...skills.map((s) => `<span class="rule-chip skill" title="${esc(s.summary || "Persona skill")}">skill:${esc(s.name)}</span>`),
        ...cmds.map((c) => `<span class="rule-chip" title="${esc(c.description || c.signature)}">&amp;${esc(c.name)}</span>`)
      ].join("");
      return `
          <div class="pack-card persona-card ${isActive ? "active enabled" : ""}">
            <div class="pack-card-hdr">
              <div class="pack-title-row">
                <span class="pack-name">${esc(ps.agent_name || ps.name)}</span>
                <span class="pack-kind custom">${isActive ? "active" : "persona"}</span>
                ${ps.agent_name && ps.agent_name !== ps.name ? `<span class="pack-kind">${esc(ps.name)}</span>` : ""}
                ${ps.has_watcher ? `<span class="pack-kind">watch \xB7 ${ps.watch_interval_sec || 30}s</span>` : ""}
              </div>
              <button type="button" class="${isActive ? "btn-ghost btn-sm" : "btn-primary btn-sm"} persona-activate-btn" data-persona="${esc(ps.name)}">${isActive ? "Active" : "Activate"}</button>
            </div>
            <p class="pack-desc">${esc(ps.description || ps.role_description || "Custom agent persona")}</p>
            ${rulesHtml ? `<div class="persona-rules-row">${rulesHtml}</div>` : ""}
            <div class="pack-card-foot">
              <span class="muted-text" style="font-size:11px;font-family:var(--font-mono);overflow:hidden;text-overflow:ellipsis;white-space:nowrap;min-width:0" title="${esc(ps.source_path || "")}">${esc(ps.source_path || "in-memory")}</span>
              <div style="display:flex;gap:6px;flex-shrink:0">
                ${ps.source_path ? `<button type="button" class="chip-btn edit-persona-btn" style="white-space:nowrap" data-persona="${esc(ps.name)}">${ps.source_path.endsWith(".lua") ? "Edit Lua" : "Edit INI"}</button>` : ""}
                <button type="button" class="chip-btn del-persona-btn" data-persona="${esc(ps.name)}" style="color:var(--removed);white-space:nowrap">Delete</button>
              </div>
            </div>
          </div>`;
    }).join("");
    qselAll(grid, ".persona-activate-btn").forEach((b) => {
      b.addEventListener("click", () => {
        const name = b.dataset.persona;
        const cur = state.profile && state.profile.mode || "agent-coding";
        if (cur.toLowerCase() === name.toLowerCase()) {
          switchAgentMode("agent-coding");
        } else {
          switchAgentMode(name);
        }
      });
    });
    qselAll(grid, ".edit-persona-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const ps = (state.personas || []).find((x) => x.name === b.dataset.persona);
        if (!ps) return;
        try {
          const src = await api(`/api/personas/${encodeURIComponent(ps.name)}/source`);
          const isLua = !!src.is_lua || ps.source_path && ps.source_path.endsWith(".lua");
          openPackInstallModal({
            title: `Edit Persona: ${ps.name}`,
            kind: "persona",
            filename: `${ps.name}.${isLua ? "lua" : "ini"}`,
            content: src.content || "",
            scope: ps.source_path && ps.source_path.includes(".colosseum") ? "workspace" : "global"
          });
        } catch (e) {
          toast(e.message, "err");
        }
      });
    });
    qselAll(grid, ".del-persona-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const name = b.dataset.persona;
        if (!await uiConfirm(`Delete persona '${name}' from disk?`, { danger: true, okLabel: "Delete" })) return;
        try {
          await api(`/api/personas/${encodeURIComponent(name)}`, { method: "DELETE" });
          await Promise.all([loadProfile(), loadPacks()]);
          if (!$("prompt-preview-card").hidden) await loadPromptPreview();
          toast(`Deleted persona '${name}'`);
        } catch (e) {
          toast(e.message, "err");
        }
      });
    });
  }
  async function uploadAddonFiles(fileList, kind = "pack") {
    const files = Array.from(fileList || []).filter((f) => /\.(lua|ini)$/i.test(f.name));
    if (!files.length) {
      toast("Select or drop .lua or .ini files", "err");
      return;
    }
    const endpoint = kind === "persona" ? "/api/personas/install" : "/api/packs/install";
    const installed = [];
    const errors = [];
    for (const file of files) {
      try {
        const content = await file.text();
        const res = await api(endpoint, {
          method: "POST",
          body: { filename: file.name, content, scope: "global" }
        });
        installed.push(res.name || file.name);
      } catch (err) {
        errors.push(`${file.name}: ${err.message}`);
      }
    }
    await Promise.all([loadProfile(), loadPacks()]);
    if (!$("prompt-preview-card").hidden) await loadPromptPreview();
    if (installed.length) {
      toast(`Installed ${kind}${installed.length > 1 ? "s" : ""}: ${installed.join(", ")}`);
    }
    if (errors.length) {
      toast(errors.join(" \xB7 "), "err");
    }
  }
  async function loadProfile() {
    try {
      const res = await api("/api/profile");
      state.profile = res.profile || null;
      renderProfileStudio();
      if (state.packs && state.packs.length) await loadPacks();
    } catch (_) {
    }
  }
  async function switchAgentMode(mode) {
    try {
      const res = await api("/api/profile", { method: "PATCH", body: { mode } });
      state.profile = res.profile || null;
      renderProfileStudio();
      await loadPacks();
      if (!$("prompt-preview-card").hidden) await loadPromptPreview();
      toast(`Switched mode to ${modeDisplayLabel(mode)}`);
    } catch (e) {
      toast(e.message, "err");
    }
  }
  async function saveProfileEditor() {
    if (!state.profile) return;
    const isChat = !!state.profile.plain_chat;
    const body = {
      system_prompt: $("prof-system-prompt").value
    };
    if (!isChat) {
      body.agent_name = $("prof-agent-name").value.trim();
      body.role_description = $("prof-agent-role").value.trim();
      body.replace_system_prompt = $("prof-replace-prompt").checked;
    }
    try {
      const res = await api("/api/profile", { method: "PATCH", body });
      state.profile = res.profile || null;
      renderProfileStudio();
      await loadPacks();
      if (!$("prompt-preview-card").hidden) await loadPromptPreview();
      toast("Profile & system prompt saved");
    } catch (e) {
      toast(e.message, "err");
    }
  }
  async function loadPacks() {
    const res = await api("/api/packs");
    state.packs = (res.packs || []).filter((p) => !p.is_persona);
    state.packsMeta = {
      packs_dir: res.packs_dir || "",
      workspace_packs_dir: res.workspace_packs_dir || ""
    };
    state.personas = res.personas || state.personas || [];
    state.personasMeta = {
      personas_dir: res.personas_dir || state.personasMeta.personas_dir || "",
      workspace_personas_dir: res.workspace_personas_dir || state.personasMeta.workspace_personas_dir || ""
    };
    if (res.profile) {
      state.profile = res.profile;
    }
    renderPersonasGrid();
    const enabledCount = state.packs.filter((p) => p.enabled).length;
    $("badge-packs").textContent = `${enabledCount}/${state.packs.length}`;
    renderPathRows("packs-paths", [
      { label: "Global", path: state.packsMeta.packs_dir },
      { label: "Workspace", path: state.packsMeta.workspace_packs_dir }
    ]);
    const builtins = state.packs.filter((p) => p.builtin);
    const customs = state.packs.filter((p) => !p.builtin);
    $("custom-packs-count").textContent = `${customs.length} custom pack${customs.length === 1 ? "" : "s"}`;
    const activeLabel = modeDisplayLabel(state.profile ? state.profile.mode : "agent-coding");
    const renderCard = (pk) => {
      const forced = pk.forced || "";
      const isForced = forced === "on" || forced === "off";
      const forcedBadge = forced === "on" ? `<span class="forced-badge on" title="Forced ON by ${esc(activeLabel)}">forced on</span>` : forced === "off" ? `<span class="forced-badge off" title="Forced OFF by ${esc(activeLabel)}">forced off</span>` : "";
      const lockTip = isForced ? `Forced ${forced.toUpperCase()} by ${activeLabel}` : `Toggle ${pk.name} pack`;
      return `
      <div class="pack-card ${pk.enabled ? "enabled" : "disabled"}">
        <div class="pack-card-hdr">
          <div class="pack-title-row">
            <span class="pack-name">${esc(pk.name)}</span>
            <span class="pack-kind ${pk.builtin ? "" : "custom"}">${pk.builtin ? "built-in" : "custom"}</span>
            ${forcedBadge}
            ${pk.has_watcher ? `<span class="pack-kind">watch \xB7 ${pk.watch_interval_sec || 30}s</span>` : ""}
            ${pk.skills && pk.skills.length ? `<span class="pack-kind">${pk.skills.length} skill${pk.skills.length === 1 ? "" : "s"}</span>` : ""}
          </div>
          <label class="switch ${isForced ? "locked" : ""}" title="${esc(lockTip)}">
            <input type="checkbox" class="pack-toggle" data-pack="${esc(pk.name)}" ${pk.enabled ? "checked" : ""} ${isForced ? "disabled" : ""}>
            <span class="slider"></span>
          </label>
        </div>
        <p class="pack-desc">${esc(pk.description || "No description")}</p>
        <div class="cmd-chips">
          ${(pk.commands || []).map((c) => {
        const isSubOnly = !!c.subagent_only;
        const isLocked = isForced;
        const cls = `cmd-chip ${c.enabled ? "" : "off"}${isSubOnly ? " subagent-only" : ""}${isLocked ? " locked" : ""}`;
        const tip = isLocked ? `${c.signature} \u2014 Forced ${forced.toUpperCase()} by ${activeLabel}` : isSubOnly ? `${c.signature} \u2014 Always enabled for subagents (depth \u2265 1); main agent replies with &say.` : `${c.signature} \u2014 ${c.description}${c.custom ? ` [${c.handler}]` : ""}`;
        const suffix = isSubOnly ? "\xB7subagents" : c.custom ? `\xB7${c.handler}` : "";
        return `<button type="button" class="${cls}" data-pack="${esc(pk.name)}" data-cmd="${esc(c.name)}" ${isSubOnly ? 'data-subagent-only="1"' : ""} ${isLocked ? "disabled" : ""} title="${esc(tip)}">&amp;${esc(c.name)}${esc(suffix)}</button>`;
      }).join("")}
        </div>
        ${!pk.builtin ? `<div class="pack-card-foot">
                <span class="muted-text" style="font-size:11px;font-family:var(--font-mono);overflow:hidden;text-overflow:ellipsis;white-space:nowrap;min-width:0" title="${esc(pk.source_path || "")}">${esc(pk.source_path || "in-memory")}</span>
                <div style="display:flex;gap:6px;flex-shrink:0">
                  ${pk.source_path ? `<button type="button" class="chip-btn edit-code-btn" style="white-space:nowrap" data-pack="${esc(pk.name)}">${pk.source_path.endsWith(".lua") ? "Edit Lua" : "Edit INI"}</button>` : ""}
                  ${!pk.source_path || !pk.source_path.endsWith(".lua") ? `<button type="button" class="chip-btn edit-pack-btn" style="white-space:nowrap" data-pack="${esc(pk.name)}">${pk.source_path ? "Form" : "Edit"}</button>` : ""}
                  <button type="button" class="chip-btn del-pack-btn" data-pack="${esc(pk.name)}" style="color:var(--removed);white-space:nowrap">Delete</button>
                </div>
              </div>` : ""}
      </div>`;
    };
    $("builtin-packs-grid").innerHTML = builtins.map(renderCard).join("");
    $("custom-packs-grid").innerHTML = customs.length ? customs.map(renderCard).join("") : `<div class="card"><p class="muted-text" style="margin:0">No custom packs yet. Drop a <code>.lua</code> / <code>.ini</code> pack file above, click <strong>Upload File\u2026</strong>, or use <strong>AI Build Pack</strong> to generate one.</p></div>`;
    qsa(".pack-toggle").forEach((inp) => {
      inp.addEventListener("change", async () => {
        try {
          await api(`/api/packs/${encodeURIComponent(inp.dataset.pack)}`, {
            method: "PATCH",
            body: { enabled: inp.checked }
          });
          await loadPacks();
          if (!$("prompt-preview-card").hidden) await loadPromptPreview();
          toast(`Pack '${inp.dataset.pack}' ${inp.checked ? "enabled" : "disabled"}`);
        } catch (e) {
          toast(e.message, "err");
          await loadPacks();
        }
      });
    });
    qsa(".cmd-chip").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const pk = state.packs.find((p) => p.name === btn.dataset.pack);
        if (pk && pk.forced) {
          toast(`Pack '${pk.name}' is forced ${pk.forced.toUpperCase()} by ${activeLabel}.`);
          return;
        }
        if (btn.dataset.subagentOnly === "1") {
          toast("&report is always enabled for subagents (depth \u2265 1); the main agent uses &say.");
          return;
        }
        const nextEn = btn.classList.contains("off");
        try {
          await api(`/api/packs/${encodeURIComponent(btn.dataset.pack)}`, {
            method: "PATCH",
            body: { command: btn.dataset.cmd, enabled: nextEn }
          });
          await loadPacks();
          if (!$("prompt-preview-card").hidden) await loadPromptPreview();
        } catch (e) {
          toast(e.message, "err");
        }
      });
    });
    qsa(".edit-code-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const pk = state.packs.find((x) => x.name === b.dataset.pack);
        if (!pk) return;
        try {
          const src = await api(`/api/packs/${encodeURIComponent(pk.name)}/source`);
          const isLua = !!src.is_lua || pk.source_path && pk.source_path.endsWith(".lua");
          openPackInstallModal({
            title: `Edit ${isLua ? "LuaJIT" : "INI"} Pack: ${pk.name}`,
            kind: "pack",
            filename: `${pk.name}.${isLua ? "lua" : "ini"}`,
            content: src.content || "",
            scope: pk.source_path && pk.source_path.includes(".colosseum") ? "workspace" : "global"
          });
        } catch (e) {
          toast(e.message, "err");
        }
      });
    });
    qsa(".edit-pack-btn").forEach((b) => {
      b.addEventListener("click", () => {
        const pk = state.packs.find((x) => x.name === b.dataset.pack);
        if (!pk) return;
        openPackModal(pk);
      });
    });
    qsa(".del-pack-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        if (!await uiConfirm(`Delete custom pack '${b.dataset.pack}' from disk?`, { danger: true, okLabel: "Delete" })) return;
        try {
          await api(`/api/packs/${encodeURIComponent(b.dataset.pack)}`, { method: "DELETE" });
          await Promise.all([loadProfile(), loadPacks()]);
          if (!$("prompt-preview-card").hidden) await loadPromptPreview();
          toast(`Deleted pack '${b.dataset.pack}'`);
        } catch (e) {
          toast(e.message, "err");
        }
      });
    });
    renderPlaygroundPacks();
    loadSkills().catch(() => {
    });
  }
  function fmtBytes(n) {
    const b = Number(n || 0);
    if (b < 1024) return `${b} B`;
    if (b < 1024 * 1024) return `${(b / 1024).toFixed(1)} KB`;
    return `${(b / (1024 * 1024)).toFixed(1)} MB`;
  }
  async function loadSkills() {
    const res = await api("/api/skills");
    state.skills = res.skills || [];
    state.skillsMeta = {
      skills_dir: res.skills_dir || "",
      workspace_skills_dir: res.workspace_skills_dir || ""
    };
    renderSkillsGrid();
  }
  function renderSkillsGrid() {
    const grid = $("skills-grid");
    if (!grid) return;
    renderPathRows("skills-paths", [
      { label: "Global", path: state.skillsMeta.skills_dir },
      { label: "Workspace", path: state.skillsMeta.workspace_skills_dir }
    ]);
    const list = state.skills || [];
    const cnt = $("skills-count");
    if (cnt) cnt.textContent = `${list.length} skill${list.length === 1 ? "" : "s"}`;
    if (!list.length) {
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">No skills found yet. Drop a <code>.md</code> or Claude <code>SKILL.md</code> file above, click <strong>Upload .md\u2026</strong>, or create one with <strong>+ New Skill</strong>.</p></div>`;
      return;
    }
    grid.innerHTML = list.map((sk) => {
      const isDisk = sk.source === "global" || sk.source === "workspace";
      const srcBadge = sk.source === "global" ? `<span class="pack-kind custom">global</span>` : sk.source === "workspace" ? `<span class="pack-kind">workspace</span>` : sk.source === "addon" ? `<span class="pack-kind">addon \xB7 ${esc(sk.pack_name || "")}</span>` : sk.pack_name ? `<span class="pack-kind">built-in \xB7 ${esc(sk.pack_name)}</span>` : `<span class="pack-kind">built-in</span>`;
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
          ${isDisk ? `<div class="pack-card-foot">
                  <span class="muted-text" style="font-size:11px;font-family:var(--font-mono);overflow:hidden;text-overflow:ellipsis;white-space:nowrap;min-width:0" title="${esc(sk.path || "")}">${esc(sk.path || "")}</span>
                  <div style="display:flex;gap:6px;flex-shrink:0">
                    <button type="button" class="chip-btn edit-skill-btn" data-skill="${esc(sk.name)}" data-scope="${esc(sk.source)}" style="white-space:nowrap">Edit</button>
                    <button type="button" class="chip-btn del-skill-btn" data-skill="${esc(sk.name)}" data-scope="${esc(sk.source)}" style="color:var(--removed);white-space:nowrap">Delete</button>
                  </div>
                </div>` : `<div class="pack-card-foot">
                  <span class="muted-text" style="font-size:11px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;min-width:0">${sk.source === "addon" ? `Bundled in pack '${esc(sk.pack_name || "")}' \xB7 read-only` : "Built-in skill \xB7 read-only"}</span>
                  <div style="display:flex;gap:6px;flex-shrink:0">
                    <button type="button" class="chip-btn view-skill-btn" data-skill="${esc(sk.name)}" data-scope="${esc(sk.source)}" style="white-space:nowrap">View</button>
                  </div>
                </div>`}
        </div>`;
    }).join("");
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
            readonly: !!src.readonly
          });
        } catch (e) {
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
            readonly: true
          });
        } catch (e) {
          toast(e.message, "err");
        }
      });
    });
    qselAll(grid, ".del-skill-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const name = b.dataset.skill;
        const scope = b.dataset.scope || "global";
        if (!await uiConfirm(`Delete ${scope} skill '${name}' from disk?`, { danger: true, okLabel: "Delete" })) return;
        try {
          await api(`/api/skills/${encodeURIComponent(name)}?scope=${encodeURIComponent(scope)}`, {
            method: "DELETE"
          });
          await loadSkills();
          toast(`Deleted skill '${name}'`);
        } catch (e) {
          toast(e.message, "err");
        }
      });
    });
  }
  function setSkillEditorFullscreen(on) {
    state.skillEditorFullscreen = !!on;
    const dlg = $("skill-editor-dialog");
    const bd = $("skill-editor-modal");
    const btn = $("btn-sk-fullscreen");
    if (dlg) dlg.classList.toggle("fullscreen", state.skillEditorFullscreen);
    if (bd) bd.classList.toggle("editor-fullscreen", state.skillEditorFullscreen);
    if (btn) {
      btn.classList.toggle("active", state.skillEditorFullscreen);
      btn.textContent = state.skillEditorFullscreen ? "\u2921 Exit Fullscreen" : "\u26F6 Fullscreen";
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
      stat.textContent = `Ln ${ln}, Col ${col} \xB7 ${lines.length} line${lines.length === 1 ? "" : "s"} \xB7 MD`;
    }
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
          valEl.textContent = `\u2713 SKILL.md '${sname}'`;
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
  function setSkillAiOpen(on) {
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
  function renderSkillAiLog() {
    const log = $("sk-ai-log");
    const empty = $("sk-ai-empty");
    if (!log) return;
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
        const isActiveAsk = !m.askAnswered && state.skillAiPendingAsk && state.skillAiPendingAsk === m.ask && !state.skillAiBusy;
        const isMulti = /\s\[multi\]\s*$/i.test(m.ask.question) || /\smulti\s*$/i.test(m.ask.question);
        const cleanQ = m.ask.question.replace(/\s+\[?multi\]?\s*$/i, "");
        const opts = (m.ask.body || "").split("\n").map((l) => l.trim()).filter(Boolean);
        const askWrap = document.createElement("div");
        askWrap.className = "editor-ai-ask";
        askWrap.innerHTML = `
          <div class="editor-ai-ask-q"><strong>Question:</strong> ${esc(cleanQ)}${isMulti ? ` <span class="muted-text">(multi)</span>` : ""}</div>
          <div class="editor-ai-ask-opts">
            ${opts.map((line) => {
          const [lbl, desc] = line.split("|").map((x) => x.trim());
          return `<button type="button" class="ask-opt-btn editor-ai-ask-btn" data-sk-ai-ans="${esc(lbl)}" ${isActiveAsk ? "" : "disabled"}>${isMulti ? `<span class="ask-chk" aria-hidden="true">\u25CB</span> ` : ""}<strong>${esc(lbl)}</strong>${desc ? ` <span class="muted-text">\u2014 ${esc(desc)}</span>` : ""}</button>`;
        }).join("")}
          </div>
          ${isMulti && isActiveAsk ? `<div style="margin-top:6px"><button type="button" class="btn-primary btn-sm" data-sk-ai-ask-submit disabled>Submit selection</button></div>` : ""}
          ${isActiveAsk ? `<div class="muted-text" style="font-size:11px;margin-top:5px">Pick an option above or type a custom reply below.</div>` : ""}`;
        if (isActiveAsk) {
          const selected = /* @__PURE__ */ new Set();
          const submitMulti = qsel(askWrap, "[data-sk-ai-ask-submit]");
          qselAll(askWrap, "[data-sk-ai-ans]").forEach((b) => {
            b.addEventListener("click", () => {
              const ans = b.dataset.skAiAns || "";
              if (isMulti) {
                if (selected.has(ans)) {
                  selected.delete(ans);
                  b.classList.remove("selected");
                  const chk = qsel(b, ".ask-chk");
                  if (chk) chk.textContent = "\u25CB";
                } else {
                  selected.add(ans);
                  b.classList.add("selected");
                  const chk = qsel(b, ".ask-chk");
                  if (chk) chk.textContent = "\u2713";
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
      if (liveEl) {
        log.insertBefore(div, liveEl);
      } else {
        log.appendChild(div);
      }
    }
    renderSkillAiLiveCard();
    log.scrollTop = log.scrollHeight;
  }
  function renderSkillAiLiveCard() {
    const log = $("sk-ai-log");
    if (!log) return;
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
            <span class="spinner accent" aria-hidden="true"></span>
            <span class="think-title shimmer">Thoughts</span>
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
    const fullLbl = /(\.\.\.|…)$/.test(lbl) ? lbl : `${lbl}\u2026`;
    if (stEl && stEl.textContent !== fullLbl) stEl.textContent = fullLbl;
    const secs = ((Date.now() - live.startedAt) / 1e3).toFixed(1);
    const metaParts = [];
    if (live.step > 0) metaParts.push(`step ${live.step}`);
    metaParts.push(`${secs}s`);
    const metaStr = metaParts.join(" \xB7 ");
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
        thinkBox.classList.toggle("open", !!state.skillAiThinkOpen);
        const tMeta = qsel(card, "[data-sk-think-meta]");
        const tHint = qsel(card, "[data-sk-think-hint]");
        const tWin = qsel(card, "[data-sk-think-win]");
        const cm = `${fmtChars(live.reasoning.length)} chars`;
        const hi = state.skillAiThinkOpen ? "fold" : "expand";
        if (tMeta && tMeta.textContent !== cm) tMeta.textContent = cm;
        if (tHint && tHint.textContent !== hi) tHint.textContent = hi;
        if (tWin && tWin.textContent !== live.reasoning) {
          const atBottom = !state.skillAiThinkOpen || tWin.scrollHeight - tWin.scrollTop - tWin.clientHeight <= 24;
          tWin.textContent = live.reasoning;
          if (atBottom) tWin.scrollTop = tWin.scrollHeight;
        }
      }
    }
    const toolsEl = qsel(card, "[data-sk-live-tools]");
    if (toolsEl) {
      const tools = live.tools || [];
      toolsEl.hidden = !tools.length;
      const sig = tools.map((t) => `${t.name}|${t.arg}|${t.state}|${t.note}`).join(";");
      if (toolsEl.dataset.sig !== sig) {
        toolsEl.dataset.sig = sig;
        toolsEl.innerHTML = tools.map((t) => {
          const cls = t.state === "ok" ? "ok" : t.state === "err" ? "err" : "run";
          const icon = t.state === "ok" ? "\u2713" : t.state === "err" ? "\u2717" : `<span class="spinner accent" aria-hidden="true"></span>`;
          return `<div class="editor-ai-tool ${cls}">${icon} <code>&amp;${esc(t.name)}${t.arg ? ` ${esc(t.arg)}` : ""}</code>${t.note ? ` <span class="muted-text">${esc(t.note)}</span>` : ""}</div>`;
        }).join("");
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
    log.scrollTop = log.scrollHeight;
  }
  function stopSkillAiRun() {
    if (state.skillAiAbort) {
      try {
        state.skillAiAbort.abort();
      } catch (_) {
      }
      state.skillAiAbort = null;
    }
  }
  async function runSkillAiBuilder(overridePrompt = null) {
    if (state.skillAiBusy) {
      stopSkillAiRun();
      return;
    }
    const promptEl = $("sk-ai-prompt");
    const rawPrompt = typeof overridePrompt === "string" ? overridePrompt.trim() : promptEl && promptEl.value.trim() || "";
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
    const controller = new AbortController();
    state.skillAiAbort = controller;
    const sendBtn = $("btn-sk-ai-send");
    const stEl = $("sk-ai-status");
    if (sendBtn) {
      sendBtn.disabled = false;
      sendBtn.textContent = "Stop";
      sendBtn.classList.add("danger-stop");
    }
    const priorHistory = state.skillAiHistory.filter((x) => !x.isErr).map((x) => ({
      role: x.role,
      text: x.ask ? `${x.text ? x.text + "\n" : ""}[Asked user]: ${x.ask.question}${x.ask.body ? "\n" + x.ask.body : ""}` : x.text
    }));
    state.skillAiHistory.push({ role: "user", text: prompt });
    state.skillAiLive = {
      startedAt: Date.now(),
      step: 1,
      status: "Connecting to sandboxed agent",
      reasoning: "",
      say: "",
      tools: []
    };
    renderSkillAiLog();
    if (promptEl && typeof overridePrompt !== "string") promptEl.value = "";
    if (state.skillAiTimer) clearInterval(state.skillAiTimer);
    state.skillAiTimer = setInterval(() => {
      if (state.skillAiLive) renderSkillAiLiveCard();
    }, 250);
    const prevCode = $("sk-content").value;
    const prevFn = $("sk-filename").value;
    let savedUndo = false;
    const applyDraftToSkillEditor = (draft) => {
      if (!draft || !draft.code) return;
      if (!savedUndo) {
        state.skillAiPrevCode = prevCode;
        state.skillAiPrevFn = prevFn;
        savedUndo = true;
        if ($("btn-sk-ai-undo")) $("btn-sk-ai-undo").hidden = false;
      }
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
          Accept: "text/event-stream"
        },
        body: JSON.stringify({
          prompt,
          kind: "skill",
          format: "md",
          filename: prevFn.trim(),
          current_code: prevCode,
          history: priorHistory,
          stream: true
        }),
        signal: controller.signal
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
        const handleSseBlock = (block) => {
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
          } catch (_) {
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
            live.reasoning = payload.text || "";
            if (!live.status || live.status.startsWith("Connecting")) live.status = "Thinking";
            if (payload.step) live.step = payload.step;
            renderSkillAiLiveCard();
          } else if (evName === "say") {
            live.say = payload.text || "";
            live.status = "Writing summary";
            renderSkillAiLiveCard();
          } else if (evName === "tool_start") {
            const label = payload.name === "set_draft" ? `Validating ${payload.argument || "SKILL.md"}` : payload.name === "web" ? `Searching web` : payload.name === "fetch" ? `Fetching docs` : `Running &${payload.name}`;
            live.status = label;
            live.tools.push({
              name: payload.name || "tool",
              arg: payload.argument || "",
              state: "run",
              note: "running\u2026"
            });
            renderSkillAiLiveCard();
          } else if (evName === "tool_result") {
            const last = live.tools[live.tools.length - 1];
            const ok = payload.kind !== "err";
            const note = ok ? payload.name === "set_draft" ? "valid" : "ok" : (payload.output || "error").slice(0, 72);
            if (last && last.name === payload.name && last.state === "run") {
              last.state = ok ? "ok" : "err";
              last.note = note;
            } else {
              live.tools.push({
                name: payload.name || "tool",
                arg: payload.argument || "",
                state: ok ? "ok" : "err",
                note
              });
            }
            live.status = payload.name === "set_draft" ? ok ? "Draft validated" : "Fixing frontmatter" : payload.name === "web" || payload.name === "fetch" ? "Analyzing web results" : "Working";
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
          if (done) break;
          buf += dec.decode(value, { stream: true });
          let idx;
          while ((idx = buf.indexOf("\n\n")) !== -1) {
            const blk = buf.slice(0, idx);
            buf = buf.slice(idx + 2);
            handleSseBlock(blk);
          }
        }
        buf += dec.decode();
        if (buf.trim()) handleSseBlock(buf);
      } else {
        res = await resp.json();
      }
      if (!res) {
        throw new Error("AI skill builder stream ended without a final response");
      }
      if (res.has_draft && res.code) {
        applyDraftToSkillEditor(res);
      }
      if (res.outcome === "ask" && res.ask && res.ask.question) {
        const timing = res.elapsed_ms ? `<span class="muted-text">${(res.elapsed_ms / 1e3).toFixed(1)}s</span>` : "";
        state.skillAiLive = null;
        state.skillAiPendingAsk = res.ask;
        state.skillAiHistory.push({
          role: "assistant",
          text: res.message || "",
          ask: res.ask,
          askAnswered: false,
          meta: `<span class="editor-val-badge">? Clarification needed</span> ${timing}`,
          isErr: false
        });
        renderSkillAiLog();
        if (promptEl) promptEl.focus();
      } else {
        const badgeHtml = res.valid ? `<span class="editor-val-badge ok">\u2713 Valid SKILL.md${res.pack_name ? ` '${esc(res.pack_name)}'` : ""}</span>` : res.has_draft ? `<span class="editor-val-badge err">\u2717 ${esc(res.validation_error || "Validation error")}</span>` : `<span class="editor-val-badge err">No draft emitted</span>`;
        const timing = res.elapsed_ms ? `<span class="muted-text">${(res.elapsed_ms / 1e3).toFixed(1)}s</span>` : "";
        state.skillAiLive = null;
        state.skillAiHistory.push({
          role: "assistant",
          text: res.message || (res.valid ? "Generated and validated SKILL.md draft in editor." : res.error || "Failed to generate skill."),
          meta: `${badgeHtml} ${timing}`,
          isErr: !res.has_draft && !res.ok
        });
        renderSkillAiLog();
        if (res.valid) {
          toast(`AI built valid skill '${res.pack_name || res.filename}'`);
        } else if (res.error) {
          toast(res.error, "err");
        }
      }
    } catch (err) {
      state.skillAiLive = null;
      if (err && err.name === "AbortError") {
        state.skillAiHistory.push({ role: "assistant", text: "Build stopped.", isErr: true });
        renderSkillAiLog();
        toast("AI build cancelled");
      } else {
        state.skillAiHistory.push({ role: "assistant", text: err.message, isErr: true });
        renderSkillAiLog();
        toast(err.message, "err");
      }
    } finally {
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
      renderSkillAiLiveCard();
    }
  }
  function openSkillEditorModal(opts = {}) {
    const modal = $("skill-editor-modal");
    if (!modal) return;
    const ro = !!opts.readonly;
    state.skillEditorReadonly = ro;
    const defaultSkillMd = `---
name: my-skill
description: Describe when the agent should load this skill
---

# My Skill

`;
    $("skill-modal-title").textContent = opts.title || "New Global Skill";
    $("sk-filename").value = opts.filename || "";
    $("sk-scope").value = ro ? "global" : opts.scope || "global";
    const ta = $("sk-content");
    ta.value = opts.content !== void 0 ? opts.content : opts.openAI ? "" : defaultSkillMd;
    ta.readOnly = ro;
    ta.scrollTop = 0;
    if ($("sk-readonly-badge")) $("sk-readonly-badge").hidden = !ro;
    if ($("sk-meta-row")) $("sk-meta-row").hidden = ro;
    if ($("btn-sk-ai-toggle")) $("btn-sk-ai-toggle").hidden = ro;
    if ($("btn-sk-clear")) $("btn-sk-clear").hidden = ro;
    if ($("btn-sk-save")) $("btn-sk-save").hidden = ro;
    if ($("skill-modal-cancel")) $("skill-modal-cancel").textContent = ro ? "Close" : "Cancel";
    if ($("sk-toolbar-hint")) {
      $("sk-toolbar-hint").innerHTML = ro ? "Built-in / addon skill (read-only) \u2014 copy or view fullscreen; create a custom skill with <strong>+ New Skill</strong> to override." : "Claude <code>SKILL.md</code> format: <code>name:</code> + <code>description:</code> YAML frontmatter + multi-line Markdown guide";
    }
    if ($("sk-footer-hint")) {
      $("sk-footer-hint").textContent = ro ? "Read-only preview \xB7 Esc closes \xB7 Copy button copies full Markdown" : "Tab indents \xB7 Ctrl+S saves \xB7 Drop .md / SKILL.md onto editor";
    }
    state.skillAiHistory = [];
    state.skillAiPendingAsk = null;
    state.skillAiPrevCode = null;
    state.skillAiPrevFn = null;
    if ($("btn-sk-ai-undo")) $("btn-sk-ai-undo").hidden = true;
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
  async function uploadSkillFiles(fileList) {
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
          body: { filename: f.name, content: text, scope: "global" }
        });
        okCount++;
        names.push(res.installed || f.name);
      } catch (e) {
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
    $("prompt-meta").textContent = `${(res.chars || 0).toLocaleString()} chars \xB7 ~${(res.approx_tokens || 0).toLocaleString()} tokens`;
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
    } catch (e) {
      toast(e.message, "err");
    }
  }
  const LUA_ADDON_TEMPLATE = `-- Colosseum Harness LuaJIT Addon / Persona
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
  -- Set persona = true to turn this addon into a selectable Agent Mode:
  -- persona = true,
  -- agent_name = "My Specialist",
  -- role = "a focused autonomous assistant",
  -- system_prompt = "You are ...",
  -- replace_prompt = true,
  -- packs = { "web", "skills" },
  -- enable = { "timer", "wait", "say", "final" },
  -- disable = { "status", "ask", "plan", "todo" },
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
  const ADDON_TEMPLATES = {
    "lua-tool": {
      filename: "mytools.lua",
      content: LUA_ADDON_TEMPLATE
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
`
    },
    "lua-persona": {
      filename: "security-auditor.lua",
      kind: "persona",
      content: `-- Colosseum Persona: sets agent identity, system prompt, own skills & forced packs ON/OFF
return {
  name = "security-auditor",
  description = "Read-only security reviewer persona with forced pack rules and OWASP skill",
  persona = true,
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
`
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
`
    }
  };
  function getPackEditorLang() {
    const fn = ($("pi-filename").value || "").trim().toLowerCase();
    return fn.endsWith(".ini") || fn.endsWith(".cfg") || fn.endsWith(".conf") ? "ini" : "lua";
  }
  function setEditorKind(kind) {
    state.editorKind = kind === "persona" ? "persona" : "pack";
    const kb = $("pi-kind-badge");
    if (kb) kb.textContent = state.editorKind === "persona" ? "PERSONA" : "PACK";
    qsa("#pi-kind-toggle .seg-btn").forEach((b) => {
      b.classList.toggle("active", b.dataset.kind === state.editorKind);
    });
    const saveBtn = $("btn-pi-save");
    if (saveBtn) {
      saveBtn.textContent = state.editorKind === "persona" ? "Save Persona" : "Save & Enable Pack";
    }
  }
  function setEditorFullscreen(on) {
    state.editorFullscreen = !!on;
    const dlg = $("pack-editor-dialog");
    const bd = $("pack-install-modal");
    const btn = $("btn-pi-fullscreen");
    if (dlg) dlg.classList.toggle("fullscreen", state.editorFullscreen);
    if (bd) bd.classList.toggle("editor-fullscreen", state.editorFullscreen);
    if (btn) {
      btn.classList.toggle("active", state.editorFullscreen);
      btn.textContent = state.editorFullscreen ? "\u2921 Exit Fullscreen" : "\u26F6 Fullscreen";
    }
    requestAnimationFrame(syncPackEditorView);
  }
  function refreshAiBuilderModelBadge() {
    const st = state.status;
    const text = st && st.connected && st.model ? `${st.provider_name || st.provider_kind || "provider"} \xB7 ${st.model}` : "Not connected \u2014 configure a provider first";
    for (const id of ["pi-ai-model-badge", "sk-ai-model-badge"]) {
      const el = $(id);
      if (el) el.textContent = text;
    }
  }
  function setAiBuilderOpen(on) {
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
  function setEditorValStatus(kind, msg) {
    const el = $("pi-val-status");
    if (!el) return;
    if (!msg) {
      el.hidden = true;
      el.textContent = "";
      el.className = "editor-val-badge";
      return;
    }
    el.hidden = false;
    el.className = `editor-val-badge ${kind}`;
    el.textContent = msg;
  }
  function renderAiBuilderLog() {
    const log = $("pi-ai-log");
    const empty = $("pi-ai-empty");
    if (!log) return;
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
        const isActiveAsk = !m.askAnswered && state.aiBuilderPendingAsk && state.aiBuilderPendingAsk === m.ask && !state.aiBuilderBusy;
        const isMulti = /\s\[multi\]\s*$/i.test(m.ask.question) || /\smulti\s*$/i.test(m.ask.question);
        const cleanQ = m.ask.question.replace(/\s+\[?multi\]?\s*$/i, "");
        const opts = (m.ask.body || "").split("\n").map((l) => l.trim()).filter(Boolean);
        const askWrap = document.createElement("div");
        askWrap.className = "editor-ai-ask";
        askWrap.innerHTML = `
          <div class="editor-ai-ask-q"><strong>Question:</strong> ${esc(cleanQ)}${isMulti ? ` <span class="muted-text">(multi)</span>` : ""}</div>
          <div class="editor-ai-ask-opts">
            ${opts.map((line) => {
          const [lbl, desc] = line.split("|").map((x) => x.trim());
          return `<button type="button" class="ask-opt-btn editor-ai-ask-btn" data-ai-ans="${esc(lbl)}" ${isActiveAsk ? "" : "disabled"}>${isMulti ? `<span class="ask-chk" aria-hidden="true">\u25CB</span> ` : ""}<strong>${esc(lbl)}</strong>${desc ? ` <span class="muted-text">\u2014 ${esc(desc)}</span>` : ""}</button>`;
        }).join("")}
          </div>
          ${isMulti && isActiveAsk ? `<div style="margin-top:6px"><button type="button" class="btn-primary btn-sm" data-ai-ask-submit disabled>Submit selection</button></div>` : ""}
          ${isActiveAsk ? `<div class="muted-text" style="font-size:11px;margin-top:5px">Pick an option above or type a custom reply below.</div>` : ""}`;
        if (isActiveAsk) {
          const selected = /* @__PURE__ */ new Set();
          const submitMulti = qsel(askWrap, "[data-ai-ask-submit]");
          qselAll(askWrap, "[data-ai-ans]").forEach((b) => {
            b.addEventListener("click", () => {
              const ans = b.dataset.aiAns || "";
              if (isMulti) {
                if (selected.has(ans)) {
                  selected.delete(ans);
                  b.classList.remove("selected");
                  const chk = qsel(b, ".ask-chk");
                  if (chk) chk.textContent = "\u25CB";
                } else {
                  selected.add(ans);
                  b.classList.add("selected");
                  const chk = qsel(b, ".ask-chk");
                  if (chk) chk.textContent = "\u2713";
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
      if (liveEl) {
        log.insertBefore(div, liveEl);
      } else {
        log.appendChild(div);
      }
    }
    renderAiBuilderLiveCard();
    log.scrollTop = log.scrollHeight;
  }
  function renderAiBuilderLiveCard() {
    const log = $("pi-ai-log");
    if (!log) return;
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
            <span class="spinner accent" aria-hidden="true"></span>
            <span class="think-title shimmer">Thoughts</span>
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
    const fullLbl = /(\.\.\.|…)$/.test(lbl) ? lbl : `${lbl}\u2026`;
    if (stEl && stEl.textContent !== fullLbl) stEl.textContent = fullLbl;
    const secs = ((Date.now() - live.startedAt) / 1e3).toFixed(1);
    const metaParts = [];
    if (live.step > 0) metaParts.push(`step ${live.step}`);
    metaParts.push(`${secs}s`);
    const metaStr = metaParts.join(" \xB7 ");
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
        thinkBox.classList.toggle("open", !!state.aiBuilderThinkOpen);
        const tMeta = qsel(card, "[data-ai-think-meta]");
        const tHint = qsel(card, "[data-ai-think-hint]");
        const tWin = qsel(card, "[data-ai-think-win]");
        const cm = `${fmtChars(live.reasoning.length)} chars`;
        const hi = state.aiBuilderThinkOpen ? "fold" : "expand";
        if (tMeta && tMeta.textContent !== cm) tMeta.textContent = cm;
        if (tHint && tHint.textContent !== hi) tHint.textContent = hi;
        if (tWin && tWin.textContent !== live.reasoning) {
          const atBottom = !state.aiBuilderThinkOpen || tWin.scrollHeight - tWin.scrollTop - tWin.clientHeight <= 24;
          tWin.textContent = live.reasoning;
          if (atBottom) tWin.scrollTop = tWin.scrollHeight;
        }
      }
    }
    const toolsEl = qsel(card, "[data-ai-live-tools]");
    if (toolsEl) {
      const tools = live.tools || [];
      toolsEl.hidden = !tools.length;
      const sig = tools.map((t) => `${t.name}|${t.arg}|${t.state}|${t.note}`).join(";");
      if (toolsEl.dataset.sig !== sig) {
        toolsEl.dataset.sig = sig;
        toolsEl.innerHTML = tools.map((t) => {
          const cls = t.state === "ok" ? "ok" : t.state === "err" ? "err" : "run";
          const icon = t.state === "ok" ? "\u2713" : t.state === "err" ? "\u2717" : `<span class="spinner accent" aria-hidden="true"></span>`;
          return `<div class="editor-ai-tool ${cls}">${icon} <code>&amp;${esc(t.name)}${t.arg ? ` ${esc(t.arg)}` : ""}</code>${t.note ? ` <span class="muted-text">${esc(t.note)}</span>` : ""}</div>`;
        }).join("");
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
    log.scrollTop = log.scrollHeight;
  }
  function stopAiBuilderRun() {
    if (state.aiBuilderAbort) {
      try {
        state.aiBuilderAbort.abort();
      } catch (_) {
      }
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
    setEditorValStatus("", "Validating\u2026");
    try {
      const res = await api("/api/packs/validate", {
        method: "POST",
        body: { filename, content, kind: state.editorKind }
      });
      if (res.valid) {
        const cmds = (res.commands || []).length;
        const sks = (res.skills || []).length;
        const kindTag = res.is_persona ? "persona" : "pack";
        setEditorValStatus(
          "ok",
          `\u2713 Valid ${kindTag} '${res.name}' (${cmds} cmd${cmds === 1 ? "" : "s"}${sks ? `, ${sks} skill${sks === 1 ? "" : "s"}` : ""})`
        );
        return true;
      }
      setEditorValStatus("err", `\u2717 ${res.error || "Invalid"}`);
      return false;
    } catch (e) {
      setEditorValStatus("err", `\u2717 ${e.message}`);
      return false;
    }
  }
  async function runAiPackBuilder(overridePrompt = null) {
    if (state.aiBuilderBusy) {
      stopAiBuilderRun();
      return;
    }
    const promptEl = $("pi-ai-prompt");
    const rawPrompt = typeof overridePrompt === "string" ? overridePrompt.trim() : promptEl && promptEl.value.trim() || "";
    const prompt = rawPrompt;
    if (!prompt) {
      toast("Describe the Lua pack or persona you want to build", "err");
      if (promptEl) promptEl.focus();
      return;
    }
    if (!state.status || !state.status.connected) {
      toast("Connect a provider & model first in Providers & Models", "err");
      return;
    }
    if (state.aiBuilderPendingAsk) {
      state.aiBuilderHistory.forEach((h) => {
        if (h.ask === state.aiBuilderPendingAsk) h.askAnswered = true;
      });
      state.aiBuilderPendingAsk = null;
    }
    state.aiBuilderBusy = true;
    const controller = new AbortController();
    state.aiBuilderAbort = controller;
    const sendBtn = $("btn-pi-ai-send");
    const stEl = $("pi-ai-status");
    if (sendBtn) {
      sendBtn.disabled = false;
      sendBtn.textContent = "Stop";
      sendBtn.classList.add("danger-stop");
    }
    const priorHistory = state.aiBuilderHistory.filter((x) => !x.isErr).map((x) => ({
      role: x.role,
      text: x.ask ? `${x.text ? x.text + "\n" : ""}[Asked user]: ${x.ask.question}${x.ask.body ? "\n" + x.ask.body : ""}` : x.text
    }));
    state.aiBuilderHistory.push({ role: "user", text: prompt });
    state.aiBuilderLive = {
      startedAt: Date.now(),
      step: 1,
      status: "Connecting to sandboxed agent",
      reasoning: "",
      say: "",
      tools: []
    };
    renderAiBuilderLog();
    if (promptEl && typeof overridePrompt !== "string") promptEl.value = "";
    if (state.aiBuilderTimer) clearInterval(state.aiBuilderTimer);
    state.aiBuilderTimer = setInterval(() => {
      if (state.aiBuilderLive) renderAiBuilderLiveCard();
    }, 250);
    const prevCode = $("pi-content").value;
    const prevFn = $("pi-filename").value;
    let savedUndo = false;
    const applyDraftToEditor = (draft) => {
      if (!draft || !draft.code) return;
      if (!savedUndo) {
        state.aiBuilderPrevCode = prevCode;
        state.aiBuilderPrevFn = prevFn;
        savedUndo = true;
        if ($("btn-pi-ai-undo")) $("btn-pi-ai-undo").hidden = false;
      }
      if (draft.filename) $("pi-filename").value = draft.filename;
      if (typeof draft.is_persona === "boolean") {
        setEditorKind(draft.is_persona ? "persona" : "pack");
      }
      $("pi-content").value = draft.code;
      $("pi-content").scrollTop = 0;
      syncPackEditorView();
      if (draft.valid) {
        setEditorValStatus(
          "ok",
          `\u2713 Valid ${draft.is_persona ? "persona" : "pack"} '${draft.pack_name || ""}'`
        );
      } else if (draft.validation_error) {
        setEditorValStatus("err", `\u2717 ${draft.validation_error}`);
      }
    };
    try {
      const resp = await fetch("/api/packs/ai-build?stream=1", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          Accept: "text/event-stream"
        },
        body: JSON.stringify({
          prompt,
          kind: state.editorKind,
          format: getPackEditorLang(),
          filename: prevFn.trim(),
          current_code: prevCode,
          history: priorHistory,
          stream: true
        }),
        signal: controller.signal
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
        const handleSseBlock = (block) => {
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
          } catch (_) {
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
            live.reasoning = payload.text || "";
            if (!live.status || live.status.startsWith("Connecting")) live.status = "Thinking";
            if (payload.step) live.step = payload.step;
            renderAiBuilderLiveCard();
          } else if (evName === "say") {
            live.say = payload.text || "";
            live.status = "Writing summary";
            renderAiBuilderLiveCard();
          } else if (evName === "tool_start") {
            const label = payload.name === "set_draft" ? `Validating ${payload.argument || "draft"}` : payload.name === "web" ? `Searching web` : payload.name === "fetch" ? `Fetching docs` : `Running &${payload.name}`;
            live.status = label;
            live.tools.push({
              name: payload.name || "tool",
              arg: payload.argument || "",
              state: "run",
              note: "running\u2026"
            });
            renderAiBuilderLiveCard();
          } else if (evName === "tool_result") {
            const last = live.tools[live.tools.length - 1];
            const ok = payload.kind !== "err";
            const note = ok ? payload.name === "set_draft" ? "valid" : "ok" : (payload.output || "error").slice(0, 72);
            if (last && last.name === payload.name && last.state === "run") {
              last.state = ok ? "ok" : "err";
              last.note = note;
            } else {
              live.tools.push({
                name: payload.name || "tool",
                arg: payload.argument || "",
                state: ok ? "ok" : "err",
                note
              });
            }
            live.status = payload.name === "set_draft" ? ok ? "Draft validated" : "Fixing validation error" : payload.name === "web" || payload.name === "fetch" ? "Analyzing web results" : "Working";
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
          if (done) break;
          buf += dec.decode(value, { stream: true });
          let idx;
          while ((idx = buf.indexOf("\n\n")) !== -1) {
            const blk = buf.slice(0, idx);
            buf = buf.slice(idx + 2);
            handleSseBlock(blk);
          }
        }
        buf += dec.decode();
        if (buf.trim()) handleSseBlock(buf);
      } else {
        res = await resp.json();
      }
      if (!res) {
        throw new Error("AI builder stream ended without a final response");
      }
      if (res.has_draft && res.code) {
        applyDraftToEditor(res);
      }
      if (res.outcome === "ask" && res.ask && res.ask.question) {
        const timing = res.elapsed_ms ? `<span class="muted-text">${(res.elapsed_ms / 1e3).toFixed(1)}s</span>` : "";
        state.aiBuilderLive = null;
        state.aiBuilderPendingAsk = res.ask;
        state.aiBuilderHistory.push({
          role: "assistant",
          text: res.message || "",
          ask: res.ask,
          askAnswered: false,
          meta: `<span class="editor-val-badge">? Clarification needed</span> ${timing}`,
          isErr: false
        });
        renderAiBuilderLog();
        if (promptEl) promptEl.focus();
      } else {
        const badgeHtml = res.valid ? `<span class="editor-val-badge ok">\u2713 Valid ${res.is_persona ? "persona" : "pack"}${res.pack_name ? ` '${esc(res.pack_name)}'` : ""}</span>` : res.has_draft ? `<span class="editor-val-badge err">\u2717 ${esc(res.validation_error || "Validation error")}</span>` : `<span class="editor-val-badge err">No draft emitted</span>`;
        const timing = res.elapsed_ms ? `<span class="muted-text">${(res.elapsed_ms / 1e3).toFixed(1)}s</span>` : "";
        const cmds = (res.commands || []).map((c) => `<code>&amp;${esc(c)}</code>`).join(" ");
        setEditorValStatus(
          res.valid ? "ok" : "err",
          res.valid ? `\u2713 Valid ${res.is_persona ? "persona" : "pack"} '${res.pack_name || ""}'` : `\u2717 ${res.validation_error || res.error || "Check code"}`
        );
        state.aiBuilderLive = null;
        state.aiBuilderHistory.push({
          role: "assistant",
          text: res.message || (res.valid ? "Generated and validated draft in editor." : res.error || "Failed to generate draft."),
          meta: `${badgeHtml} ${cmds} ${timing}`,
          isErr: !res.has_draft && !res.ok
        });
        renderAiBuilderLog();
        if (res.valid) {
          toast(`AI built valid ${res.is_persona ? "persona" : "pack"} '${res.pack_name || res.filename}'`);
        } else if (res.error) {
          toast(res.error, "err");
        }
      }
    } catch (err) {
      state.aiBuilderLive = null;
      if (err && err.name === "AbortError") {
        state.aiBuilderHistory.push({ role: "assistant", text: "Build stopped.", isErr: true });
        renderAiBuilderLog();
        toast("AI build cancelled");
      } else {
        state.aiBuilderHistory.push({ role: "assistant", text: err.message, isErr: true });
        renderAiBuilderLog();
        toast(err.message, "err");
      }
    } finally {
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
      renderAiBuilderLiveCard();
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
    const tplWrap = $("pi-templates-wrap");
    if (tplWrap) tplWrap.hidden = text.trim().length > 0;
    const badge = $("pi-lang-badge");
    if (badge) badge.textContent = lang.toUpperCase();
    qsa("#pi-fmt-toggle .seg-btn").forEach((b) => {
      b.classList.toggle("active", b.dataset.fmt === lang);
    });
    const ref = $("pi-ref");
    if (ref) {
      ref.textContent = lang === "ini" ? "[pack]/[persona] \xB7 enable_packs / disable_packs \xB7 [command.<name>] \xB7 [skill.<name>]" : "ctx: arg, body, root \xB7 colo: ok, err, http, json_encode/decode, state_get/set, attach_image, exec";
    }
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
      stat.textContent = `Ln ${ln}, Col ${col} \xB7 ${lines.length} line${lines.length === 1 ? "" : "s"} \xB7 ${lang.toUpperCase()}`;
    }
  }
  function openPackInstallModal(opts = {}) {
    const kind = opts.kind === "persona" ? "persona" : "pack";
    setEditorKind(kind);
    $("pack-install-title").textContent = opts.title || (kind === "persona" ? "Persona Code Editor" : "LuaJIT / INI Pack Editor");
    $("pi-filename").value = opts.filename || (kind === "persona" ? "my-persona.lua" : "mytools.lua");
    $("pi-scope").value = opts.scope || "global";
    $("pi-source").value = "";
    if ($("pi-source-wrap")) $("pi-source-wrap").hidden = true;
    $("pi-content").value = opts.content !== void 0 ? opts.content : "";
    state.aiBuilderHistory = [];
    state.aiBuilderPendingAsk = null;
    state.aiBuilderPrevCode = null;
    state.aiBuilderPrevFn = null;
    if ($("btn-pi-ai-undo")) $("btn-pi-ai-undo").hidden = true;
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
  function addCmdEditorRow(cmd = {}) {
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
            <option value="event" ${h === "event" ? "selected" : ""}>event (no script \u2014 declarative log/reply)</option>
            <option value="webhook" ${h === "webhook" ? "selected" : ""}>webhook (HTTP POST JSON)</option>
            <option value="exec" ${h === "exec" ? "selected" : ""}>exec (shell command)</option>
            <option value="external" ${h === "external" ? "selected" : ""}>external (SSE + /api/tool-calls)</option>
          </select>
        </label>
        <label>Timeout (sec)<input type="number" class="field-input cmd-timeout" value="${esc(cmd.timeout || 30)}" min="1" max="600"></label>
      </div>
      <label><span class="cmd-target-lbl">${isLua ? "LuaJIT Script (receives global ctx &amp; colo)" : h === "event" ? "Optional static confirmation reply (leave blank for default ok)" : "Target (shell command or URL)"}</span>
        <textarea class="field-input mono-textarea cmd-target" rows="${isLua ? 4 : 1}" spellcheck="false" placeholder="${isLua ? 'if ctx.arg == "" then return colo.err("missing arg") end\nreturn colo.ok("Got: " .. ctx.arg)' : h === "event" ? "Recorded in journal." : "echo $COLO_ARG  OR  http://127.0.0.1:9000/hook"}">${esc(cmd.target || "")}</textarea>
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
      tLbl.textContent = luaNow ? "LuaJIT Script (receives global ctx & colo)" : evNow ? "Optional static confirmation reply (leave blank for default ok)" : "Target (shell command or URL)";
      tArea.rows = luaNow ? 4 : 1;
      tArea.placeholder = luaNow ? 'if ctx.arg == "" then return colo.err("missing arg") end\nreturn colo.ok("Got: " .. ctx.arg)' : evNow ? "Recorded in journal." : "echo $COLO_ARG  OR  http://127.0.0.1:9000/hook";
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
          body: { command: cname, lua_code: code, argument: "sample", body: "" }
        });
        testOut.className = `lua-test-out ${res.ok ? "" : "err"}`;
        testOut.textContent = `[\xA7${res.kind}] ${res.output}`;
      } catch (e) {
        testOut.className = "lua-test-out err";
        testOut.textContent = e.message;
      } finally {
        testBtn.disabled = false;
      }
    });
    qsel(row, ".rm-cmd-row").addEventListener("click", () => row.remove());
    $("pk-commands-list").appendChild(row);
  }
  function openPackModal(existing = null) {
    state.editingPackName = existing ? existing.name : null;
    $("pack-modal-title").textContent = existing ? `Edit Pack: ${existing.name}` : "Create Custom Pack";
    $("pk-name").value = existing ? existing.name : "";
    $("pk-name").readOnly = !!existing;
    $("pk-desc").value = existing ? existing.description || "" : "";
    $("pk-instr").value = existing ? existing.instructions || "" : "";
    $("pk-enabled").checked = existing ? !!existing.enabled : true;
    $("pk-scope").value = existing && existing.source_path && existing.source_path.includes(".colosseum") ? "workspace" : "global";
    $("pk-commands-list").innerHTML = "";
    const cmds = existing && existing.commands || [];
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
        takes_body: false
      });
    }
    $("pack-modal").hidden = false;
  }
  async function loadMcpServers() {
    try {
      const res = await api("/api/mcp");
      state.mcpServers = res.servers || [];
      state.mcpMeta = { user_path: res.user_path || "", workspace_path: res.workspace_path || "" };
      const enabledN = state.mcpServers.filter((s) => s.enabled).length;
      const badge = $("badge-mcp");
      if (badge) badge.textContent = `${enabledN}/${state.mcpServers.length}`;
      renderPathRows("mcp-paths", [
        { label: "Global", path: state.mcpMeta.user_path },
        { label: "Workspace", path: state.mcpMeta.workspace_path }
      ]);
      renderMcpServers();
    } catch (e) {
      toast(e.message, "err");
    }
  }
  function renderMcpServers() {
    const grid = $("mcp-servers-grid");
    if (!grid) return;
    if (!state.mcpServers.length) {
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">No MCP servers configured yet. Click <strong>+ Add MCP Server</strong> or <strong>Import JSON</strong> to connect any <code>stdio</code> or <code>Streamable HTTP</code> MCP server. The agent invokes them via <code>&amp;mcp</code>.</p></div>`;
      return;
    }
    grid.innerHTML = state.mcpServers.map((s) => {
      const endpoint = s.transport === "http" ? s.url : `${s.command}${s.args && s.args.length ? " " + s.args.join(" ") : ""}`;
      const cached = state.mcpToolsCache.get(s.name);
      let toolsHtml = "";
      if (cached) {
        if (cached.error) {
          toolsHtml = `<div class="lua-test-out err">${esc(cached.error)}</div>`;
        } else {
          const tlist = cached.tools || [];
          toolsHtml = `<div class="mcp-tools-box">${tlist.length ? tlist.map(
            (t) => `
                  <div class="mcp-tool-item">
                    <div class="mcp-tool-head">
                      <span class="mcp-tool-name">${esc(t.name)}</span>
                      <span class="mcp-tool-schema" title="${esc(t.schema)}">${esc(t.schema)}</span>
                    </div>
                    ${t.description ? `<div class="mcp-tool-desc">${esc(t.description)}</div>` : ""}
                  </div>`
          ).join("") : `<span class="muted-text">Connected \u2014 server exposes 0 tools.</span>`}</div>`;
        }
      }
      return `
          <div class="pack-card ${s.enabled ? "enabled" : "disabled"}">
            <div class="pack-card-hdr">
              <div class="pack-title-row">
                <span class="pack-name">${esc(s.name)}</span>
                <span class="pack-kind custom">${esc(s.transport)}</span>
                <span class="pack-kind">${esc(s.scope || "global")}</span>
                ${s.connected ? `<span class="tool-badge ok">connected</span>` : ""}
              </div>
              <label class="switch" title="Enable or disable ${esc(s.name)}">
                <input type="checkbox" class="mcp-toggle" data-mcp="${esc(s.name)}" ${s.enabled ? "checked" : ""}>
                <span class="slider"></span>
              </label>
            </div>
            ${s.description ? `<p class="pack-desc">${esc(s.description)}</p>` : ""}
            <div class="provider-url" title="${esc(endpoint)}">${esc(endpoint)}</div>
            ${toolsHtml}
            <div class="pack-card-foot">
              <button type="button" class="chip-btn mcp-test-btn" data-mcp="${esc(s.name)}">Test &amp; List Tools</button>
              <div style="display:flex;gap:6px">
                <button type="button" class="chip-btn mcp-edit-btn" data-mcp="${esc(s.name)}">Edit</button>
                <button type="button" class="chip-btn mcp-del-btn" data-mcp="${esc(s.name)}" style="color:var(--removed)">Delete</button>
              </div>
            </div>
          </div>`;
    }).join("");
    qselAll(grid, ".mcp-toggle").forEach((inp) => {
      inp.addEventListener("change", async () => {
        try {
          await api(`/api/mcp/${encodeURIComponent(inp.dataset.mcp)}`, {
            method: "PATCH",
            body: { enabled: inp.checked }
          });
          await loadMcpServers();
          toast(`MCP server '${inp.dataset.mcp}' ${inp.checked ? "enabled" : "disabled"}`);
        } catch (e) {
          toast(e.message, "err");
          await loadMcpServers();
        }
      });
    });
    qselAll(grid, ".mcp-test-btn").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const name = btn.dataset.mcp;
        btn.disabled = true;
        btn.textContent = "Connecting...";
        try {
          const res = await api(`/api/mcp/${encodeURIComponent(name)}/test`, { method: "POST" });
          if (res.ok) {
            state.mcpToolsCache.set(name, { tools: res.tools || [] });
            toast(`${name}: discovered ${(res.tools || []).length} tool(s)`);
          } else {
            state.mcpToolsCache.set(name, { error: res.error || "Connection failed" });
            toast(res.error || "Connection failed", "err");
          }
          await loadMcpServers();
        } catch (e) {
          state.mcpToolsCache.set(name, { error: e.message });
          renderMcpServers();
          toast(e.message, "err");
        }
      });
    });
    qselAll(grid, ".mcp-edit-btn").forEach((btn) => {
      btn.addEventListener("click", () => {
        const s = state.mcpServers.find((x) => x.name === btn.dataset.mcp);
        if (s) openMcpModal(s);
      });
    });
    qselAll(grid, ".mcp-del-btn").forEach((btn) => {
      btn.addEventListener("click", async () => {
        if (!await uiConfirm(`Delete MCP server '${btn.dataset.mcp}'?`, { danger: true, okLabel: "Delete" })) return;
        try {
          await api(`/api/mcp/${encodeURIComponent(btn.dataset.mcp)}`, { method: "DELETE" });
          state.mcpToolsCache.delete(btn.dataset.mcp);
          await loadMcpServers();
          toast(`Deleted MCP server '${btn.dataset.mcp}'`);
        } catch (e) {
          toast(e.message, "err");
        }
      });
    });
  }
  function syncMcpTransportFields() {
    const isHttp = $("mcp-transport").value === "http";
    $("mcp-stdio-fields").hidden = isHttp;
    $("mcp-http-fields").hidden = !isHttp;
  }
  function openMcpModal(existing = null) {
    state.editingMcpName = existing ? existing.name : null;
    $("mcp-modal-title").textContent = existing ? `Edit MCP Server: ${existing.name}` : "Add MCP Server";
    $("mcp-name").value = existing ? existing.name : "";
    $("mcp-name").readOnly = !!existing;
    $("mcp-transport").value = existing ? existing.transport || "stdio" : "stdio";
    $("mcp-desc").value = existing ? existing.description || "" : "";
    $("mcp-scope").value = existing ? existing.scope || "global" : "global";
    $("mcp-cmd").value = existing ? existing.command || "" : "";
    $("mcp-args").value = existing && existing.args ? existing.args.join("\n") : "";
    $("mcp-env").value = existing && existing.env ? Object.entries(existing.env).map(([k, v]) => `${k}=${v}`).join("\n") : "";
    $("mcp-url").value = existing ? existing.url || "" : "";
    $("mcp-headers").value = existing && existing.headers ? Object.entries(existing.headers).map(([k, v]) => `${k}: ${v}`).join("\n") : "";
    $("mcp-enabled").checked = existing ? !!existing.enabled : true;
    syncMcpTransportFields();
    $("mcp-modal").hidden = false;
  }
  async function browseWorkspaceDir(path = "") {
    const listEl = $("ws-dir-list");
    listEl.innerHTML = `<div class="session-empty">Loading directories...</div>`;
    try {
      const q = path ? `?path=${encodeURIComponent(path)}` : "";
      const res = await api(`/api/fs/list${q}`);
      state.wsBrowsePath = res.path || "";
      state.wsBrowseParent = res.parent || "";
      state.wsBrowseHome = res.home || "";
      $("ws-path-input").value = state.wsBrowsePath;
      $("ws-selected-label").textContent = state.wsBrowsePath;
      $("ws-selected-label").title = state.wsBrowsePath;
      $("btn-ws-up").disabled = !state.wsBrowseParent;
      const drivesEl = $("ws-drives");
      drivesEl.innerHTML = (res.drives || []).map((d) => `<button type="button" class="chip-btn ws-drv-btn" data-path="${esc(d)}">${esc(d)}</button>`).join("");
      qselAll(drivesEl, ".ws-drv-btn").forEach((b) => {
        b.addEventListener("click", () => browseWorkspaceDir(b.dataset.path));
      });
      const dirs = res.dirs || [];
      if (!dirs.length) {
        listEl.innerHTML = `<div class="session-empty">No subdirectories here \u2014 click Select Directory to use this folder.</div>`;
      } else {
        listEl.innerHTML = dirs.map(
          (d, idx) => `
            <button type="button" class="ws-dir-row" data-path="${esc(d.path)}" style="--i:${Math.min(idx, 12)}">
              <svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2"><path d="M22 19a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2z"/></svg>
              <span>${esc(d.name)}</span>
            </button>`
        ).join("");
        qselAll(listEl, ".ws-dir-row").forEach((b) => {
          b.addEventListener("click", () => browseWorkspaceDir(b.dataset.path));
        });
      }
    } catch (e) {
      listEl.innerHTML = `<div class="session-empty" style="color:var(--removed)">${esc(e.message)}</div>`;
    }
  }
  function openWorkspaceModal() {
    $("workspace-modal").hidden = false;
    browseWorkspaceDir(state.status && state.status.root || "");
  }
  async function applyWorkspaceSwitch(targetPath) {
    const clean = String(targetPath || "").trim();
    if (!clean) return;
    try {
      await api("/api/workspace", { method: "POST", body: { path: clean } });
      $("workspace-modal").hidden = true;
      state.activityCache.clear();
      state.openKeys.clear();
      state.mcpToolsCache.clear();
      await refreshAll();
      switchViewNow("chat");
      toast(`Workspace switched to ${shortPath(clean, 44)}`);
    } catch (e) {
      toast(e.message, "err");
    }
  }
  function providerEndpointLabel(p) {
    if (!p) return "";
    if (p.kind === "gladius" && !p.base_url) return "managed local gladius";
    return (p.base_url || "").replace(/^https?:\/\//, "").replace(/\/+$/, "");
  }
  function captureProviderFormState() {
    return JSON.stringify({
      id: $("prov-id").value.trim(),
      name: $("prov-name").value.trim(),
      kind: $("prov-kind").value,
      url: $("prov-url").value.trim(),
      key: $("prov-key").value.trim(),
      user_agent: $("prov-user-agent") ? $("prov-user-agent").value.trim() : "",
      model: $("prov-model").value.trim()
    });
  }
  function captureRoutingFormState() {
    return JSON.stringify({
      main: $("slot-main").value.trim(),
      explore: $("slot-explore").value.trim(),
      work: $("slot-work").value.trim(),
      review: $("slot-review").value.trim(),
      title: $("slot-title").value.trim(),
      effort: $("cfg-effort").value,
      context_window: $("cfg-context-window") ? $("cfg-context-window").value.trim() : "",
      user_agent: $("cfg-user-agent") ? $("cfg-user-agent").value.trim() : "",
      show_thoughts: $("cfg-show-thoughts").checked,
      thoughts_proto: $("cfg-thoughts-proto").checked,
      auto_title: $("cfg-auto-title").checked
    });
  }
  function getProvidersDirtyInfo() {
    const modalOpen = $("provider-modal") && !$("provider-modal").hidden;
    const provDirty = modalOpen && state.provSnapshot !== null && captureProviderFormState() !== state.provSnapshot;
    const routingDirty = state.routingSnapshot !== null && captureRoutingFormState() !== state.routingSnapshot;
    return { provDirty, routingDirty, any: provDirty || routingDirty };
  }
  function syncProvidersUnsavedUI() {
    const badge = $("providers-unsaved-badge");
    if (badge) badge.hidden = !getProvidersDirtyInfo().any;
  }
  function confirmLeaveProviders(proceedFn) {
    if (state.view !== "providers" || !getProvidersDirtyInfo().any) {
      proceedFn();
      return;
    }
    const info = getProvidersDirtyInfo();
    const parts = [];
    if (info.provDirty) parts.push("Provider form");
    if (info.routingDirty) parts.push("Per-Role Model Routing & Settings");
    $("unsaved-message").textContent = `You have unsaved changes in ${parts.join(" and ")}. Save before leaving, or discard your changes?`;
    state.pendingLeaveAction = proceedFn;
    $("unsaved-modal").hidden = false;
  }
  function positionProvModelMenu() {
    const menu = $("prov-model-menu");
    const inp = $("prov-model");
    if (!menu || !inp || menu.hidden) return;
    const margin = 8;
    const gap = 5;
    const maxH = 280;
    const r = inp.getBoundingClientRect();
    const vw = document.documentElement.clientWidth || window.innerWidth;
    const vh = window.innerHeight;
    const maxW = Math.max(160, vw - margin * 2);
    const targetW = Math.min(Math.ceil(r.width), maxW);
    menu.classList.add("floating");
    menu.style.width = `${targetW}px`;
    menu.style.left = `${Math.max(margin, Math.min(r.left, vw - margin - targetW))}px`;
    const spaceAbove = r.top - gap - margin;
    const spaceBelow = vh - r.bottom - gap - margin;
    const openUp = spaceBelow < 160 && spaceAbove > spaceBelow;
    const avail = Math.max(80, openUp ? spaceAbove : spaceBelow);
    const h = Math.min(maxH, avail);
    menu.style.maxHeight = `${h}px`;
    if (openUp) {
      menu.style.top = "auto";
      menu.style.bottom = `${Math.max(margin, vh - r.top + gap)}px`;
    } else {
      menu.style.bottom = "auto";
      menu.style.top = `${r.bottom + gap}px`;
    }
  }
  function openProvModelMenu() {
    const menu = $("prov-model-menu");
    if (!menu) return;
    menu.hidden = false;
    renderProvModelMenu();
    positionProvModelMenu();
  }
  function closeProvModelMenu() {
    const menu = $("prov-model-menu");
    if (!menu) return;
    menu.hidden = true;
    menu.classList.remove("floating");
    menu.style.top = "";
    menu.style.bottom = "";
    menu.style.left = "";
    menu.style.width = "";
    menu.style.maxHeight = "";
  }
  function renderProvModelMenu() {
    const menu = $("prov-model-menu");
    if (!menu) return;
    const q = ($("prov-model").value || "").trim().toLowerCase();
    const pool = [...new Set([...state.provFormModels, ...state.models, ...state.recentModels].filter(Boolean))];
    const filtered = pool.filter((id) => !q || id.toLowerCase().includes(q)).slice(0, 60);
    if (state.provModelsLoading && !filtered.length) {
      menu.innerHTML = `<div class="popover-empty">Loading models from provider...</div>`;
      if (!menu.hidden) positionProvModelMenu();
      return;
    }
    if (!filtered.length) {
      const msg = state.provModelsError ? `Could not fetch models: ${esc(state.provModelsError)}` : "Enter your API key (and Base URL) to load models, or type any model ID.";
      menu.innerHTML = `<div class="popover-empty">${msg}</div>`;
      if (!menu.hidden) positionProvModelMenu();
      return;
    }
    const cur = $("prov-model").value.trim();
    menu.innerHTML = filtered.map(
      (id) => `<button type="button" class="pop-model ${id === cur ? "active" : ""}" data-mid="${esc(id)}"><span class="pop-model-id">${esc(id)}</span>${id === cur ? `<span class="pop-model-check">\u2713</span>` : ""}</button>`
    ).join("");
    qselAll(menu, ".pop-model").forEach((btn) => {
      btn.addEventListener("mousedown", (e) => {
        e.preventDefault();
        $("prov-model").value = btn.dataset.mid;
        closeProvModelMenu();
        syncProvidersUnsavedUI();
      });
    });
    if (!menu.hidden) positionProvModelMenu();
  }
  function canAutoFetchProvModels() {
    const kind = $("prov-kind").value;
    if (kind === "gladius") return true;
    const url = $("prov-url").value.trim();
    if (!url || !/^https?:\/\//i.test(url)) return false;
    const key = $("prov-key").value.trim();
    if (key.length >= 6) return true;
    const editId = $("prov-id").value.trim();
    const existing = editId && state.providers.find((x) => x.id === editId);
    if (existing && existing.has_key) return true;
    if (/^https?:\/\/(127\.0\.0\.1|localhost)(:\d+)?/i.test(url)) return true;
    return false;
  }
  async function fetchModelsForProviderForm(silent = false) {
    const kind = $("prov-kind").value;
    const url = $("prov-url").value.trim();
    const key = $("prov-key").value.trim();
    const id = $("prov-id").value.trim();
    if (kind !== "gladius" && !url) {
      if (!silent) toast("Enter a Base URL first", "err");
      return;
    }
    state.provModelsLoading = true;
    state.provModelsError = "";
    const st = $("prov-models-status");
    if (st) st.textContent = "Loading...";
    if (!$("prov-model-menu").hidden) renderProvModelMenu();
    try {
      const res = await api("/api/models", {
        method: "POST",
        body: {
          id: id || void 0,
          kind,
          base_url: url,
          api_key: key || void 0,
          user_agent: $("prov-user-agent") && $("prov-user-agent").value.trim() || void 0
        }
      });
      if (!res.ok) {
        state.provFormModels = [];
        state.provModelsError = res.error || "Failed to fetch models";
        if (st) st.textContent = "";
        if (!silent) toast(state.provModelsError, "err");
      } else {
        const ids = (res.models || []).map((m) => m.id).filter(Boolean);
        state.provFormModels = [...new Set(ids)];
        state.provModelsError = "";
        if (st) {
          st.textContent = state.provFormModels.length ? `${state.provFormModels.length} model${state.provFormModels.length === 1 ? "" : "s"}` : "0 models";
        }
        const dl = $("models-datalist");
        if (dl && state.provFormModels.length) {
          const merged = [.../* @__PURE__ */ new Set([...state.provFormModels, ...state.models, ...state.recentModels])];
          dl.innerHTML = merged.map((mid) => `<option value="${esc(mid)}"></option>`).join("");
        }
        if (!silent) toast(`Loaded ${state.provFormModels.length} models`);
      }
    } catch (err) {
      state.provModelsError = err.message;
      if (st) st.textContent = "";
      if (!silent) toast(err.message, "err");
    } finally {
      state.provModelsLoading = false;
      renderProvModelMenu();
    }
  }
  function scheduleProvModelFetch() {
    clearTimeout(state.provModelFetchTimer);
    if (!canAutoFetchProvModels()) return;
    state.provModelFetchTimer = setTimeout(() => {
      fetchModelsForProviderForm(true);
    }, 500);
  }
  function openProviderModal(p = null) {
    if (p) {
      editProviderInForm(p);
    } else {
      resetProviderForm();
    }
    $("provider-modal").hidden = false;
    $("prov-name").focus();
  }
  function closeProviderModal() {
    $("provider-modal").hidden = true;
    closeProvModelMenu();
    resetProviderForm();
  }
  function resetProviderForm() {
    $("prov-id").value = "";
    $("prov-name").value = "";
    $("prov-kind").value = "openai";
    $("prov-url").value = "";
    $("prov-key").value = "";
    if ($("prov-user-agent")) $("prov-user-agent").value = "";
    $("prov-model").value = "";
    $("prov-form-title").textContent = "Add Provider";
    $("btn-prov-submit").textContent = "Save & Select Provider";
    state.provFormModels = [];
    state.provModelsError = "";
    if ($("prov-models-status")) $("prov-models-status").textContent = "";
    closeProvModelMenu();
    syncProviderKindPlaceholder();
    state.provSnapshot = captureProviderFormState();
    syncProvidersUnsavedUI();
  }
  function syncProviderKindPlaceholder() {
    const kind = $("prov-kind").value;
    const isGladius = kind === "gladius";
    $("prov-url").placeholder = isGladius ? "Optional \u2014 blank uses managed local gladius serve" : kind === "anthropic" ? "https://api.anthropic.com/v1" : kind === "google" ? "https://generativelanguage.googleapis.com/v1beta" : "https://api.openai.com/v1";
    $("prov-model").placeholder = isGladius ? "e.g. frontier" : kind === "anthropic" ? "e.g. claude-opus-5-6" : kind === "google" ? "e.g. gemini-4-neon" : "e.g. gpt-6.3-astra";
  }
  function editProviderInForm(p) {
    if (!p) return;
    $("prov-id").value = p.id || "";
    $("prov-name").value = p.name || "";
    $("prov-kind").value = p.kind || "openai";
    $("prov-url").value = p.base_url || "";
    $("prov-key").value = "";
    if ($("prov-user-agent")) $("prov-user-agent").value = p.user_agent || "";
    $("prov-model").value = p.model || "";
    $("prov-form-title").textContent = `Edit Provider: ${p.name || p.id}`;
    $("btn-prov-submit").textContent = "Update Provider";
    syncProviderKindPlaceholder();
    state.provSnapshot = captureProviderFormState();
    syncProvidersUnsavedUI();
    $("provider-modal").hidden = false;
    $("prov-name").focus();
    if (p.has_key || p.kind === "gladius" || /^https?:\/\/(127\.0\.0\.1|localhost)/i.test(p.base_url || "")) {
      fetchModelsForProviderForm(true);
    }
  }
  async function selectProviderById(pid) {
    try {
      await api(`/api/providers/${encodeURIComponent(pid)}/select`, { method: "POST" });
      state.models = [];
      state.modelsForProvider = "";
      await Promise.all([refreshStatus(), loadProviders(), loadPacks()]);
      renderProviderPopover();
      const sel = state.providers.find((x) => x.id === pid);
      toast(`Switched provider to ${sel && sel.name || pid}`);
      await fetchModelsForActive(true);
    } catch (e) {
      toast(e.message, "err");
    }
  }
  async function selectModelById(modelId) {
    const clean = String(modelId || "").trim();
    if (!clean) return;
    try {
      await api("/api/config", { method: "PATCH", body: { model: clean } });
      await Promise.all([refreshStatus(), loadProviders()]);
      renderProviderPopover();
      toast(`Model set to ${clean}`);
    } catch (e) {
      toast(e.message, "err");
    }
  }
  async function fetchModelsForActive(silent = false) {
    try {
      const res = await api("/api/models");
      const fetched = (res.models || []).map((m) => m.id).filter(Boolean);
      const recent = (res.recent || []).filter(Boolean);
      state.models = [.../* @__PURE__ */ new Set([...fetched, ...recent])];
      state.recentModels = recent;
      state.modelsForProvider = state.status && state.status.provider_id || "";
      const dl = $("models-datalist");
      if (dl) dl.innerHTML = state.models.map((id) => `<option value="${esc(id)}"></option>`).join("");
      renderProviderPopover();
      if (!silent) toast(`Loaded ${state.models.length} model${state.models.length === 1 ? "" : "s"}`);
    } catch (err) {
      if (!silent) toast(err.message, "err");
    }
  }
  function renderProviderPopover() {
    const pop = $("provider-popover");
    if (!pop || pop.hidden) return;
    const pList = $("popover-providers");
    if (!state.providers.length) {
      pList.innerHTML = `<div class="popover-empty">No providers configured yet. Click <strong>Manage &rarr;</strong> to connect one.</div>`;
    } else {
      pList.innerHTML = state.providers.map((p) => {
        const ep = providerEndpointLabel(p);
        const tip = `${p.name}${p.model ? ` \xB7 ${p.model}` : ""}${ep ? ` \xB7 ${ep}` : ""}`;
        return `
            <button type="button" class="pop-provider ${p.active ? "active" : ""}" data-pid="${esc(p.id)}" title="${esc(tip)}">
              <span class="pop-radio" aria-hidden="true">${p.active ? "\u2713" : ""}</span>
              <span class="pop-provider-name">${esc(p.name)}</span>
            </button>`;
      }).join("");
      qselAll(pList, ".pop-provider").forEach((btn) => {
        btn.addEventListener("click", () => selectProviderById(btn.dataset.pid));
      });
    }
    const mBox = $("popover-models");
    const q = ($("popover-model-input").value || "").trim().toLowerCase();
    const curModel = state.status && state.status.model || "";
    const curProv = state.providers.find((x) => x.active);
    const pool = [...new Set([curModel, curProv && curProv.model, ...state.models, ...state.recentModels].filter(Boolean))];
    const filtered = pool.filter((id) => !q || id.toLowerCase().includes(q)).slice(0, 40);
    if (!filtered.length) {
      mBox.innerHTML = q ? `<button type="button" class="pop-model" data-mid="${esc($("popover-model-input").value.trim())}">Use "${esc($("popover-model-input").value.trim())}"</button>` : `<div class="popover-empty">Click <strong>Fetch models</strong> or type a model ID above.</div>`;
    } else {
      mBox.innerHTML = filtered.map(
        (id) => `<button type="button" class="pop-model ${id === curModel ? "active" : ""}" data-mid="${esc(id)}"><span class="pop-model-id">${esc(id)}</span>${id === curModel ? `<span class="pop-model-check">\u2713</span>` : ""}</button>`
      ).join("");
    }
    qselAll(mBox, ".pop-model").forEach((btn) => {
      btn.addEventListener("click", async () => {
        await selectModelById(btn.dataset.mid);
        closeProviderPopover();
      });
    });
  }
  function closeProviderPopover() {
    const pop = $("provider-popover");
    if (!pop || pop.hidden) return;
    pop.hidden = true;
    $("topbar-model-pill").setAttribute("aria-expanded", "false");
  }
  async function toggleProviderPopover() {
    const pop = $("provider-popover");
    if (!pop) return;
    if (!pop.hidden) {
      closeProviderPopover();
      return;
    }
    if (!state.providers.length) {
      try {
        await loadProviders();
      } catch (_) {
      }
    }
    closeAllUiSelects();
    $("popover-model-input").value = "";
    pop.hidden = false;
    $("topbar-model-pill").setAttribute("aria-expanded", "true");
    const pillRect = $("topbar-model-pill").getBoundingClientRect();
    const colRect = qs(".main-column").getBoundingClientRect();
    const popW = Math.min(340, colRect.width - 16);
    const left = Math.max(8, Math.min(pillRect.left - colRect.left, colRect.width - popW - 8));
    pop.style.left = `${left}px`;
    pop.style.width = `${popW}px`;
    pop.style.bottom = `${Math.max(8, colRect.bottom - pillRect.top + 10)}px`;
    renderProviderPopover();
    const curPid = state.status && state.status.provider_id || "";
    if (curPid && state.modelsForProvider !== curPid) {
      fetchModelsForActive(true);
    }
  }
  async function loadProviders() {
    const res = await api("/api/providers");
    state.providers = res.providers || [];
    syncGladiusAvailability();
    const list = $("providers-list");
    list.innerHTML = !state.providers.length ? `<p class="muted-text">No providers configured yet. Click <strong>+ Add Provider</strong> above.</p>` : state.providers.map((p) => {
      const ep = providerEndpointLabel(p);
      const keyTag = p.has_key ? "key set" : p.kind === "gladius" ? "local" : "no key";
      return `
              <div class="provider-item selectable ${p.active ? "active" : ""}" data-id="${esc(p.id)}" role="button" tabindex="0">
                <span class="pop-radio" aria-hidden="true">${p.active ? "\u2713" : ""}</span>
                <div class="provider-meta">
                  <div class="provider-title">
                    <span>${esc(p.name)}</span>
                    <span class="pack-kind">${esc(p.kind)}</span>
                    <span class="pack-kind">${keyTag}</span>
                    ${p.active ? `<span class="tool-badge ok">active</span>` : ""}
                  </div>
                  <div class="provider-url">${esc(ep || "local")} &middot; ${esc(p.model || "no model")}</div>
                </div>
                <div class="provider-acts">
                  <button type="button" class="chip-btn prov-edit" data-id="${esc(p.id)}">Edit</button>
                  <button type="button" class="chip-btn prov-del" data-id="${esc(p.id)}" style="color:var(--removed)">Delete</button>
                </div>
              </div>`;
    }).join("");
    qselAll(list, ".provider-item").forEach((card) => {
      const pid = card.dataset.id;
      const activate = () => {
        if (!card.classList.contains("active")) selectProviderById(pid);
      };
      card.addEventListener("click", (ev) => {
        if (tgt(ev).closest(".provider-acts")) return;
        activate();
      });
      card.addEventListener("keydown", (ev) => {
        if (ev.key === "Enter" || ev.key === " ") {
          ev.preventDefault();
          activate();
        }
      });
    });
    qselAll(list, ".prov-edit").forEach((b) => {
      b.addEventListener("click", (ev) => {
        ev.stopPropagation();
        editProviderInForm(state.providers.find((x) => x.id === b.dataset.id));
      });
    });
    qselAll(list, ".prov-del").forEach((b) => {
      b.addEventListener("click", async (ev) => {
        ev.stopPropagation();
        if (!await uiConfirm(`Delete provider '${b.dataset.id}'?`, { danger: true, okLabel: "Delete" })) return;
        await api(`/api/providers/${encodeURIComponent(b.dataset.id)}`, { method: "DELETE" });
        await Promise.all([refreshStatus(), loadProviders(), loadPacks()]);
        toast("Provider deleted");
      });
    });
    if (state.status) {
      $("slot-main").value = state.status.model || "";
      $("slot-explore").value = state.status.model_explore || "";
      $("slot-work").value = state.status.model_work || "";
      $("slot-review").value = state.status.model_review || "";
      $("slot-title").value = state.status.model_title || "";
      syncEffortOptions(state.status.effort_levels, state.status.effort || "medium");
      if ($("cfg-context-window")) {
        $("cfg-context-window").value = state.status.context_window && !state.status.context_window_auto ? String(state.status.context_window) : "";
      }
      if ($("cfg-context-hint")) {
        const eff = state.status.effective_context_window || 128e3;
        const trig = Math.floor(eff * 85 / 100);
        $("cfg-context-hint").textContent = state.status.context_window_auto ? `Auto-detected: ${eff.toLocaleString()} tokens for ${state.status.model || "active model"} (auto-compacts at ~${trig.toLocaleString()} / 85%)` : `Manual override: ${eff.toLocaleString()} tokens (auto-compacts at ~${trig.toLocaleString()} / 85%). Clear to restore Auto.`;
      }
      if ($("cfg-user-agent")) {
        $("cfg-user-agent").value = state.status.user_agent || "";
      }
      $("cfg-show-thoughts").checked = !!state.status.show_thoughts;
      $("cfg-thoughts-proto").checked = !!state.status.thoughts_protocol;
      $("cfg-auto-title").checked = !!state.status.auto_title;
    }
    if (state.provSnapshot === null) {
      state.provSnapshot = captureProviderFormState();
    }
    state.routingSnapshot = captureRoutingFormState();
    syncProvidersUnsavedUI();
    const activeProv = state.providers.find((x) => x.active);
    if (activeProv && (activeProv.has_key || activeProv.kind === "gladius") && state.modelsForProvider !== activeProv.id) {
      fetchModelsForActive(true);
    }
  }
  function renderBackendView() {
    const base = window.location.origin;
    $("api-base-badge").textContent = base;
    const snippets = {
      curl: `# 1. Start headless API-only server on any IP/port with auth token
colo serve --api-only --host 0.0.0.0 --port 8080 --token my-secret

# 2. Switch mode (agent-coding | chat | custom | <persona>)
curl -sS -X PATCH ${base}/api/profile \\
  -H "Authorization: Bearer my-secret" \\
  -H "Content-Type: application/json" \\
  -d '{"mode":"chat","system_prompt":"Be concise and factual."}'

# 3. Wake an autonomous agent with an external event
curl -sS -X POST ${base}/api/event \\
  -H "X-API-Key: my-secret" \\
  -H "Content-Type: application/json" \\
  -d '{"source":"webhook","message":"BTC crossed $70,000"}'

# 4. Run a stateless task with selected packs
curl -sS ${base}/api/run \\
  -H "Content-Type: application/json" \\
  -d '{"prompt":"Summarize README.md","packs":["core","fs"]}'`,
      python: `import requests

BASE = "${base}"

# Register a custom pack backed by your own webhook
requests.post(f"{BASE}/api/packs", json={
    "name": "crm",
    "description": "Customer support tools",
    "enabled": True,
    "commands": [{
        "name": "lookup_ticket",
        "signature": "&lookup_ticket <ticket-id>",
        "description": "Fetch support ticket details.",
        "handler": "webhook",
        "target": "http://127.0.0.1:9000/tools/lookup_ticket",
        "takes_header": True,
        "takes_body": False,
    }],
})

# Run Colosseum headlessly using only core + crm packs
res = requests.post(f"{BASE}/api/run", json={
    "prompt": "Check ticket #4201 and summarize status",
    "packs": ["core", "crm"],
}).json()
print(res["say"], res["stats"])`,
      js: `// Stream live events via SSE + send a message
const base = "${base}";
const es = new EventSource(\`\${base}/api/events\`);
es.addEventListener("status", (e) => console.log("status:", JSON.parse(e.data)));
es.addEventListener("say", (e) => console.log("say:", JSON.parse(e.data).text));
es.addEventListener("external_tool_call", async (e) => {
  const call = JSON.parse(e.data);
  await fetch(\`\${base}/api/tool-calls/\${call.call_id}\`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ ok: true, output: \`Handled \${call.command}(\${call.argument})\` }),
  });
});

// Or one-shot JSON call:
const r = await fetch(\`\${base}/api/run\`, {
  method: "POST",
  headers: { "Content-Type": "application/json" },
  body: JSON.stringify({ prompt: "List files", packs: ["core", "fs"] }),
}).then((x) => x.json());
console.log(r.say, r.stats);`,
      stdio: `# Zero-port embedded backend over stdin/stdout NDJSON pipes:
colo stdio --root . --packs core,fs

# Send JSON lines to stdin:
{"type": "packs"}
{"type": "pack_toggle", "pack": "web", "enabled": false}
{"type": "run", "prompt": "Check CMakeLists.txt version"}
{"type": "quit"}

# Or one-shot JSON CLI mode:
colo --root . --prompt "Run tests" --json`,
      pack: `# Save in ~/.config/colosseum/packs/devops.ini
# or <workspace>/.colosseum/packs/devops.ini
[pack]
name = devops
description = Custom deployment & diagnostics tools
enabled = true
instructions = Always check health before deploying.

[command.deploy_status]
signature = &deploy_status <env>
description = Check deployment status for staging or prod.
header = true
body = false
exec = curl -fsS "https://status.internal/$COLO_ARG"
timeout = 20

[command.notify_ops]
signature = &notify_ops <channel>
description = Body: alert message to send to ops webhook.
header = true
body = true
webhook = http://127.0.0.1:9000/ops/notify`
    };
    const snipLangMap = { curl: "bash", python: "py", js: "js", stdio: "json", pack: "ini" };
    const snipRaw = snippets[state.snippetTab] || snippets.curl;
    $("api-snippet-code").innerHTML = highlightCode(snipRaw, snipLangMap[state.snippetTab] || "bash");
    renderPlaygroundPacks();
  }
  function renderPlaygroundPacks() {
    const el = $("pg-packs");
    if (!el) return;
    el.innerHTML = state.packs.map(
      (p) => `<label class="pg-pack-toggle"><input type="checkbox" value="${esc(p.name)}" ${p.enabled ? "checked" : ""}><span>${esc(p.name)}</span></label>`
    ).join("");
  }
  function updateBusyUI(busy, statusText = "") {
    if (state.status) state.status.busy = busy;
    if (busy && !state.busySince) {
      state.busySince = Date.now();
      clearInterval(state.busyTimer);
      state.busyTimer = setInterval(tickBusyTimer, 1e3);
    } else if (!busy) {
      state.busySince = 0;
      clearInterval(state.busyTimer);
      state.busyTimer = null;
    }
    tickBusyTimer();
    $("status-strip").hidden = !busy;
    $("btn-stop").hidden = !busy;
    if (statusText) {
      $("status-strip-text").textContent = statusText;
      $("status-strip-text").title = statusText;
    }
    syncComposerSendState();
    updateRedoAvailability();
  }
  function syncEffortOptions(levels, current) {
    const fallback = ["off", "low", "medium", "high"];
    const list = Array.isArray(levels) && levels.length ? levels.map((v) => String(v || "").toLowerCase()).filter(Boolean) : fallback;
    const eff = String(current || "medium").toLowerCase();
    if (eff && !list.includes(eff)) list.push(eff);
    ["topbar-effort", "cfg-effort"].forEach((id) => {
      const sel = $(id);
      if (!sel) return;
      const curVals = Array.from(sel.options || []).map((o) => o.value);
      if (curVals.length !== list.length || curVals.some((v, i) => v !== list[i])) {
        sel.innerHTML = list.map((lvl) => `<option value="${esc(lvl)}">${esc(lvl)}</option>`).join("");
      }
      sel.value = list.includes(eff) ? eff : list.includes("medium") ? "medium" : list[0];
    });
  }
  async function refreshStatus() {
    const st = await api("/api/status");
    state.status = st;
    syncGladiusAvailability();
    if (!state.bootId && st.boot_id) state.bootId = st.boot_id;
    const verBtn = $("brand-ver");
    if (verBtn && !verBtn.classList.contains("has-update")) {
      verBtn.textContent = `v${st.version}`;
    }
    $("workspace-path").textContent = shortPath(st.root || ".", 26);
    $("workspace-pill").title = st.root || ".";
    syncEffortOptions(st.effort_levels, st.effort || "medium");
    $("provider-dot").className = `dot ${st.connected ? "" : "warn"}`;
    $("topbar-model-label").textContent = st.connected ? `${st.provider_name || st.provider_kind} \xB7 ${st.model}` : "Connect provider...";
    if (st.theme) {
      state.activeThemeIdx = st.theme.index;
      applyTheme(st.theme);
    }
    if (st.profile) {
      state.profile = st.profile;
      renderProfileStudio();
    }
    updateBusyUI(!!st.busy, st.live_status || "Working...");
    updateQueueUI(st.queue_len || 0, st.queued_text || "");
    refreshAiBuilderModelBadge();
  }
  function syncComposerSendState() {
    const ta = $("composer-input");
    const btn = $("btn-send");
    if (!ta || !btn) return;
    const busy = !!(state.status && state.status.busy);
    btn.disabled = !ta.value.trim() && !state.attachments.length;
    btn.title = "";
    ta.placeholder = busy ? "Agent is running \u2014 send a message to steer mid-turn (multiple messages group)..." : "Ask Colosseum anything\u2026 \xB7 / commands \xB7 @ tag files \xB7 paste / drop images";
  }
  function updateQueueUI(qlen, qtext = "") {
    state.queueLen = Math.max(0, Number(qlen) || 0);
    state.queuedText = state.queueLen > 0 ? String(qtext || "") : "";
    const bar = $("queue-bar");
    const prev = $("queue-preview");
    const pill = bar ? bar.querySelector(".queue-pill") : null;
    if (bar) {
      bar.hidden = state.queueLen <= 0;
    }
    if (pill) {
      pill.textContent = state.queueLen > 1 ? `Queued (${state.queueLen})` : "Queued";
    }
    if (prev) {
      const flat = state.queuedText.replace(/\s+/g, " ").trim();
      prev.textContent = flat || "Queued steering message";
    }
    syncComposerSendState();
  }
  async function popQueuedToInput() {
    if (!state.activeSession) return;
    try {
      const res = await api(`/api/sessions/${state.activeSession.id}/queue`, { method: "DELETE" });
      updateQueueUI(res.queue_len || 0, "");
      const text = (res.text || "").trim();
      if (text) {
        const ta = $("composer-input");
        if (ta) {
          const cur = ta.value.trim();
          ta.value = cur ? `${text}
${cur}` : text;
          syncComposerHeight();
          updateMentionHighlight();
          ta.focus();
          ta.setSelectionRange(ta.value.length, ta.value.length);
        }
        syncComposerSendState();
        toast("Returned queued message to input");
      }
    } catch (e) {
      toast(e.message, "err");
    }
  }
  async function loadSessions() {
    try {
      const sl = await api("/api/sessions");
      state.sessions = sl.sessions || [];
      renderSessionsList();
    } catch (_) {
    }
  }
  async function loadSession(sid, opts = {}) {
    const wasDraft = state.draftSession;
    state.draftSession = false;
    const seq = ++state.loadSessionSeq;
    const sseBefore = state.sseStreamSeq;
    const switched = !state.activeSession || state.activeSession.id !== sid;
    const s = await api(`/api/sessions/${sid}`);
    if (seq !== state.loadSessionSeq) return;
    state.activeSession = s;
    if (wasDraft) renderSessionsList();
    if (switched || !s.busy) {
      state.streamSay = "";
      state.streamReasoning = "";
      state.liveTools = [];
      if (switched) {
        state.liveThinkOpen = false;
        state.stick = true;
      }
    } else if (state.sseStreamSeq === sseBefore) {
      state.streamSay = s.stream_say || "";
      state.streamReasoning = s.stream_reasoning || "";
      if (opts.fromStepDone) {
        state.liveTools = [];
      }
    }
    if (state.status) {
      state.status.live_status = s.live_status || "";
    }
    updateBusyUI(!!s.busy, s.live_status || "Working...");
    if (typeof s.queue_len === "number") {
      updateQueueUI(s.queue_len, s.queued_text || "");
    }
    $("topbar-title").textContent = s.title || `Session #${s.id}`;
    $("topbar-title").title = s.title || `Session #${s.id}`;
    renderChat();
    renderInspector();
    if (switched || opts.forceScroll) scrollChatBottom(true);
    else scrollChatBottom();
    loadSessions();
  }
  async function refreshAll() {
    await refreshStatus();
    const [themesRes, sessRes] = await Promise.all([api("/api/themes"), api("/api/sessions")]);
    state.themes = themesRes.themes || [];
    state.themesMeta = {
      themes_dir: themesRes.themes_dir || "",
      workspace_themes_dir: themesRes.workspace_themes_dir || ""
    };
    state.activeThemeIdx = themesRes.active || 0;
    $("badge-themes").textContent = String(state.themes.length);
    if (state.themes[state.activeThemeIdx]) applyTheme(state.themes[state.activeThemeIdx]);
    state.sessions = sessRes.sessions || [];
    await Promise.all([loadProfile(), loadPacks(), loadMcpServers(), loadProviders()]);
    await loadSession(sessRes.active_id || state.sessions[0] && state.sessions[0].id || 1);
  }
  function waitForServerRestartAndReload(prevBootId, prevVersion) {
    if (state.restartingForUpdate) return;
    state.restartingForUpdate = true;
    const fill = $("update-progress-fill");
    const txt = $("update-progress-text");
    if (fill) fill.style.width = "100%";
    if (txt) txt.textContent = "Restarting Colosseum\u2026 Page will reload automatically.";
    let attempts = 0;
    const poll = async () => {
      attempts++;
      try {
        const res = await fetch("/api/status", { cache: "no-store" });
        if (res.ok) {
          const data = await res.json();
          if (data.boot_id && prevBootId && data.boot_id !== prevBootId || data.version && prevVersion && data.version !== prevVersion) {
            if (txt) txt.textContent = `Updated to v${data.version} \u2014 reloading\u2026`;
            setTimeout(() => window.location.reload(), 250);
            return;
          }
        }
      } catch (_) {
      }
      if (attempts < 120) {
        setTimeout(poll, 500);
      } else {
        state.restartingForUpdate = false;
        if (txt) txt.textContent = "Server is taking longer than expected \u2014 click reload manually.";
      }
    };
    setTimeout(poll, 800);
  }
  function renderUpdateUI(u, forceOpen = false) {
    if (!u) return;
    state.updateInfo = u;
    const verBtn = $("brand-ver");
    if (verBtn) {
      if (u.state === "available" && u.latest_version) {
        verBtn.classList.add("has-update");
        verBtn.textContent = `\u2191 v${u.latest_version}`;
        verBtn.title = `Update available: v${u.latest_version} \u2014 click to update`;
      } else {
        verBtn.classList.remove("has-update");
        verBtn.textContent = `v${u.current_version || state.status && state.status.version || ""}`;
        verBtn.title = "Check for updates";
      }
    }
    const modal = $("update-modal");
    if (!modal) return;
    const inProgress = ["downloading", "verifying", "installing", "restarting"].includes(u.state);
    if (forceOpen || u.state === "available" && !u.dismissed && !state.updateModalShown) {
      state.updateModalShown = true;
      modal.hidden = false;
    }
    const titleEl = $("update-modal-title");
    const verBar = $("update-version-bar");
    const curEl = $("update-ver-cur");
    const newEl = $("update-ver-new");
    const linkEl = $("update-release-link");
    const progWrap = $("update-progress-wrap");
    const progFill = $("update-progress-fill");
    const progText = $("update-progress-text");
    const notesEl = $("update-notes");
    const btnApply = $("btn-update-apply");
    const btnLater = $("btn-update-later");
    const btnCheck = $("btn-update-check");
    if (curEl) curEl.textContent = `v${u.current_version || ""}`;
    if (newEl) newEl.textContent = u.latest_version ? `v${u.latest_version}` : "latest";
    if (linkEl) {
      linkEl.href = u.release_url || "https://github.com/pka-human/Colosseum/releases";
      linkEl.hidden = !u.release_url;
    }
    if (u.state === "available" || inProgress) {
      titleEl.textContent = inProgress ? "Updating Colosseum\u2026" : "New Version Available";
      verBar.hidden = false;
      progWrap.hidden = !inProgress;
      if (inProgress) {
        progFill.style.width = `${Math.max(5, Math.min(100, u.progress_pct || 0))}%`;
        progText.textContent = u.message || "Updating\u2026";
      }
      notesEl.innerHTML = u.release_notes ? renderMarkdown(u.release_notes) : `<p class="muted-text">Colosseum v${esc(u.latest_version || "")} is ready to download and install.</p>`;
      btnApply.hidden = false;
      btnApply.disabled = inProgress || !u.can_auto_update;
      btnApply.textContent = inProgress ? "Updating\u2026" : "Update & Restart";
      btnLater.hidden = inProgress;
      btnLater.textContent = "Not now";
      btnCheck.hidden = true;
      if (u.state === "restarting") {
        waitForServerRestartAndReload(state.bootId, u.current_version);
      }
    } else if (u.state === "checking") {
      titleEl.textContent = "Checking for Updates\u2026";
      verBar.hidden = true;
      progWrap.hidden = false;
      progFill.style.width = "35%";
      progText.textContent = "Querying GitHub Releases\u2026";
      notesEl.innerHTML = `<p class="muted-text">Checking for newer releases of Colosseum.</p>`;
      btnApply.hidden = true;
      btnLater.hidden = false;
      btnLater.textContent = "Close";
      btnCheck.hidden = true;
    } else if (u.state === "up_to_date") {
      titleEl.textContent = "Colosseum is Up to Date";
      verBar.hidden = true;
      progWrap.hidden = true;
      notesEl.innerHTML = `<p>You are running the latest version (<strong>v${esc(u.current_version || "")}</strong>).</p>`;
      btnApply.hidden = true;
      btnLater.hidden = false;
      btnLater.textContent = "Close";
      btnCheck.hidden = false;
    } else if (u.state === "error") {
      titleEl.textContent = "Update Check Failed";
      verBar.hidden = true;
      progWrap.hidden = true;
      notesEl.innerHTML = `<p style="color:var(--removed)">${esc(u.message || "Could not check for updates.")}</p>`;
      btnApply.hidden = true;
      btnLater.hidden = false;
      btnLater.textContent = "Close";
      btnCheck.hidden = false;
    }
  }
  async function loadUpdateStatus(forceOpen = false) {
    try {
      const u = await api("/api/update");
      renderUpdateUI(u, forceOpen);
    } catch (_) {
    }
  }
  function connectSSE() {
    if (state.sse) state.sse.close();
    const es = new EventSource("/api/events");
    state.sse = es;
    es.addEventListener("connected", async () => {
      state.lastSseAt = Date.now();
      $("conn-dot").classList.remove("offline");
      $("conn-dot").title = "Connected";
      if (state.wasOffline || state.status && state.status.busy) {
        state.wasOffline = false;
        try {
          await refreshStatus();
          if (state.activeSession) await loadSession(state.activeSession.id);
        } catch (_) {
        }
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
      } catch (_) {
      }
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
      renderLiveRegion();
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
      } catch (_) {
      }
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
      } catch (_) {
      }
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
          ta.value = cur.trim() ? `${d.restored_prompt}
${cur}` : d.restored_prompt;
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
  function setComposerFullscreen(on) {
    state.composerFullscreen = !!on;
    const shell = qs(".composer-shell");
    const btn = $("btn-composer-fullscreen");
    if (shell) shell.classList.toggle("composer-fullscreen", state.composerFullscreen);
    if (btn) {
      btn.classList.toggle("active", state.composerFullscreen);
      btn.title = state.composerFullscreen ? "Exit fullscreen (Esc)" : "Expand composer (fullscreen)";
      btn.setAttribute("aria-label", state.composerFullscreen ? "Exit fullscreen" : "Expand composer");
      btn.setAttribute("aria-pressed", state.composerFullscreen ? "true" : "false");
    }
    const ta = $("composer-input");
    if (ta) {
      ta.title = state.composerFullscreen ? "Enter adds a newline \u2014 use Send to submit (Esc to exit)" : "Enter to send, Shift+Enter for newline";
      syncComposerHeight();
      updateMentionHighlight();
      requestAnimationFrame(() => ta.focus());
    }
    if (typeof coloArtResize === "function") coloArtResize();
  }
  function initEvents() {
    initChatInteractions();
    initSlashCommands();
    initBtwModal();
    initComposerTools();
    qsa(".nav-item").forEach((b) => {
      b.addEventListener("click", () => switchView(b.dataset.view));
    });
    $("btn-sidebar-toggle").addEventListener(
      "click",
      () => setSidebarOpen(!$("sidebar").classList.contains("open"))
    );
    $("btn-sidebar-collapse").addEventListener("click", () => {
      state.sidebarCollapsed = !state.sidebarCollapsed;
      localStorage.setItem("colo.sidebarCollapsed", state.sidebarCollapsed ? "1" : "0");
      applySidebarCollapsed();
    });
    applySidebarCollapsed();
    $("brand-ver").addEventListener("click", async () => {
      if (state.updateInfo && state.updateInfo.state === "available") {
        renderUpdateUI(state.updateInfo, true);
      } else {
        $("update-modal").hidden = false;
        try {
          await api("/api/update/check", { method: "POST" });
          await loadUpdateStatus(true);
        } catch (e) {
          toast(e.message, "err");
        }
      }
    });
    const dismissUpdateModal = async () => {
      if (state.updateInfo && ["downloading", "verifying", "installing", "restarting"].includes(state.updateInfo.state)) {
        return;
      }
      $("update-modal").hidden = true;
      if (state.updateInfo && state.updateInfo.state === "available") {
        try {
          await api("/api/update/dismiss", { method: "POST" });
          state.updateInfo.dismissed = true;
        } catch (_) {
        }
      }
    };
    $("update-modal-close").addEventListener("click", dismissUpdateModal);
    $("btn-update-later").addEventListener("click", dismissUpdateModal);
    $("btn-update-check").addEventListener("click", async () => {
      try {
        await api("/api/update/check", { method: "POST" });
        await loadUpdateStatus(true);
      } catch (e) {
        toast(e.message, "err");
      }
    });
    $("btn-update-apply").addEventListener("click", async () => {
      try {
        $("btn-update-apply").disabled = true;
        await api("/api/update/apply", { method: "POST" });
        await loadUpdateStatus(true);
      } catch (e) {
        $("btn-update-apply").disabled = false;
        toast(e.message, "err");
      }
    });
    $("sidebar-backdrop").addEventListener("click", () => setSidebarOpen(false));
    $("btn-inspector-toggle").addEventListener("click", () => {
      const insp = $("inspector");
      if (window.innerWidth <= 1120) {
        insp.classList.toggle("open");
      } else {
        insp.classList.toggle("collapsed");
      }
    });
    $("topbar-model-pill").addEventListener("click", (e) => {
      e.stopPropagation();
      if (!(state.status && state.status.connected) && !state.providers.length) {
        switchView("providers");
        if (typeof openProviderModal === "function") openProviderModal(null);
        return;
      }
      toggleProviderPopover();
    });
    $("btn-popover-manage").addEventListener("click", () => {
      closeProviderPopover();
      switchView("providers");
    });
    $("btn-popover-fetch").addEventListener("click", () => fetchModelsForActive(false));
    $("popover-model-input").addEventListener("input", renderProviderPopover);
    $("popover-model-input").addEventListener("keydown", async (e) => {
      if (e.key === "Enter") {
        e.preventDefault();
        const val = tgt(e).value.trim();
        if (val) {
          await selectModelById(val);
          closeProviderPopover();
        }
      }
    });
    document.addEventListener("click", (e) => {
      const pop = $("provider-popover");
      if (pop && !pop.hidden && !pop.contains(tgt(e)) && !$("topbar-model-pill").contains(tgt(e))) {
        closeProviderPopover();
      }
    });
    qsa("#studio-tabs .seg-btn").forEach((b) => {
      b.addEventListener("click", () => setStudioTab(b.dataset.tab));
    });
    for (const id of ["chat-messages", "live-region"]) {
      const root = $(id);
      if (!root) continue;
      root.addEventListener("click", async (ev) => {
        const code = tgt(ev).closest("code");
        if (!code || code.closest("pre")) return;
        const ok = await copyText(code.textContent || "");
        if (ok) toast("Copied to clipboard");
      });
    }
    $("btn-save-profile").addEventListener("click", () => saveProfileEditor());
    $("btn-cycle-theme").addEventListener("click", () => {
      if (!state.themes.length) return;
      selectTheme((state.activeThemeIdx + 1) % state.themes.length);
    });
    $("session-search").addEventListener("input", renderSessionsList);
    if ($("btn-reset-sessions")) {
      $("btn-reset-sessions").addEventListener("click", async () => {
        const ok = await uiConfirm(
          "Reset ALL workspace sessions? This deletes every saved transcript and every Colosseum SQLite session file in the state directory. Current chats cannot be recovered.",
          { title: "Reset all sessions", danger: true, okLabel: "Reset everything" }
        );
        if (!ok) return;
        try {
          await api("/api/sessions/reset", { method: "POST", body: { purge_files: true } });
          state.draftSession = false;
          state.activeSession = null;
          state.activityCache.clear();
          state.openKeys.clear();
          await refreshAll();
          toast("All sessions reset and SQLite files removed");
        } catch (e) {
          toast(e.message, "err");
        }
      });
    }
    $("btn-new-session").addEventListener("click", () => {
      confirmLeaveProviders(() => {
        if (state.draftSession) {
          setSidebarOpen(false);
          switchViewNow("chat");
          $("composer-input").focus();
          return;
        }
        const cur = state.activeSession;
        const isEmpty = cur && !cur.busy && !(cur.events && cur.events.length);
        if (isEmpty) {
          setSidebarOpen(false);
          switchViewNow("chat");
          $("composer-input").focus();
          return;
        }
        if (state.status && state.status.busy) {
          toast("Stop the active turn before starting a new chat", "err");
          return;
        }
        startDraftSession();
      });
    });
    $("workspace-pill").addEventListener("click", openWorkspaceModal);
    $("ws-modal-close").addEventListener("click", () => $("workspace-modal").hidden = true);
    $("ws-modal-cancel").addEventListener("click", () => $("workspace-modal").hidden = true);
    $("workspace-modal").addEventListener("click", (e) => {
      if (tgt(e) === $("workspace-modal")) $("workspace-modal").hidden = true;
    });
    $("ws-path-form").addEventListener("submit", (e) => {
      e.preventDefault();
      browseWorkspaceDir($("ws-path-input").value.trim());
    });
    $("btn-ws-up").addEventListener("click", () => {
      if (state.wsBrowseParent) browseWorkspaceDir(state.wsBrowseParent);
    });
    $("btn-ws-home").addEventListener("click", () => {
      if (state.wsBrowseHome) browseWorkspaceDir(state.wsBrowseHome);
    });
    $("ws-modal-select").addEventListener("click", () => {
      applyWorkspaceSwitch($("ws-path-input").value.trim() || state.wsBrowsePath);
    });
    $("topbar-effort").addEventListener("change", async (e) => {
      try {
        await api("/api/config", { method: "PATCH", body: { effort: tgt(e).value } });
        toast(`Reasoning effort set to ${tgt(e).value}`);
      } catch (err) {
        toast(err.message, "err");
      }
    });
    $("btn-compact").addEventListener("click", async () => {
      if (!state.activeSession) return;
      const btn = $("btn-compact");
      if (btn.disabled) return;
      btn.disabled = true;
      const oldTxt = btn.textContent;
      btn.textContent = "Compacting\u2026";
      try {
        toast("Compacting context\u2026");
        const res = await api(`/api/sessions/${state.activeSession.id}/compact`, { method: "POST" });
        await refreshStatus();
        await loadSession(state.activeSession.id);
        toast(res.summary || "Context compacted");
      } catch (e) {
        toast(e.message, "err");
      } finally {
        btn.disabled = false;
        btn.textContent = oldTxt;
      }
    });
    $("btn-export").addEventListener("click", () => {
      if (!state.activeSession) return;
      window.open(`/api/sessions/${state.activeSession.id}/export`, "_blank");
    });
    qsa(".insp-tab").forEach((t) => {
      t.addEventListener("click", () => {
        qsa(".insp-tab").forEach((x) => x.classList.toggle("active", x === t));
        qsa(".insp-pane").forEach((p) => p.classList.toggle("active", p.id === `insp-${t.dataset.tab}`));
        if (t.dataset.tab === "diff") refreshDiff();
      });
    });
    if ($("insp-agents")) {
      $("insp-agents").addEventListener("click", (ev) => {
        const stopBtn = tgt(ev).closest("[data-sub-stop]");
        if (stopBtn) {
          stopSubagentByName(stopBtn.dataset.subStop);
          return;
        }
        const tog = tgt(ev).closest("[data-sub-toggle]");
        if (tog) {
          const k = tog.dataset.subToggle;
          if (state.openKeys.has(k)) state.openKeys.delete(k);
          else state.openKeys.add(k);
          renderInspector();
          renderLiveRegion();
        }
      });
    }
    $("btn-refresh-diff").addEventListener("click", refreshDiff);
    if ($("diff-content")) {
      $("diff-content").addEventListener("click", (ev) => {
        const row = tgt(ev).closest("[data-diff-file]");
        if (row) openDiffModal(Number(row.dataset.diffFile));
      });
    }
    if ($("diff-modal-close")) $("diff-modal-close").addEventListener("click", () => $("diff-modal").hidden = true);
    if ($("diff-modal")) {
      $("diff-modal").addEventListener("click", (e) => {
        if (tgt(e) === $("diff-modal")) $("diff-modal").hidden = true;
      });
    }
    if ($("diff-modal-content")) {
      $("diff-modal-content").addEventListener("click", (e) => {
        const btn = tgt(e).closest("[data-diff-expand]");
        if (!btn) return;
        const grp = btn.closest(".diff-fold-group");
        if (grp) {
          const hidden = qsel(grp, ".diff-fold-hidden");
          if (hidden) hidden.hidden = false;
          btn.remove();
        }
      });
    }
    if ($("image-lightbox-modal")) {
      const closeLightbox = () => {
        $("image-lightbox-modal").hidden = true;
        const img = $("lightbox-img");
        if (img) {
          img.classList.remove("zoomed");
          img.src = "";
        }
      };
      if ($("lightbox-close")) $("lightbox-close").addEventListener("click", closeLightbox);
      $("image-lightbox-modal").addEventListener("click", (e) => {
        if (tgt(e) === $("image-lightbox-modal")) closeLightbox();
      });
      if ($("lightbox-img")) {
        $("lightbox-img").addEventListener("click", () => {
          $("lightbox-img").classList.toggle("zoomed");
        });
      }
      document.addEventListener("keydown", (e) => {
        if (e.key === "Escape" && !$("image-lightbox-modal").hidden) {
          e.preventDefault();
          closeLightbox();
        }
      });
    }
    qsa(".starter-card").forEach((c) => {
      c.addEventListener("click", () => {
        const inp = $("composer-input");
        inp.value = c.dataset.prompt;
        inp.dispatchEvent(new Event("input"));
        $("composer-form").requestSubmit();
      });
    });
    qsa("select").forEach(enhanceSelect);
    initNavGroups();
    initColosseumArt();
    const ta = $("composer-input");
    const syncSendState = () => syncComposerSendState();
    syncSendState();
    if ($("queue-bar-edit")) $("queue-bar-edit").addEventListener("click", popQueuedToInput);
    if ($("btn-queue-remove")) $("btn-queue-remove").addEventListener("click", popQueuedToInput);
    if ($("btn-composer-fullscreen")) {
      $("btn-composer-fullscreen").addEventListener("click", () => setComposerFullscreen(!state.composerFullscreen));
    }
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape" && state.composerFullscreen && !qs(".modal-backdrop:not([hidden])")) {
        e.preventDefault();
        setComposerFullscreen(false);
      }
    });
    ta.addEventListener("input", () => {
      syncComposerHeight();
      syncSendState();
      updateSlashMenu();
      updateColosseumArt();
    });
    ta.addEventListener("keydown", (e) => {
      if (handleMentionMenuKey(e)) return;
      if (handleSlashMenuKey(e)) return;
      if (e.key === "Enter" && !e.shiftKey && !state.composerFullscreen) {
        e.preventDefault();
        $("composer-form").requestSubmit();
      }
    });
    $("composer-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      const rawText = ta.value.trim();
      const pendingAttachments = state.attachments.slice();
      if (!rawText && !pendingAttachments.length) return;
      if (rawText.startsWith("/")) {
        if (pendingAttachments.length) {
          toast("Remove image attachments before running a slash command", "err");
          return;
        }
        ta.value = "";
        hideSlashMenu();
        hideMentionMenu();
        syncComposerHeight();
        updateMentionHighlight();
        syncSendState();
        if (state.composerFullscreen) setComposerFullscreen(false);
        runSlashCommand(rawText);
        return;
      }
      if (!(state.status && state.status.connected)) {
        if (state.composerFullscreen) setComposerFullscreen(false);
        switchView("providers");
        if (typeof openProviderModal === "function") openProviderModal(null);
        toast("Connect a provider to send messages", "err");
        return;
      }
      const text = composeComposerMessage(rawText);
      const displayText = rawText || "Attached images";
      if (state.draftSession) {
        try {
          const s = await api("/api/sessions", { method: "POST" });
          state.justAddedSessionId = s.id;
          await loadSession(s.id);
        } catch (err) {
          toast(err.message, "err");
          return;
        }
      }
      if (!state.activeSession) return;
      const wasBusyBefore = !!(state.status && state.status.busy);
      ta.value = "";
      clearComposerAttachments();
      hideMentionMenu();
      updateMentionHighlight();
      if (state.composerFullscreen) setComposerFullscreen(false);
      syncComposerHeight();
      syncSendState();
      if (!wasBusyBefore) {
        state.liveTools = [];
        state.streamSay = "";
        state.streamReasoning = "";
        state.liveThinkOpen = false;
        state.lastSseAt = Date.now();
        if (state.status) state.status.live_status = "Thinking...";
        updateBusyUI(true, "Thinking...");
      }
      try {
        const res = await api(`/api/sessions/${state.activeSession.id}/message`, {
          method: "POST",
          body: { text: displayText, model_text: text }
        });
        if (res.queued) {
          const ql = res.queue_len || 1;
          updateQueueUI(ql, res.queued_text || displayText);
          toast(ql > 1 ? `Added to queued message (${ql} grouped)` : "Queued message to steer active turn");
        } else {
          await loadSession(state.activeSession.id, { forceScroll: true });
        }
      } catch (err) {
        if (!wasBusyBefore) updateBusyUI(false);
        ta.value = rawText;
        restoreComposerAttachments(pendingAttachments);
        syncComposerHeight();
        syncSendState();
        toast(err.message, "err");
      }
    });
    if ($("btn-redo")) $("btn-redo").addEventListener("click", () => redoSessionTurn());
    $("btn-stop").addEventListener("click", async () => {
      if (!state.activeSession) return;
      await api(`/api/sessions/${state.activeSession.id}/cancel`, { method: "POST" });
      toast("Cancellation requested");
    });
    $("btn-packs-prompt").addEventListener("click", togglePromptPreview);
    $("btn-close-prompt").addEventListener("click", () => {
      $("prompt-preview-card").hidden = true;
      syncPromptPreviewBtn();
    });
    $("btn-copy-prompt").addEventListener("click", async () => {
      const ok = await copyText($("prompt-code").textContent);
      toast(ok ? "System prompt copied" : "Failed to copy", ok ? "ok" : "err");
    });
    $("btn-packs-reload").addEventListener("click", async () => {
      await api("/api/packs/reload", { method: "POST" });
      await Promise.all([loadProfile(), loadPacks()]);
      if (!$("prompt-preview-card").hidden) await loadPromptPreview();
      toast("Reloaded packs, personas & skills from disk");
    });
    const wireInlineDropzone = (zoneId, inputId, btnId, kind) => {
      const zone = $(zoneId);
      const inp = $(inputId);
      const btn = $(btnId);
      if (btn && inp) btn.addEventListener("click", () => inp.click());
      if (zone && inp) {
        zone.addEventListener("click", () => inp.click());
        zone.addEventListener("dragover", (e) => {
          e.preventDefault();
          zone.classList.add("dragover");
        });
        zone.addEventListener("dragleave", () => zone.classList.remove("dragover"));
        zone.addEventListener("drop", (e) => {
          e.preventDefault();
          zone.classList.remove("dragover");
          uploadAddonFiles(e.dataTransfer && e.dataTransfer.files, kind);
        });
      }
      if (inp) {
        inp.addEventListener("change", (e) => {
          uploadAddonFiles(tgt(e).files, kind);
          tgt(e).value = "";
        });
      }
    };
    wireInlineDropzone("persona-drop-zone", "persona-file-input", "btn-upload-persona", "persona");
    wireInlineDropzone("pack-page-drop-zone", "pack-page-file-input", "btn-upload-pack", "pack");
    const skZone = $("skill-drop-zone");
    const skInp = $("skill-file-input");
    const skUpBtn = $("btn-upload-skill");
    if (skUpBtn && skInp) skUpBtn.addEventListener("click", () => skInp.click());
    if (skZone && skInp) {
      skZone.addEventListener("click", () => skInp.click());
      skZone.addEventListener("dragover", (e) => {
        e.preventDefault();
        skZone.classList.add("dragover");
      });
      skZone.addEventListener("dragleave", () => skZone.classList.remove("dragover"));
      skZone.addEventListener("drop", (e) => {
        e.preventDefault();
        skZone.classList.remove("dragover");
        uploadSkillFiles(e.dataTransfer && e.dataTransfer.files);
      });
    }
    if (skInp) {
      skInp.addEventListener("change", (e) => {
        uploadSkillFiles(tgt(e).files);
        tgt(e).value = "";
      });
    }
    if ($("btn-skill-ai-new")) {
      $("btn-skill-ai-new").addEventListener(
        "click",
        () => openSkillEditorModal({ openAI: true, fullscreen: true })
      );
    }
    if ($("btn-skill-new")) {
      $("btn-skill-new").addEventListener("click", () => openSkillEditorModal());
    }
    const closeSkillModal = () => {
      stopSkillAiRun();
      setSkillEditorFullscreen(false);
      if ($("skill-editor-modal")) $("skill-editor-modal").hidden = true;
    };
    if ($("skill-modal-close")) $("skill-modal-close").addEventListener("click", closeSkillModal);
    if ($("skill-modal-cancel")) $("skill-modal-cancel").addEventListener("click", closeSkillModal);
    if ($("btn-sk-ai-toggle")) {
      $("btn-sk-ai-toggle").addEventListener("click", () => setSkillAiOpen(!state.skillAiOpen));
    }
    if ($("btn-sk-ai-send")) {
      $("btn-sk-ai-send").addEventListener("click", () => runSkillAiBuilder());
    }
    if ($("sk-ai-prompt")) {
      $("sk-ai-prompt").addEventListener("keydown", (e) => {
        if ((e.ctrlKey || e.metaKey) && e.key === "Enter") {
          e.preventDefault();
          runSkillAiBuilder();
        }
      });
    }
    if ($("btn-sk-ai-undo")) {
      $("btn-sk-ai-undo").addEventListener("click", () => {
        if (state.skillAiPrevCode === null) return;
        $("sk-content").value = state.skillAiPrevCode;
        if (state.skillAiPrevFn !== null) $("sk-filename").value = state.skillAiPrevFn;
        state.skillAiPrevCode = null;
        state.skillAiPrevFn = null;
        $("btn-sk-ai-undo").hidden = true;
        syncSkillEditorView();
        toast("Reverted last AI edit");
      });
    }
    if ($("btn-sk-ai-reset")) {
      $("btn-sk-ai-reset").addEventListener("click", () => {
        state.skillAiHistory = [];
        state.skillAiPendingAsk = null;
        renderSkillAiLog();
      });
    }
    qsa("[data-sk-ai-idea]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idea = btn.dataset.skAiIdea || "";
        if ($("sk-ai-prompt")) {
          $("sk-ai-prompt").value = idea;
          $("sk-ai-prompt").focus();
        }
      });
    });
    if ($("btn-sk-fullscreen")) {
      $("btn-sk-fullscreen").addEventListener(
        "click",
        () => setSkillEditorFullscreen(!state.skillEditorFullscreen)
      );
    }
    if ($("btn-sk-copy")) {
      $("btn-sk-copy").addEventListener("click", async () => {
        const txt = $("sk-content") ? $("sk-content").value : "";
        if (!txt) {
          toast("Editor is empty");
          return;
        }
        await copyText(txt);
        toast("Copied skill Markdown");
      });
    }
    if ($("btn-sk-clear")) {
      $("btn-sk-clear").addEventListener("click", () => {
        if (state.skillEditorReadonly) return;
        if ($("sk-content")) {
          $("sk-content").value = "";
          syncSkillEditorView();
          $("sk-content").focus();
        }
      });
    }
    const skTa = $("sk-content");
    if (skTa) {
      skTa.addEventListener("input", syncSkillEditorView);
      skTa.addEventListener("keyup", syncSkillEditorView);
      skTa.addEventListener("click", syncSkillEditorView);
      skTa.addEventListener("scroll", () => {
        if ($("sk-pre")) {
          $("sk-pre").scrollTop = skTa.scrollTop;
          $("sk-pre").scrollLeft = skTa.scrollLeft;
        }
        if ($("sk-gutter")) $("sk-gutter").scrollTop = skTa.scrollTop;
      });
      skTa.addEventListener("keydown", (e) => {
        if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "s") {
          e.preventDefault();
          if (state.skillEditorReadonly) return;
          if ($("skill-editor-form")) $("skill-editor-form").requestSubmit();
          return;
        }
        if (e.key === "Tab") {
          if (state.skillEditorReadonly) return;
          e.preventDefault();
          const s = skTa.selectionStart;
          const end = skTa.selectionEnd;
          const v = skTa.value;
          if (e.shiftKey) {
            const lineStart = v.lastIndexOf("\n", s - 1) + 1;
            const rm = v.slice(lineStart, lineStart + 2) === "  " ? 2 : v[lineStart] === "	" ? 1 : 0;
            if (rm > 0) {
              skTa.value = v.slice(0, lineStart) + v.slice(lineStart + rm);
              skTa.selectionStart = Math.max(lineStart, s - rm);
              skTa.selectionEnd = Math.max(lineStart, end - rm);
              syncSkillEditorView();
            }
          } else {
            skTa.value = v.slice(0, s) + "  " + v.slice(end);
            skTa.selectionStart = skTa.selectionEnd = s + 2;
            syncSkillEditorView();
          }
        }
      });
    }
    const skDrop = $("skill-drop-zone");
    if (skDrop) {
      skDrop.addEventListener("dragover", (e) => {
        if (state.skillEditorReadonly) return;
        e.preventDefault();
        skDrop.classList.add("dragover");
      });
      skDrop.addEventListener("dragleave", () => skDrop.classList.remove("dragover"));
      skDrop.addEventListener("drop", async (e) => {
        if (state.skillEditorReadonly) return;
        e.preventDefault();
        skDrop.classList.remove("dragover");
        const f = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];
        if (!f) return;
        const txt = await f.text();
        if ($("sk-filename") && f.name) $("sk-filename").value = f.name;
        if ($("sk-content")) {
          $("sk-content").value = txt;
          $("sk-content").scrollTop = 0;
          syncSkillEditorView();
        }
      });
    }
    if ($("skill-editor-modal")) {
      $("skill-editor-modal").addEventListener("click", (e) => {
        if (tgt(e) === $("skill-editor-modal")) closeSkillModal();
      });
    }
    if ($("skill-editor-form")) {
      $("skill-editor-form").addEventListener("submit", async (e) => {
        e.preventDefault();
        if (state.skillEditorReadonly) return;
        const filename = ($("sk-filename").value || "").trim() || "skill.md";
        const content = $("sk-content").value || "";
        const scope = $("sk-scope").value || "global";
        if (!content.trim()) {
          toast("Skill content cannot be empty", "err");
          return;
        }
        try {
          const res = await api("/api/skills/install", {
            method: "POST",
            body: { filename, content, scope }
          });
          closeSkillModal();
          await loadSkills();
          toast(`Saved ${scope} skill '${res.installed || filename}'`);
        } catch (err) {
          toast(err.message, "err");
        }
      });
    }
    $("btn-pack-install").addEventListener("click", () => openPackInstallModal({ kind: "pack" }));
    if ($("btn-pack-editor-new")) {
      $("btn-pack-editor-new").addEventListener("click", () => openPackInstallModal({ kind: "pack" }));
    }
    if ($("btn-pack-ai-open")) {
      $("btn-pack-ai-open").addEventListener(
        "click",
        () => openPackInstallModal({ kind: "pack", openAI: true, fullscreen: true })
      );
    }
    if ($("btn-pack-ai-custom")) {
      $("btn-pack-ai-custom").addEventListener(
        "click",
        () => openPackInstallModal({ kind: "pack", openAI: true })
      );
    }
    if ($("btn-persona-new")) {
      $("btn-persona-new").addEventListener("click", () => openPackInstallModal({ kind: "persona" }));
    }
    if ($("btn-persona-ai")) {
      $("btn-persona-ai").addEventListener(
        "click",
        () => openPackInstallModal({ kind: "persona", openAI: true, fullscreen: true })
      );
    }
    const closePackEditor = () => {
      stopAiBuilderRun();
      setEditorFullscreen(false);
      $("pack-install-modal").hidden = true;
    };
    $("pack-install-close").addEventListener("click", closePackEditor);
    $("pack-install-cancel").addEventListener("click", closePackEditor);
    $("pack-install-modal").addEventListener("click", (e) => {
      if (tgt(e) === $("pack-install-modal")) closePackEditor();
    });
    if ($("btn-pi-fullscreen")) {
      $("btn-pi-fullscreen").addEventListener("click", () => setEditorFullscreen(!state.editorFullscreen));
    }
    if ($("btn-pi-ai-toggle")) {
      $("btn-pi-ai-toggle").addEventListener("click", () => setAiBuilderOpen(!state.aiBuilderOpen));
    }
    if ($("btn-pi-validate")) {
      $("btn-pi-validate").addEventListener("click", validatePackEditor);
    }
    if ($("btn-pi-copy")) {
      $("btn-pi-copy").addEventListener("click", async () => {
        const ok = await copyText($("pi-content").value || "");
        toast(ok ? "Code copied" : "Failed to copy", ok ? "ok" : "err");
      });
    }
    if ($("btn-pi-clear")) {
      $("btn-pi-clear").addEventListener("click", async () => {
        const ta2 = $("pi-content");
        if (ta2.value.trim() && !await uiConfirm("Clear editor contents?", { okLabel: "Clear" })) return;
        ta2.value = "";
        setEditorValStatus("", "");
        syncPackEditorView();
        ta2.focus();
      });
    }
    if ($("btn-pi-ai-send")) {
      $("btn-pi-ai-send").addEventListener("click", () => runAiPackBuilder());
    }
    if ($("pi-ai-prompt")) {
      $("pi-ai-prompt").addEventListener("keydown", (e) => {
        if ((e.ctrlKey || e.metaKey) && e.key === "Enter") {
          e.preventDefault();
          runAiPackBuilder();
        }
      });
    }
    if ($("btn-pi-ai-undo")) {
      $("btn-pi-ai-undo").addEventListener("click", () => {
        if (state.aiBuilderPrevCode === null) return;
        $("pi-content").value = state.aiBuilderPrevCode;
        if (state.aiBuilderPrevFn) $("pi-filename").value = state.aiBuilderPrevFn;
        state.aiBuilderPrevCode = null;
        state.aiBuilderPrevFn = null;
        $("btn-pi-ai-undo").hidden = true;
        setEditorValStatus("", "");
        syncPackEditorView();
        toast("Reverted last AI edit");
      });
    }
    if ($("btn-pi-ai-reset")) {
      $("btn-pi-ai-reset").addEventListener("click", () => {
        state.aiBuilderHistory = [];
        state.aiBuilderPendingAsk = null;
        renderAiBuilderLog();
      });
    }
    qsa("[data-ai-idea]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idea = btn.dataset.aiIdea || "";
        if (/persona/i.test(idea)) setEditorKind("persona");
        if ($("pi-ai-prompt")) {
          $("pi-ai-prompt").value = idea;
          $("pi-ai-prompt").focus();
        }
      });
    });
    $("pi-filename").addEventListener("input", syncPackEditorView);
    qsa("#pi-kind-toggle .seg-btn").forEach((btn) => {
      btn.addEventListener("click", () => {
        setEditorKind(btn.dataset.kind);
      });
    });
    qsa("#pi-fmt-toggle .seg-btn").forEach((btn) => {
      btn.addEventListener("click", () => {
        const fmt = btn.dataset.fmt;
        const fnEl = $("pi-filename");
        const cur = (fnEl.value || "mytools").trim();
        const stem = cur.replace(/\.(lua|ini|cfg|conf)$/i, "") || "mytools";
        fnEl.value = `${stem}.${fmt}`;
        syncPackEditorView();
      });
    });
    qsa("[data-pi-tpl]").forEach((btn) => {
      btn.addEventListener("click", () => {
        if (($("pi-content").value || "").trim().length > 0) return;
        const tpl = ADDON_TEMPLATES[btn.dataset.piTpl];
        if (!tpl) return;
        setEditorKind(tpl.kind === "persona" ? "persona" : "pack");
        $("pi-filename").value = tpl.filename;
        $("pi-content").value = tpl.content;
        $("pi-content").scrollTop = 0;
        setEditorValStatus("", "");
        syncPackEditorView();
        $("pi-content").focus();
      });
    });
    if ($("btn-pi-source-toggle")) {
      $("btn-pi-source-toggle").addEventListener("click", () => {
        const w = $("pi-source-wrap");
        w.hidden = !w.hidden;
        if (!w.hidden) $("pi-source").focus();
      });
    }
    const piTa = $("pi-content");
    piTa.addEventListener("input", () => {
      setEditorValStatus("", "");
      syncPackEditorView();
    });
    piTa.addEventListener("click", syncPackEditorView);
    piTa.addEventListener("keyup", syncPackEditorView);
    piTa.addEventListener("scroll", () => {
      const pre = $("pi-pre");
      const gutter = $("pi-gutter");
      if (pre) {
        pre.scrollTop = piTa.scrollTop;
        pre.scrollLeft = piTa.scrollLeft;
      }
      if (gutter) gutter.scrollTop = piTa.scrollTop;
    });
    piTa.addEventListener("keydown", (e) => {
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "s") {
        e.preventDefault();
        $("pack-install-form").requestSubmit();
        return;
      }
      if (e.key === "Tab") {
        e.preventDefault();
        const s = piTa.selectionStart;
        const end = piTa.selectionEnd;
        const v = piTa.value;
        if (e.shiftKey) {
          const lineStart = v.lastIndexOf("\n", s - 1) + 1;
          const slice = v.slice(lineStart, end);
          const unindented = slice.replace(/^  /gm, "");
          const diff = slice.length - unindented.length;
          piTa.value = v.slice(0, lineStart) + unindented + v.slice(end);
          piTa.selectionStart = Math.max(lineStart, s - (v.slice(lineStart).startsWith("  ") ? 2 : 0));
          piTa.selectionEnd = Math.max(piTa.selectionStart, end - diff);
        } else if (s !== end && v.slice(s, end).includes("\n")) {
          const lineStart = v.lastIndexOf("\n", s - 1) + 1;
          const slice = v.slice(lineStart, end);
          const indented = slice.replace(/^/gm, "  ");
          piTa.value = v.slice(0, lineStart) + indented + v.slice(end);
          piTa.selectionStart = s + 2;
          piTa.selectionEnd = end + (indented.length - slice.length);
        } else {
          piTa.value = v.slice(0, s) + "  " + v.slice(end);
          piTa.selectionStart = piTa.selectionEnd = s + 2;
        }
        syncPackEditorView();
        return;
      }
      if (e.key === "Enter") {
        const s = piTa.selectionStart;
        const end = piTa.selectionEnd;
        const v = piTa.value;
        const lineStart = v.lastIndexOf("\n", s - 1) + 1;
        const curLine = v.slice(lineStart, s);
        const indent = (curLine.match(/^[ \t]*/) || [""])[0];
        const extra = /(\{|\bthen|\bdo|\bfunction\([^)]*\))\s*$/.test(curLine) ? "  " : "";
        if (indent || extra) {
          e.preventDefault();
          const ins = "\n" + indent + extra;
          piTa.value = v.slice(0, s) + ins + v.slice(end);
          piTa.selectionStart = piTa.selectionEnd = s + ins.length;
          syncPackEditorView();
        }
      }
    });
    const handlePackFile = (file) => {
      if (!file) return;
      $("pi-filename").value = file.name;
      const reader = new FileReader();
      reader.onload = () => {
        $("pi-content").value = String(reader.result || "");
        setEditorValStatus("", "");
        syncPackEditorView();
        toast(`Loaded ${file.name}`);
      };
      reader.readAsText(file);
    };
    $("btn-pack-browse-file").addEventListener("click", () => $("pack-file-input").click());
    $("pack-file-input").addEventListener("change", (e) => {
      handlePackFile(tgt(e).files && tgt(e).files[0]);
      tgt(e).value = "";
    });
    const dz = $("pack-drop-zone");
    dz.addEventListener("dragover", (e) => {
      e.preventDefault();
      dz.classList.add("dragover");
    });
    dz.addEventListener("dragleave", () => dz.classList.remove("dragover"));
    dz.addEventListener("drop", (e) => {
      e.preventDefault();
      dz.classList.remove("dragover");
      handlePackFile(e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0]);
    });
    $("pack-install-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      const source = $("pi-source").value.trim();
      const content = $("pi-content").value;
      const filename = $("pi-filename").value.trim() || (state.editorKind === "persona" ? "persona.lua" : "addon.lua");
      const scope = $("pi-scope").value;
      const endpoint = state.editorKind === "persona" ? "/api/personas/install" : "/api/packs/install";
      try {
        const res = await api(endpoint, {
          method: "POST",
          body: source ? { source, scope } : { filename, content, scope }
        });
        closePackEditor();
        await Promise.all([loadProfile(), loadPacks()]);
        if (!$("prompt-preview-card").hidden) await loadPromptPreview();
        const label = res.is_persona ? "persona" : "pack";
        toast(`Saved ${label} '${res.name || filename}'`);
      } catch (err) {
        setEditorValStatus("err", `\u2717 ${err.message}`);
        toast(err.message, "err");
      }
    });
    $("btn-pack-create").addEventListener("click", () => openPackModal(null));
    $("pack-modal-close").addEventListener("click", () => $("pack-modal").hidden = true);
    $("pack-modal-cancel").addEventListener("click", () => $("pack-modal").hidden = true);
    $("pack-modal").addEventListener("click", (e) => {
      if (tgt(e) === $("pack-modal")) $("pack-modal").hidden = true;
    });
    $("ui-dialog-ok").addEventListener("click", () => {
      const inp = $("ui-dialog-input");
      uiDialogFinish(inp.hidden ? true : inp.value);
    });
    $("ui-dialog-cancel").addEventListener("click", () => uiDialogFinish($("ui-dialog-input").hidden ? false : null));
    $("ui-dialog").addEventListener("click", (e) => {
      if (tgt(e) === $("ui-dialog")) uiDialogFinish($("ui-dialog-input").hidden ? false : null);
    });
    $("ui-dialog-input").addEventListener("keydown", (e) => {
      if (e.key === "Enter") {
        e.preventDefault();
        $("ui-dialog-ok").click();
      }
    });
    document.addEventListener(
      "keydown",
      (e) => {
        if (e.key === "Escape" && !$("ui-dialog").hidden) {
          e.stopPropagation();
          uiDialogFinish($("ui-dialog-input").hidden ? false : null);
        }
      },
      true
    );
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape") {
        closeProviderPopover();
        if ($("prov-model-menu")) $("prov-model-menu").hidden = true;
        if (!$("pack-install-modal").hidden && state.editorFullscreen) {
          setEditorFullscreen(false);
          return;
        }
        if ($("skill-editor-modal") && !$("skill-editor-modal").hidden && state.skillEditorFullscreen) {
          setSkillEditorFullscreen(false);
          return;
        }
        for (const mid of [
          "provider-modal",
          "pack-modal",
          "pack-install-modal",
          "skill-editor-modal",
          "workspace-modal",
          "unsaved-modal",
          "mcp-modal",
          "mcp-import-modal",
          "theme-modal",
          "diff-modal",
          "btw-modal"
        ]) {
          const el = $(mid);
          if (el && !el.hidden) {
            if (mid === "pack-install-modal") stopAiBuilderRun();
            if (mid === "skill-editor-modal") stopSkillAiRun();
            if (mid === "btw-modal") {
              closeBtw();
            } else {
              el.hidden = true;
            }
          }
        }
        if ($("sidebar").classList.contains("open")) setSidebarOpen(false);
      }
    });
    $("btn-add-cmd-row").addEventListener("click", () => addCmdEditorRow());
    $("pack-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      const commands = Array.from(qsa(".cmd-editor-row")).map((row) => ({
        name: qsel(row, ".cmd-name").value.trim(),
        signature: qsel(row, ".cmd-sig").value.trim(),
        description: qsel(row, ".cmd-desc").value.trim(),
        handler: qsel(row, ".cmd-handler").value,
        target: qsel(row, ".cmd-target").value.trim(),
        timeout: Number(qsel(row, ".cmd-timeout").value) || 30,
        takes_header: qsel(row, ".cmd-hdr").checked,
        takes_body: qsel(row, ".cmd-body").checked,
        enabled: true
      })).filter((c) => c.name);
      try {
        await api("/api/packs", {
          method: "POST",
          body: {
            name: $("pk-name").value.trim(),
            scope: $("pk-scope").value,
            description: $("pk-desc").value.trim(),
            instructions: $("pk-instr").value.trim(),
            enabled: $("pk-enabled").checked,
            commands
          }
        });
        $("pack-modal").hidden = true;
        await Promise.all([loadProfile(), loadPacks()]);
        if (!$("prompt-preview-card").hidden) await loadPromptPreview();
        toast("Custom pack saved");
      } catch (err) {
        toast(err.message, "err");
      }
    });
    $("btn-mcp-reload").addEventListener("click", async () => {
      await api("/api/mcp/reload", { method: "POST" });
      state.mcpToolsCache.clear();
      await loadMcpServers();
      toast("Reloaded MCP servers from disk");
    });
    $("btn-mcp-add").addEventListener("click", () => openMcpModal(null));
    $("mcp-transport").addEventListener("change", syncMcpTransportFields);
    $("mcp-modal-close").addEventListener("click", () => $("mcp-modal").hidden = true);
    $("mcp-modal-cancel").addEventListener("click", () => $("mcp-modal").hidden = true);
    $("mcp-modal").addEventListener("click", (e) => {
      if (tgt(e) === $("mcp-modal")) $("mcp-modal").hidden = true;
    });
    $("mcp-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      const transport = $("mcp-transport").value;
      const args = $("mcp-args").value.split("\n").map((s) => s.trim()).filter(Boolean);
      const env = {};
      $("mcp-env").value.split("\n").forEach((ln) => {
        const eq = ln.indexOf("=");
        if (eq > 0) env[ln.slice(0, eq).trim()] = ln.slice(eq + 1).trim();
      });
      const headers = {};
      $("mcp-headers").value.split("\n").forEach((ln) => {
        const co = ln.indexOf(":");
        if (co > 0) headers[ln.slice(0, co).trim()] = ln.slice(co + 1).trim();
      });
      try {
        await api("/api/mcp", {
          method: "POST",
          body: {
            name: $("mcp-name").value.trim(),
            transport,
            description: $("mcp-desc").value.trim(),
            scope: $("mcp-scope").value,
            command: $("mcp-cmd").value.trim(),
            args,
            env,
            url: $("mcp-url").value.trim(),
            headers,
            enabled: $("mcp-enabled").checked
          }
        });
        $("mcp-modal").hidden = true;
        await loadMcpServers();
        toast("MCP server saved");
      } catch (err) {
        toast(err.message, "err");
      }
    });
    $("btn-mcp-import").addEventListener("click", () => {
      $("mcp-import-json").value = "";
      $("mcp-import-modal").hidden = false;
    });
    $("mcp-import-close").addEventListener("click", () => $("mcp-import-modal").hidden = true);
    $("mcp-import-cancel").addEventListener("click", () => $("mcp-import-modal").hidden = true);
    $("mcp-import-modal").addEventListener("click", (e) => {
      if (tgt(e) === $("mcp-import-modal")) $("mcp-import-modal").hidden = true;
    });
    $("mcp-import-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      try {
        const res = await api("/api/mcp/import", {
          method: "POST",
          body: { json: $("mcp-import-json").value, scope: $("mcp-import-scope").value }
        });
        $("mcp-import-modal").hidden = true;
        await loadMcpServers();
        toast(`Imported ${res.imported || 0} MCP server(s)`);
      } catch (err) {
        toast(err.message, "err");
      }
    });
    $("theme-search").addEventListener("input", (e) => {
      state.themeQuery = tgt(e).value;
      renderThemesGallery();
    });
    $("theme-filter").querySelectorAll(".seg-btn").forEach((b) => {
      b.addEventListener("click", () => {
        state.themeFilter = b.dataset.filter;
        $("theme-filter").querySelectorAll(".seg-btn").forEach((x) => x.classList.toggle("active", x === b));
        renderThemesGallery();
      });
    });
    $("btn-theme-create").addEventListener("click", () => openThemeModal(null, false));
    $("btn-theme-import").addEventListener("click", () => $("theme-import-file").click());
    $("theme-import-file").addEventListener("change", (e) => {
      const f = tgt(e).files && tgt(e).files[0];
      tgt(e).value = "";
      if (!f) return;
      const reader = new FileReader();
      reader.onload = async () => {
        try {
          const res = await api("/api/themes", {
            method: "POST",
            body: { raw_json: String(reader.result || ""), select: true }
          });
          state.themes = res.themes || [];
          state.activeThemeIdx = res.active || 0;
          $("badge-themes").textContent = String(state.themes.length);
          if (res.theme) applyTheme(res.theme);
          renderThemesGallery();
          toast(`Imported theme '${res.theme && res.theme.name || f.name}'`);
        } catch (err) {
          toast(err.message, "err");
        }
      };
      reader.readAsText(f);
    });
    $("theme-modal-close").addEventListener("click", () => $("theme-modal").hidden = true);
    $("theme-modal-cancel").addEventListener("click", () => $("theme-modal").hidden = true);
    $("theme-modal").addEventListener("click", (e) => {
      if (tgt(e) === $("theme-modal")) $("theme-modal").hidden = true;
    });
    $("th-base").addEventListener("change", () => {
      const base = state.themes.find((x) => x.id === $("th-base").value);
      if (base) {
        $("th-light").checked = !!base.is_light;
        fillThemeEditorColors(base.colors || {});
      }
    });
    $("theme-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      const colors = {};
      qsa("#th-color-grid .color-field").forEach((f) => {
        colors[f.dataset.key] = qsel(f, ".color-field-hex").value.trim();
      });
      try {
        const res = await api("/api/themes", {
          method: "POST",
          body: {
            id: state.editingThemeId || void 0,
            name: $("th-name").value.trim(),
            is_light: $("th-light").checked,
            scope: $("th-scope").value,
            colors,
            select: true
          }
        });
        $("theme-modal").hidden = true;
        state.themes = res.themes || [];
        state.activeThemeIdx = res.active || 0;
        $("badge-themes").textContent = String(state.themes.length);
        if (res.theme) applyTheme(res.theme);
        renderThemesGallery();
        toast(`Saved & applied custom theme '${res.theme && res.theme.name || ""}'`);
      } catch (err) {
        toast(err.message, "err");
      }
    });
    const presets = {
      openai: { name: "OpenAI", kind: "openai", url: "https://api.openai.com/v1", model: "gpt-6.3-astra" },
      anthropic: { name: "Anthropic", kind: "anthropic", url: "https://api.anthropic.com/v1", model: "claude-opus-5-6" },
      google: { name: "Google Gemini", kind: "google", url: "https://generativelanguage.googleapis.com/v1beta", model: "gemini-4-neon" },
      local: { name: "Ollama Local", kind: "openai", url: "http://127.0.0.1:11434/v1", model: "qwen3-coder" },
      gladius: { name: "Gladius", kind: "gladius", url: "", model: "frontier" }
    };
    $("prov-kind").addEventListener("change", () => {
      syncProviderKindPlaceholder();
      syncProvidersUnsavedUI();
      scheduleProvModelFetch();
    });
    $("prov-key").addEventListener("input", () => {
      syncProvidersUnsavedUI();
      scheduleProvModelFetch();
    });
    $("prov-url").addEventListener("input", () => {
      syncProvidersUnsavedUI();
      scheduleProvModelFetch();
    });
    ["prov-name", "prov-model"].forEach((id) => {
      $(id).addEventListener("input", () => {
        syncProvidersUnsavedUI();
        if (id === "prov-model") {
          openProvModelMenu();
        }
      });
    });
    $("prov-model").addEventListener("focus", () => {
      if (state.provFormModels.length || state.models.length) {
        openProvModelMenu();
      } else if (canAutoFetchProvModels() && !state.provModelsLoading) {
        openProvModelMenu();
        fetchModelsForProviderForm(true);
      }
    });
    $("prov-model").addEventListener("blur", () => {
      setTimeout(() => {
        closeProvModelMenu();
      }, 150);
    });
    $("btn-prov-model-toggle").addEventListener("click", (e) => {
      e.preventDefault();
      const menu = $("prov-model-menu");
      if (!menu.hidden) {
        closeProvModelMenu();
        return;
      }
      openProvModelMenu();
      if (!state.provFormModels.length && canAutoFetchProvModels() && !state.provModelsLoading) {
        fetchModelsForProviderForm(true);
      }
      $("prov-model").focus();
    });
    $("btn-prov-fetch-models").addEventListener("click", async () => {
      await fetchModelsForProviderForm(false);
      openProvModelMenu();
      $("prov-model").focus();
    });
    document.addEventListener("click", (e) => {
      const combo = $("prov-model-combo");
      const menu = $("prov-model-menu");
      if (combo && menu && !menu.hidden && !combo.contains(tgt(e))) {
        closeProvModelMenu();
      }
    });
    window.addEventListener("resize", () => positionProvModelMenu());
    window.addEventListener(
      "scroll",
      (e) => {
        const menu = $("prov-model-menu");
        if (!menu || menu.hidden) return;
        const target = tgt(e);
        if (target && (target === menu || menu.contains && menu.contains(target))) return;
        positionProvModelMenu();
      },
      true
    );
    $("btn-prov-add").addEventListener("click", () => openProviderModal(null));
    $("prov-modal-close").addEventListener("click", closeProviderModal);
    $("btn-prov-cancel-edit").addEventListener("click", closeProviderModal);
    $("provider-modal").addEventListener("click", (e) => {
      if (tgt(e) === $("provider-modal")) closeProviderModal();
    });
    qsa("[data-preset]").forEach((b) => {
      b.addEventListener("click", () => {
        const pr = presets[b.dataset.preset];
        $("prov-id").value = "";
        $("prov-name").value = pr.name;
        $("prov-kind").value = pr.kind;
        $("prov-url").value = pr.url;
        $("prov-model").value = pr.model;
        $("prov-form-title").textContent = "Add Provider";
        $("btn-prov-submit").textContent = "Save & Select Provider";
        syncProviderKindPlaceholder();
        syncProvidersUnsavedUI();
        scheduleProvModelFetch();
      });
    });
    async function saveProviderForm() {
      const kind = $("prov-kind").value;
      const url = $("prov-url").value.trim();
      if (kind !== "gladius" && !url) {
        toast("Base URL is required", "err");
        $("prov-url").focus();
        return false;
      }
      await api("/api/providers", {
        method: "POST",
        body: {
          id: $("prov-id").value.trim() || void 0,
          name: $("prov-name").value.trim(),
          kind,
          base_url: url,
          api_key: $("prov-key").value.trim(),
          user_agent: $("prov-user-agent") ? $("prov-user-agent").value.trim() : "",
          model: $("prov-model").value.trim()
        }
      });
      closeProviderModal();
      await Promise.all([refreshStatus(), loadProviders(), loadPacks()]);
      toast("Provider saved and selected");
      return true;
    }
    async function saveRoutingForm() {
      const cwRaw = $("cfg-context-window") ? $("cfg-context-window").value.trim() : "";
      const cwVal = cwRaw && cwRaw.toLowerCase() !== "auto" ? parseInt(cwRaw, 10) || 0 : 0;
      await api("/api/config", {
        method: "PATCH",
        body: {
          model: $("slot-main").value.trim(),
          model_explore: $("slot-explore").value.trim() || "inherit",
          model_work: $("slot-work").value.trim() || "inherit",
          model_review: $("slot-review").value.trim() || "inherit",
          model_title: $("slot-title").value.trim() || "inherit",
          effort: $("cfg-effort").value,
          context_window: cwVal,
          user_agent: $("cfg-user-agent") ? $("cfg-user-agent").value.trim() : "",
          show_thoughts: $("cfg-show-thoughts").checked,
          thoughts_protocol: $("cfg-thoughts-proto").checked,
          auto_title: $("cfg-auto-title").checked
        }
      });
      await Promise.all([refreshStatus(), loadProviders()]);
      state.routingSnapshot = captureRoutingFormState();
      syncProvidersUnsavedUI();
      toast("Model routing & settings saved");
      return true;
    }
    $("provider-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      try {
        await saveProviderForm();
      } catch (err) {
        toast(err.message, "err");
      }
    });
    $("btn-fetch-models").addEventListener("click", () => fetchModelsForActive(false));
    ["slot-main", "slot-explore", "slot-work", "slot-review", "slot-title", "cfg-context-window", "cfg-user-agent"].forEach((id) => {
      if ($(id)) $(id).addEventListener("input", syncProvidersUnsavedUI);
    });
    if ($("prov-user-agent")) {
      $("prov-user-agent").addEventListener("input", syncProvidersUnsavedUI);
    }
    ["cfg-effort", "cfg-show-thoughts", "cfg-thoughts-proto", "cfg-auto-title"].forEach((id) => {
      $(id).addEventListener("change", syncProvidersUnsavedUI);
    });
    $("routing-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      try {
        await saveRoutingForm();
      } catch (err) {
        toast(err.message, "err");
      }
    });
    const closeUnsavedModal = () => {
      $("unsaved-modal").hidden = true;
      state.pendingLeaveAction = null;
    };
    $("unsaved-close").addEventListener("click", closeUnsavedModal);
    $("btn-unsaved-stay").addEventListener("click", closeUnsavedModal);
    $("unsaved-modal").addEventListener("click", (e) => {
      if (tgt(e) === $("unsaved-modal")) closeUnsavedModal();
    });
    $("btn-unsaved-discard").addEventListener("click", () => {
      const next = state.pendingLeaveAction;
      $("unsaved-modal").hidden = true;
      state.pendingLeaveAction = null;
      resetProviderForm();
      if (state.status) {
        $("slot-main").value = state.status.model || "";
        $("slot-explore").value = state.status.model_explore || "";
        $("slot-work").value = state.status.model_work || "";
        $("slot-review").value = state.status.model_review || "";
        $("slot-title").value = state.status.model_title || "";
        syncEffortOptions(state.status.effort_levels, state.status.effort || "medium");
        $("cfg-show-thoughts").checked = !!state.status.show_thoughts;
        $("cfg-thoughts-proto").checked = !!state.status.thoughts_protocol;
        $("cfg-auto-title").checked = !!state.status.auto_title;
      }
      state.routingSnapshot = captureRoutingFormState();
      syncProvidersUnsavedUI();
      if (next) next();
    });
    $("btn-unsaved-save").addEventListener("click", async () => {
      const next = state.pendingLeaveAction;
      const info = getProvidersDirtyInfo();
      $("unsaved-modal").hidden = true;
      state.pendingLeaveAction = null;
      try {
        if (info.provDirty) {
          const ok = await saveProviderForm();
          if (!ok) return;
        }
        if (info.routingDirty) {
          await saveRoutingForm();
        }
        if (next) next();
      } catch (err) {
        toast(err.message, "err");
      }
    });
    window.addEventListener("beforeunload", (e) => {
      if (state.view === "providers" && getProvidersDirtyInfo().any) {
        e.preventDefault();
        e.returnValue = "";
      }
    });
    $("snippet-tabs").querySelectorAll(".seg-btn").forEach((b) => {
      b.addEventListener("click", () => {
        state.snippetTab = b.dataset.snip;
        $("snippet-tabs").querySelectorAll(".seg-btn").forEach((x) => x.classList.toggle("active", x === b));
        renderBackendView();
        const codeEl = $("api-snippet-code");
        if (codeEl) {
          codeEl.classList.remove("panel-swap");
          void codeEl.offsetWidth;
          codeEl.classList.add("panel-swap");
        }
      });
    });
    $("btn-copy-snippet").addEventListener("click", async () => {
      const ok = await copyText($("api-snippet-code").textContent);
      toast(ok ? "Snippet copied" : "Failed to copy", ok ? "ok" : "err");
    });
    $("playground-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      const prompt = $("pg-prompt").value.trim();
      if (!prompt) return;
      const packs = qsa("input:checked", $("pg-packs")).map((i) => i.value);
      const btn = $("pg-run-btn");
      const out = $("pg-output");
      btn.disabled = true;
      btn.textContent = "Running...";
      out.hidden = false;
      out.textContent = "Calling POST /api/run ...";
      try {
        const res = await api("/api/run", { method: "POST", body: { prompt, packs } });
        out.textContent = JSON.stringify(res, null, 2);
      } catch (err) {
        out.textContent = `Error: ${err.message}`;
      } finally {
        btn.disabled = false;
        btn.textContent = "Run via /api/run";
      }
    });
  }
  const SLASH_COMMANDS = [
    { name: "/btw", hint: "Ask a side-channel question without interrupting the agent", arg: true },
    { name: "/new", hint: "Start a new draft session" },
    { name: "/clear", hint: "Start a new draft session" },
    { name: "/compact", hint: "Compact context (fast = mechanical, new = separate summary)", arg: true },
    { name: "/stats", hint: "Open the compact stats panel" },
    { name: "/status", hint: "Quick provider / model / context status" },
    { name: "/diff", hint: "Open the workspace diff file list" },
    { name: "/todo", hint: "Open the todo checklist" },
    { name: "/plan", hint: "Open the agent plan" },
    { name: "/agents", hint: "Open subagents" },
    { name: "/subagents", hint: "Open subagents" },
    { name: "/undo", hint: "Undo the last turn and restore edited files" },
    { name: "/redo", hint: "Redo the last undone turn" },
    { name: "/export", hint: "Export this session as Markdown" },
    { name: "/rename", hint: "Rename the active session", arg: true },
    { name: "/providers", hint: "Open Providers & Models" },
    { name: "/connect", hint: "Add a provider" },
    { name: "/model", hint: "Open the quick model switcher (or set a model ID)", arg: true },
    { name: "/effort", hint: "Set reasoning effort (model-aware: off..max)", arg: true },
    { name: "/context", hint: "Show or set context window: auto | <tokens>", arg: true },
    { name: "/mcp", hint: "Open MCP Servers" },
    { name: "/packs", hint: "Open Packs & Personas Studio" },
    { name: "/theme", hint: "Open Themes" },
    { name: "/cd", hint: "Change workspace directory", arg: true },
    { name: "/dir", hint: "Change workspace directory", arg: true },
    { name: "/mode", hint: "Switch mode / persona", arg: true },
    { name: "/thoughts", hint: "Toggle thoughts visibility", arg: true },
    { name: "/thinking", hint: "Toggle thoughts visibility", arg: true },
    { name: "/stop", hint: "Stop the active turn" },
    { name: "/reset", hint: "Reset all sessions (requires confirm)", arg: true },
    { name: "/gladius", hint: "Open Gladius provider controls (only when installed)" },
    { name: "/help", hint: "Show slash command help" }
  ];
  function syncGladiusAvailability() {
    const available = !!(state.status && state.status.gladius_available);
    const hasGladiusProvider = (state.providers || []).some((p) => p && p.kind === "gladius");
    const show = available || hasGladiusProvider;
    const preset = qsa('[data-preset="gladius"]');
    preset.forEach((el) => {
      el.hidden = !show;
      el.style.display = show ? "" : "none";
    });
    const opt = qsa('#prov-kind option[value="gladius"]');
    opt.forEach((el) => {
      el.hidden = !show;
      el.disabled = !show;
      el.style.display = show ? "" : "none";
    });
  }
  function openInspectorTab(name) {
    const insp = $("inspector");
    if (insp) {
      insp.classList.remove("collapsed");
      if (window.innerWidth <= 1120) insp.classList.add("open");
    }
    const tab = qsa(".insp-tab").find((t) => t.dataset.tab === name);
    if (tab) tab.click();
  }
  function showSlashHelp() {
    uiDialogOpen({
      title: "Slash commands",
      message: SLASH_COMMANDS.map((c) => `${c.name}${c.arg ? " \u2026" : ""} \u2014 ${c.hint}`).join("\n"),
      okLabel: "Close"
    });
  }
  async function setConfig(fields, okMsg) {
    try {
      await api("/api/config", { method: "PATCH", body: fields });
      await refreshStatus();
      toast(okMsg);
    } catch (e) {
      toast(e.message, "err");
    }
  }
  async function compactContext(mode = "manual") {
    if (!state.activeSession) {
      toast("Open a session before compacting", "err");
      return;
    }
    try {
      toast(mode === "mechanical" ? "Compacting programmatically\u2026" : "Compacting context\u2026");
      const res = await api(`/api/sessions/${state.activeSession.id}/compact`, {
        method: "POST",
        body: { mode }
      });
      await refreshStatus();
      await loadSession(state.activeSession.id);
      toast(res.summary || "Context compacted");
    } catch (e) {
      toast(e.message, "err");
    }
  }
  async function runSlashCommand(raw) {
    hideSlashMenu();
    const text = String(raw || "").trim();
    if (!text.startsWith("/")) return;
    const sp = text.indexOf(" ");
    const name = (sp < 0 ? text : text.slice(0, sp)).toLowerCase();
    const arg = sp < 0 ? "" : text.slice(sp + 1).trim();
    const sid = state.activeSession && state.activeSession.id;
    switch (name) {
      case "/btw":
        openBtw(arg);
        return;
      case "/new":
      case "/clear":
        $("btn-new-session").click();
        return;
      case "/compact":
        await compactContext(
          /^(fast|mechanical|programmatic)$/i.test(arg) ? "mechanical" : /^new$/i.test(arg) ? "separate" : "manual"
        );
        return;
      case "/stats":
        openInspectorTab("stats");
        return;
      case "/status":
        await refreshStatus();
        openInspectorTab("stats");
        return;
      case "/diff":
        openInspectorTab("diff");
        refreshDiff();
        return;
      case "/todo":
        openInspectorTab("todo");
        return;
      case "/plan":
        openInspectorTab("plan");
        return;
      case "/agents":
      case "/subagents":
        openInspectorTab("agents");
        return;
      case "/undo":
        if (sid) await undoSessionTurn(0, /^force$/i.test(arg));
        return;
      case "/redo":
        if (sid) await redoSessionTurn();
        return;
      case "/export":
        $("btn-export").click();
        return;
      case "/rename":
        if (!sid) {
          toast("No active session", "err");
          return;
        }
        if (arg) {
          try {
            await api(`/api/sessions/${sid}`, { method: "PATCH", body: { title: arg } });
            await loadSessions();
            if (state.activeSession) state.activeSession.title = arg;
            $("topbar-title").textContent = arg;
            toast("Session renamed");
          } catch (e) {
            toast(e.message, "err");
          }
        } else {
          const next = await uiPrompt("Rename Session", state.activeSession && state.activeSession.title || "", {
            okLabel: "Rename"
          });
          if (next && next.trim()) runSlashCommand(`/rename ${next.trim()}`);
        }
        return;
      case "/providers":
        switchViewNow("providers");
        return;
      case "/connect":
        switchViewNow("providers");
        if (typeof openProviderModal === "function") openProviderModal(null);
        return;
      case "/model":
        if (arg) await setConfig({ model: arg }, `Main model set to ${arg}`);
        else toggleProviderPopover();
        return;
      case "/effort": {
        const lvl = arg.toLowerCase();
        const allowed = /* @__PURE__ */ new Set([
          "off",
          "none",
          "minimal",
          "low",
          "medium",
          "high",
          "xhigh",
          "max",
          ...state.status && Array.isArray(state.status.effort_levels) ? state.status.effort_levels.map((v) => String(v).toLowerCase()) : []
        ]);
        if (lvl && allowed.has(lvl)) {
          const norm = lvl === "none" ? "off" : lvl;
          await setConfig({ effort: norm }, `Reasoning effort set to ${norm}`);
        } else {
          const shown = state.status && Array.isArray(state.status.effort_levels) && state.status.effort_levels.length ? state.status.effort_levels.join(" | ") : "off | minimal | low | medium | high | xhigh | max";
          toast(`Usage: /effort ${shown}`, "err");
        }
        return;
      }
      case "/context":
        if (!arg) {
          await refreshStatus();
          const st = state.status || {};
          toast(
            `Context window: ${(st.effective_context_window || 0).toLocaleString()} tokens (${st.context_window_auto ? "auto" : "manual"})`
          );
        } else if (/^auto$/i.test(arg) || arg === "0") {
          await setConfig({ context_window: 0 }, "Context window set to Auto");
        } else {
          const n = Number(arg);
          if (!Number.isFinite(n) || n < 4096 || n > 2e7) {
            toast("Usage: /context auto | /context <4096..20000000>", "err");
          } else {
            await setConfig({ context_window: Math.floor(n) }, `Context window set to ${Math.floor(n)} tokens`);
          }
        }
        return;
      case "/mcp":
        switchViewNow("mcp");
        return;
      case "/packs":
        switchViewNow("packs");
        return;
      case "/theme":
        switchViewNow("themes");
        return;
      case "/cd":
      case "/dir":
        if (!arg) {
          openWorkspaceModal();
        } else {
          try {
            await api("/api/workspace", { method: "POST", body: { path: arg } });
            await refreshAll();
            toast(`Workspace: ${arg}`);
          } catch (e) {
            toast(e.message, "err");
          }
        }
        return;
      case "/mode":
        if (!arg) {
          switchViewNow("packs");
          setStudioTab("modes");
        } else {
          try {
            await api("/api/profile", { method: "PATCH", body: { mode: arg } });
            await refreshStatus();
            toast(`Mode: ${arg}`);
          } catch (e) {
            toast(e.message, "err");
          }
        }
        return;
      case "/thoughts":
      case "/thinking": {
        if (arg.toLowerCase() === "protocol") {
          const next = !(state.status && state.status.thoughts_protocol);
          await setConfig({ thoughts_protocol: next }, `Protocol &thoughts ${next ? "enabled" : "disabled"}`);
        } else {
          const next = arg ? /^(on|show|true)$/i.test(arg) : !(state.status && state.status.show_thoughts);
          await setConfig({ show_thoughts: next }, next ? "Thoughts shown" : "Thoughts hidden");
        }
        return;
      }
      case "/stop":
      case "/cancel":
        if (sid) {
          try {
            await api(`/api/sessions/${sid}/cancel`, { method: "POST" });
            toast("Cancellation requested");
          } catch (e) {
            toast(e.message, "err");
          }
        }
        return;
      case "/reset":
        if (!/^(confirm|yes)$/i.test(arg)) {
          toast("Run /reset confirm to delete all sessions and SQLite files", "err");
          return;
        }
        if ($("btn-reset-sessions")) $("btn-reset-sessions").click();
        return;
      case "/gladius":
        if (state.status && state.status.gladius_available) {
          switchViewNow("providers");
          toast("Gladius is available in Providers & Models");
        } else {
          toast("Gladius is not installed on this machine", "err");
        }
        return;
      case "/help":
        showSlashHelp();
        return;
      default:
        toast(`Unknown slash command: ${name}. Type / for the command palette.`, "err");
    }
  }
  function slashMatchesFor(input) {
    const s = String(input || "");
    if (!s.startsWith("/") || /\s/.test(s)) return [];
    return SLASH_COMMANDS.filter((c) => {
      if (c.name === "/gladius" && !(state.status && state.status.gladius_available)) return false;
      return c.name.startsWith(s.toLowerCase());
    }).slice(0, 12);
  }
  function hideSlashMenu() {
    state.slashMatches = [];
    if ($("slash-menu")) $("slash-menu").hidden = true;
  }
  function updateSlashMenu() {
    const ta = $("composer-input");
    const menu = $("slash-menu");
    if (!ta || !menu) return;
    const matches = slashMatchesFor(ta.value);
    state.slashMatches = matches.map((m) => m.name);
    if (!matches.length) {
      menu.hidden = true;
      return;
    }
    state.slashIndex = Math.max(0, Math.min(state.slashIndex, matches.length - 1));
    menu.innerHTML = matches.map(
      (c, i) => `
          <button type="button" class="slash-item ${i === state.slashIndex ? "active" : ""}" data-slash="${esc(c.name)}">
            <span class="slash-name">${esc(c.name)}</span>
            <span class="slash-hint">${esc(c.hint)}</span>
          </button>`
    ).join("");
    menu.hidden = false;
    qsa(".slash-item", menu).forEach((b) => {
      b.addEventListener("mousedown", (e) => {
        e.preventDefault();
        acceptSlashCommand(b.dataset.slash);
      });
    });
  }
  function acceptSlashCommand(name) {
    const cmd = SLASH_COMMANDS.find((c) => c.name === name);
    const ta = $("composer-input");
    if (!cmd || !ta) return;
    ta.value = `${cmd.name}${cmd.arg ? " " : ""}`;
    ta.focus();
    ta.setSelectionRange(ta.value.length, ta.value.length);
    hideSlashMenu();
    syncComposerHeight();
    updateMentionHighlight();
    syncComposerSendState();
  }
  function handleSlashMenuKey(e) {
    if ($("slash-menu").hidden || !state.slashMatches.length) return false;
    if (e.key === "ArrowDown") {
      e.preventDefault();
      state.slashIndex = (state.slashIndex + 1) % state.slashMatches.length;
      updateSlashMenu();
      return true;
    }
    if (e.key === "ArrowUp") {
      e.preventDefault();
      state.slashIndex = (state.slashIndex + state.slashMatches.length - 1) % state.slashMatches.length;
      updateSlashMenu();
      return true;
    }
    if (e.key === "Enter" || e.key === "Tab") {
      e.preventDefault();
      e.stopImmediatePropagation();
      acceptSlashCommand(state.slashMatches[state.slashIndex]);
      return true;
    }
    if (e.key === "Escape") {
      e.preventDefault();
      hideSlashMenu();
      return true;
    }
    return false;
  }
  function initSlashCommands() {
    const ta = $("composer-input");
    if (ta) {
      ta.addEventListener("blur", () => {
        setTimeout(() => hideSlashMenu(), 120);
      });
    }
    document.addEventListener("click", (e) => {
      const menu = $("slash-menu");
      if (menu && !menu.hidden && !menu.contains(tgt(e)) && tgt(e) !== $("composer-input")) {
        hideSlashMenu();
      }
    });
  }
  function btwScrollBottom() {
    const box = $("btw-messages");
    if (box) box.scrollTop = box.scrollHeight;
  }
  function btwEmptyMarkup() {
    return `<div class="btw-empty" id="btw-empty">
      <p>Ask a quick question about the current work. The main agent keeps running and its context is not touched.</p>
      <div class="btw-suggestions">
        <button type="button" class="chip-btn" data-btw-q="What is the main agent doing right now?">What is happening?</button>
        <button type="button" class="chip-btn" data-btw-q="Summarize the decisions made so far in one paragraph.">Summarize decisions</button>
        <button type="button" class="chip-btn" data-btw-q="What risks or edge cases should I watch next?">Risks / edge cases</button>
      </div>
    </div>`;
  }
  function wireBtwSuggestions() {
    qsa("[data-btw-q]", $("btw-messages")).forEach((b) => {
      b.addEventListener("click", () => {
        const q = b.dataset.btwQ || "";
        if (q) askBtw(q);
      });
    });
  }
  function renderBtwMessages() {
    const box = $("btw-messages");
    if (!box) return;
    if (!state.btwHistory.length) {
      box.innerHTML = btwEmptyMarkup();
      wireBtwSuggestions();
      return;
    }
    box.innerHTML = state.btwHistory.map(
      (m) => `<div class="btw-msg ${m.role === "assistant" ? "assistant" : "user"}">
          <div class="btw-role">${m.role === "assistant" ? "BTW" : "You"}</div>
          <div class="btw-text">${esc(m.content)}</div>
        </div>`
    ).join("");
    btwScrollBottom();
  }
  function appendBtwBubble(role, text) {
    const box = $("btw-messages");
    if (!box) return null;
    const empty = $("btw-empty");
    if (empty) empty.remove();
    const el = document.createElement("div");
    el.className = `btw-msg ${role === "assistant" ? "assistant" : "user"}`;
    el.innerHTML = `<div class="btw-role">${role === "assistant" ? "BTW" : "You"}</div><div class="btw-text"></div>`;
    qsel(el, ".btw-text").textContent = text;
    box.appendChild(el);
    btwScrollBottom();
    return qsel(el, ".btw-text");
  }
  function openBtw(question = "") {
    if (!state.activeSession) {
      toast("Open or start a session before using /btw", "err");
      return;
    }
    if (!state.btwOpen) {
      state.btwHistory = [];
      state.btwBusy = false;
      renderBtwMessages();
    }
    state.btwOpen = true;
    $("btw-modal").hidden = false;
    const inp = $("btw-input");
    if (inp) {
      inp.value = question || "";
      requestAnimationFrame(() => inp.focus());
    }
    if (question) askBtw(question);
  }
  function closeBtw() {
    if (state.btwAbort) {
      try {
        state.btwAbort.abort();
      } catch (_) {
      }
      state.btwAbort = null;
    }
    state.btwBusy = false;
    state.btwOpen = false;
    state.btwHistory = [];
    if ($("btw-modal")) $("btw-modal").hidden = true;
    if ($("btw-messages")) {
      $("btw-messages").innerHTML = btwEmptyMarkup();
      wireBtwSuggestions();
    }
    if ($("btw-input")) $("btw-input").value = "";
    if ($("btw-send")) $("btw-send").disabled = false;
  }
  async function askBtw(question) {
    const q = String(question || "").trim();
    if (!q || state.btwBusy || !state.activeSession) return;
    state.btwBusy = true;
    if ($("btw-send")) $("btw-send").disabled = true;
    const prior = state.btwHistory.slice();
    state.btwHistory.push({ role: "user", content: q });
    appendBtwBubble("user", q);
    const target = appendBtwBubble("assistant", "");
    if (target) {
      target.innerHTML = `<span class="spinner" aria-hidden="true"></span>`;
    }
    const ctrl = new AbortController();
    state.btwAbort = ctrl;
    let answer = "";
    let failed = false;
    try {
      const res = await fetch("/api/btw", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ question: q, history: prior }),
        signal: ctrl.signal
      });
      if (!res.ok) {
        let msg = `HTTP ${res.status}`;
        try {
          const data = await res.json();
          msg = data.error || msg;
        } catch (_) {
        }
        throw new Error(msg);
      }
      if (!res.body) throw new Error("Streaming is not supported by this browser");
      const reader = res.body.getReader();
      const decoder = new TextDecoder();
      let buffer = "";
      const handleBlock = (block) => {
        let event = "message";
        const dataLines = [];
        for (const line of block.split("\n")) {
          if (line.startsWith("event:")) event = line.slice(6).trim();
          else if (line.startsWith("data:")) dataLines.push(line.slice(5).trimStart());
        }
        if (!dataLines.length) return;
        let data = {};
        try {
          data = JSON.parse(dataLines.join("\n"));
        } catch (_) {
          return;
        }
        if (event === "btw_delta") {
          answer += data.text || "";
          if (target) target.textContent = answer;
          btwScrollBottom();
        } else if (event === "btw_done") {
          answer = data.text || answer;
          if (target) target.textContent = answer;
          btwScrollBottom();
        } else if (event === "btw_start" && data.context_omitted) {
          const box = $("btw-messages");
          if (box) {
            const note = document.createElement("div");
            note.className = "btw-note";
            note.textContent = "Earlier session context was trimmed to fit the token budget.";
            box.appendChild(note);
          }
        } else if (event === "btw_error") {
          failed = true;
          if (target) target.textContent = `Error: ${data.error || "BTW request failed"}`;
          toast(data.error || "BTW request failed", "err");
        }
      };
      for (; ; ) {
        const { done, value } = await reader.read();
        if (done) break;
        buffer += decoder.decode(value, { stream: true });
        let cut = buffer.indexOf("\n\n");
        while (cut >= 0) {
          const block = buffer.slice(0, cut).replace(/\r/g, "");
          buffer = buffer.slice(cut + 2);
          if (block.trim()) handleBlock(block);
          cut = buffer.indexOf("\n\n");
        }
      }
      if (buffer.trim()) handleBlock(buffer.replace(/\r/g, ""));
      if (!answer && !failed && target) target.textContent = "(No answer returned)";
      if (answer && !failed) state.btwHistory.push({ role: "assistant", content: answer });
      if (failed) state.btwHistory.pop();
    } catch (e) {
      if (e.name !== "AbortError") {
        if (target) target.textContent = `Error: ${e.message}`;
        toast(e.message, "err");
        state.btwHistory.pop();
      }
    } finally {
      state.btwBusy = false;
      state.btwAbort = null;
      if ($("btw-send")) $("btw-send").disabled = false;
      if (state.btwOpen) $("btw-input").focus();
    }
  }
  function initBtwModal() {
    if (!$("btw-modal")) return;
    $("btw-close").addEventListener("click", closeBtw);
    $("btw-modal").addEventListener("click", (e) => {
      if (tgt(e) === $("btw-modal")) closeBtw();
    });
    $("btw-form").addEventListener("submit", (e) => {
      e.preventDefault();
      const inp = $("btw-input");
      const q = (inp.value || "").trim();
      if (!q) return;
      inp.value = "";
      askBtw(q);
    });
    $("btw-input").addEventListener("keydown", (e) => {
      if (e.key === "Enter" && !e.shiftKey) {
        e.preventDefault();
        $("btw-form").requestSubmit();
      } else if (e.key === "Escape") {
        e.preventDefault();
        closeBtw();
      }
    });
    wireBtwSuggestions();
  }
  function hideMentionMenu() {
    state.mentionItems = [];
    state.mentionTokenStart = -1;
    if ($("mention-menu")) $("mention-menu").hidden = true;
  }
  const MENTION_RE = /(^|[\s(\[{])@(?:"([^"\n]+)"|([^\s@]+))/g;
  function splitMentionToken(raw) {
    const m = String(raw || "").match(/[.,;:!?)\]}]+$/);
    if (!m) return { path: String(raw || ""), suffix: "" };
    return { path: String(raw).slice(0, -m[0].length), suffix: m[0] };
  }
  function mentionLooksLikePath(path) {
    const p = String(path || "");
    if (!p) return false;
    if (/[\\/]/.test(p)) return true;
    if (/^[A-Za-z]:/.test(p)) return true;
    if (p === "." || p === "..") return true;
    if (/\.[A-Za-z0-9_+-]{1,10}$/.test(p)) return true;
    return state.workspaceFiles.some((f) => f === p);
  }
  function normalizeMentionPath(raw) {
    const p = String(raw || "").replace(/\\/g, "/");
    if (!p || p === "~" || p.startsWith("~/")) return p;
    const rootRaw = String(state.status && state.status.root || "").replace(/\\/g, "/");
    const root = rootRaw.replace(/\/+$/, "");
    const isAbs = /^[A-Za-z]:\//.test(p) || p.startsWith("/");
    const full = isAbs || !root ? p : `${root}/${p}`;
    const parts = [];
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
    const fold = (v) => /^[A-Za-z]:/.test(v) ? v.toLowerCase() : v;
    if (root && (fold(resolved) === fold(root) || fold(resolved).startsWith(fold(root) + "/"))) {
      return resolved.slice(root.length + 1) || ".";
    }
    return resolved;
  }
  function normalizeMentionsForModel(text) {
    return String(text || "").replace(MENTION_RE, (whole, pre, quoted, bare) => {
      const rawSrc = quoted != null ? quoted : bare;
      const { path, suffix } = quoted != null ? { path: rawSrc, suffix: "" } : splitMentionToken(rawSrc);
      if (!mentionLooksLikePath(path)) return whole;
      const norm = normalizeMentionPath(path);
      const needsQuote = quoted != null || /\s/.test(norm);
      return `${pre}${needsQuote ? `"${norm}"` : norm}${suffix}`;
    });
  }
  function mentionHighlightMarkup(value) {
    let out = "";
    let last = 0;
    const re = new RegExp(MENTION_RE.source, "g");
    let m;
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
    layer.innerHTML = mentionHighlightMarkup(String(ta.value || "")) + "\u200B";
    layer.style.transform = `translateY(${-ta.scrollTop}px)`;
  }
  function renderComposerAttachments() {
    const box = $("composer-attachments");
    if (!box) return;
    if (!state.attachments.length) {
      box.hidden = true;
      box.innerHTML = "";
      return;
    }
    box.hidden = false;
    box.innerHTML = state.attachments.map(
      (a, i) => `
          <div class="composer-attachment" title="${esc(a.path)}">
            <img src="${esc(a.preview)}" alt="${esc(a.name)}">
            <span class="composer-attachment-name">${esc(a.name)}</span>
            <button type="button" class="composer-attachment-x" data-attachment-remove="${i}" title="Remove attachment">&times;</button>
          </div>`
    ).join("");
  }
  function clearComposerAttachments() {
    state.attachments = [];
    renderComposerAttachments();
    syncComposerSendState();
  }
  function restoreComposerAttachments(items) {
    state.attachments = items.slice();
    renderComposerAttachments();
    syncComposerSendState();
  }
  function composeComposerMessage(text) {
    const body = normalizeMentionsForModel(String(text || "").trim());
    if (!state.attachments.length) return body;
    const paths = state.attachments.map((a) => a.path).join("\n");
    const block = `Attached images (inspect with &look):
${paths}`;
    return body ? `${body}

${block}` : block;
  }
  function readFileAsDataUrl(file) {
    return new Promise((resolve, reject) => {
      const reader = new FileReader();
      reader.onload = () => resolve(String(reader.result || ""));
      reader.onerror = () => reject(reader.error || new Error("Could not read file"));
      reader.readAsDataURL(file);
    });
  }
  let attachmentUploads = 0;
  async function addImageFiles(files) {
    if (!files) return;
    const list = Array.from(files).filter((f) => {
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
          body: { filename: f.name, mime: f.type, data }
        });
        state.attachments.push({
          path: res.path,
          name: res.name || f.name,
          preview: data,
          bytes: res.bytes
        });
        renderComposerAttachments();
        syncComposerSendState();
      } catch (e) {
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
    if (!force && state.workspaceFiles.length && now - state.workspaceFilesAt < 5e3) {
      return state.workspaceFiles;
    }
    try {
      const res = await api("/api/workspace/files");
      state.workspaceFiles = Array.isArray(res.files) ? res.files : [];
      state.workspaceFilesAt = Date.now();
    } catch (_) {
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
      menu.innerHTML = matches.map(
        (f, i) => `
            <button type="button" class="slash-item ${i === state.mentionIndex ? "active" : ""}" data-mention="${esc(f)}">
              <span class="slash-name mention-file">@${esc(f)}</span>
              <span class="slash-hint">${files.includes(f) ? "tag workspace file" : "use typed path"}</span>
            </button>`
      ).join("");
      menu.hidden = false;
      qsa("[data-mention]", menu).forEach((b) => {
        b.addEventListener("mousedown", (e) => {
          e.preventDefault();
          applyMentionPath(b.dataset.mention);
        });
      });
    });
    if (!state.mentionItems.length) menu.hidden = true;
  }
  function applyMentionPath(path) {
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
  function handleMentionMenuKey(e) {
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
      state.mentionIndex = (state.mentionIndex + state.mentionItems.length - 1) % state.mentionItems.length;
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
      fileInp.addEventListener("change", (e) => {
        addImageFiles(tgt(e).files);
        tgt(e).value = "";
      });
    }
    if ($("composer-attachments")) {
      $("composer-attachments").addEventListener("click", (e) => {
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
        updateMentionHighlight();
        updateMentionMenu();
      });
      ta.addEventListener("click", () => updateMentionMenu());
      ta.addEventListener("keyup", () => updateMentionMenu());
      ta.addEventListener("scroll", () => updateMentionHighlight());
      ta.addEventListener("blur", () => setTimeout(() => hideMentionMenu(), 120));
      ta.addEventListener("paste", (e) => {
        const files = e.clipboardData && e.clipboardData.files;
        if (files && files.length) {
          const images = Array.from(files).filter((f) => String(f.type || "").startsWith("image/"));
          if (images.length) {
            e.preventDefault();
            addImageFiles(images);
          }
        }
      });
      ta.addEventListener("dragover", (e) => {
        if (e.dataTransfer && Array.from(e.dataTransfer.files || []).some((f) => String(f.type || "").startsWith("image/"))) {
          e.preventDefault();
          ta.classList.add("drop-images");
        }
      });
      ta.addEventListener("dragleave", () => ta.classList.remove("drop-images"));
      ta.addEventListener("drop", (e) => {
        ta.classList.remove("drop-images");
        const files = e.dataTransfer && e.dataTransfer.files;
        if (files && files.length) {
          const images = Array.from(files).filter((f) => String(f.type || "").startsWith("image/"));
          if (images.length) {
            e.preventDefault();
            addImageFiles(images);
          }
        }
      });
    }
    document.addEventListener("click", (e) => {
      const menu = $("mention-menu");
      if (menu && !menu.hidden && !menu.contains(tgt(e)) && tgt(e) !== $("composer-input")) {
        hideMentionMenu();
      }
    });
    renderComposerAttachments();
    updateMentionHighlight();
  }
  initEvents();
  refreshAll().then(() => {
    connectSSE();
    loadUpdateStatus(false);
  }).catch((e) => {
    $("conn-dot").classList.add("offline");
    toast(`Failed to load workspace: ${e.message}`, "err");
  });
})();
