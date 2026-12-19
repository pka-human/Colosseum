
  const state = {
    status: null as StatusInfo | null,
    profile: null,
    sessions: [] as Session[],
    activeSession: null,
    draftSession: false,
    themes: [] as Theme[],
    themesMeta: { themes_dir: "", workspace_themes_dir: "" },
    activeThemeIdx: 0,
    themeFilter: "all",
    themeQuery: "",
    packs: [] as Pack[],
    packsMeta: { packs_dir: "", workspace_packs_dir: "" },
    personas: [] as Persona[],
    personasMeta: { personas_dir: "", workspace_personas_dir: "" },
    skills: [] as Skill[],
    skillsMeta: { skills_dir: "", workspace_skills_dir: "" },
    editorKind: "pack",
    editorFullscreen: false,
    skillEditorFullscreen: false,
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
    mcpServers: [] as McpServer[],
    mcpMeta: { user_path: "", workspace_path: "" },
    mcpToolsCache: new Map(),
    providers: [] as Provider[],
    models: [] as ModelInfo[],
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
    justAddedSessionId: null as number | null,
    sse: null,
    snippetTab: "curl",
    editingPackName: null,
    editingMcpName: null,
    editingThemeId: null,
    openKeys: new Set(),
    activityCache: new Map(),
    activityLoading: new Set(),
    statusEntries: new Map(),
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
    updateInfo: null as UpdateInfo | null,
    updateModalShown: false,
    restartingForUpdate: false,
    sidebarCollapsed: localStorage.getItem("colo.sidebarCollapsed") === "1",
    studioTab: localStorage.getItem("colo.studioTab") || "packs",
  };

  // DOM boundary: the legacy UI fetches elements by id and pokes at whatever
  // property the element happens to have. Keep the boundary loose (`any`) and
  // put real types on data shapes and logic instead of 800 element casts.
  const $ = (id: string): any => document.getElementById(id);
  const qs = (sel: string, root: ParentNode = document): any => root.querySelector(sel);
  const qsa = (sel: string, root: ParentNode = document): any[] => Array.from(root.querySelectorAll(sel));
  const tgt = (e: Event): any => e.target;
  const qsel = (root: ParentNode, sel: string): any => root.querySelector(sel);
  const qselAll = (root: ParentNode, sel: string): any[] => Array.from(root.querySelectorAll(sel));

  // ---------- Shared types ----------

  interface ApiOptions {
    method?: string;
    body?: any;
    headers?: Record<string, string>;
  }

  interface UiDialogOptions {
    title?: string;
    message?: string;
    input?: boolean;
    value?: string;
    placeholder?: string;
    okLabel?: string;
    danger?: boolean;
  }

  interface CodeViewerOptions {
    startLine?: number;
    lineNumbers?: string[] | null;
    numbered?: boolean;
    cls?: string;
  }

  interface SwitchViewOptions {
    force?: boolean;
  }

  interface SubagentCardOptions {
    compact?: boolean;
  }

  interface SkillEditorOptions {
    title?: string;
    filename?: string;
    scope?: string;
    content?: string;
    fullscreen?: boolean;
    openAI?: boolean;
  }

  interface PackInstallOptions {
    kind?: string;
    title?: string;
    filename?: string;
    scope?: string;
    content?: string;
    fullscreen?: boolean;
    openAI?: boolean;
  }

  interface LoadSessionOptions {
    fromStepDone?: boolean;
    forceScroll?: boolean;
  }

  interface PackCommand {
    name?: string;
    signature?: string;
    description?: string;
    handler?: string;
    timeout?: number;
    target?: string;
    takes_header?: boolean;
    takes_body?: boolean;
  }

  interface Theme {
    id?: string;
    name?: string;
    is_light?: boolean;
    colors?: Record<string, string>;
    [key: string]: any;
  }

  // Server entities. The API evolves independently of this UI, so shapes stay
  // open ([key: string]: any) while the fields the UI relies on are named.
  interface Session {
    id: number;
    title?: string;
    turns?: number;
    active?: boolean;
    [key: string]: any;
  }

  interface Provider {
    id: string;
    name?: string;
    base_url?: string;
    kind?: string;
    [key: string]: any;
  }

  interface ModelInfo {
    id: string;
    name?: string;
    provider?: string;
    [key: string]: any;
  }

  interface Pack {
    name: string;
    enabled?: boolean;
    builtin?: boolean;
    [key: string]: any;
  }

  interface Skill {
    name: string;
    description?: string;
    scope?: string;
    [key: string]: any;
  }

  interface Persona {
    name: string;
    description?: string;
    [key: string]: any;
  }

  interface McpServer {
    name: string;
    transport?: string;
    [key: string]: any;
  }

  interface StatusInfo {
    version?: string;
    busy?: boolean;
    connected?: boolean;
    model?: string;
    provider_id?: string;
    effort?: string;
    live_status?: string;
    context_window?: number;
    effective_context_window?: number;
    [key: string]: any;
  }

  interface UpdateInfo {
    state?: string;
    version?: string;
    dismissed?: boolean;
    [key: string]: any;
  }
  const esc = (s) =>
    String(s ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");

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

  // ---------- Custom select (keeps the native element for value/events) ----------

  const uiSelectCloseFns = [];

  function closeAllUiSelects() {
    uiSelectCloseFns.forEach((fn) => fn());
  }

  function enhanceSelect(sel: HTMLSelectElement) {
    if (!sel || sel.dataset.uiSelect) return;
    sel.dataset.uiSelect = "1";
    const wrap = document.createElement("div");
    wrap.className = "ui-select";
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
      const r = btn.getBoundingClientRect();
      menu.classList.toggle("up", r.top > window.innerHeight * 0.55);
      menu.hidden = false;
      btn.setAttribute("aria-expanded", "true");
    });
    document.addEventListener("click", (e) => {
      if (!wrap.contains(tgt(e))) closeMenu();
    });
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape" && !menu.hidden) closeMenu();
    });
    sel.addEventListener("change", syncLabel);
    new MutationObserver(syncLabel).observe(sel, { childList: true, subtree: true, attributes: true });

    // Programmatic `select.value = x` should update the visible label too.
    const desc = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, "value");
    Object.defineProperty(sel, "value", {
      configurable: true,
      get() {
        return desc.get.call(sel);
      },
      set(v) {
        desc.set.call(sel, v);
        syncLabel();
      },
    });
    syncLabel();
  }

  // ---------- In-app confirm / prompt dialog ----------

  let uiDialogResolve: ((value: any) => void) | null = null;

  function uiDialogOpen(opts: UiDialogOptions = {}): Promise<any> {
    return new Promise<any>((resolve) => {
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

  function uiConfirm(message: string, opts: UiDialogOptions = {}) {
    return uiDialogOpen({ message, ...opts });
  }

  function uiPrompt(title: string, value: string, opts: UiDialogOptions = {}) {
    return uiDialogOpen({ title, value, input: true, okLabel: "Save", ...opts });
  }

  async function copyText(text) {
    const str = String(text ?? "");
    if (navigator.clipboard && window.isSecureContext) {
      try {
        await navigator.clipboard.writeText(str);
        return true;
      } catch (_) {}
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

  async function api(path: string, opts: ApiOptions = {}): Promise<any> {
    const headers = Object.assign({}, opts.headers || {});
    if (opts.body && !headers["Content-Type"]) {
      headers["Content-Type"] = "application/json";
    }
    const res = await fetch(path, {
      method: opts.method || "GET",
      headers,
      body: opts.body ? (typeof opts.body === "string" ? opts.body : JSON.stringify(opts.body)) : undefined,
    });
    const ct = res.headers.get("content-type") || "";
    const data = ct.includes("application/json") ? await res.json() : await res.text();
    if (!res.ok) {
      const msg = (data && data.error) || (typeof data === "string" && data) || `HTTP ${res.status}`;
      throw new Error(msg);
    }
    return data;
  }

