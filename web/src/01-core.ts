
  const state = {
    status: null as StatusInfo | null,
    profile: null as Profile | null,
    sessions: [] as Session[],
    activeSession: null as Session | null,
    viewingSubagent: null as { name: string; round: number; sessionId: number; data: any } | null,
    subagentChatTimer: null as ReturnType<typeof setTimeout> | null,
    draftSession: false,
    themes: [] as Theme[],
    themesMeta: { themes_dir: "", workspace_themes_dir: "" },
    activeThemeIdx: 0,
    themeFilter: "all",
    themeQuery: "",
    webMods: [] as any[],
    webModsMeta: { mods_dir: "", disabled_by_flag: false },
    webModRuntime: new Map<string, { status: string; error?: string }>(),
    webModSafeMode: false,
    packs: [] as Pack[],
    packsMeta: { packs_dir: "", workspace_packs_dir: "" },
    customAgents: [] as CustomAgent[],
    customAgentsMeta: { agents_dir: "", workspace_agents_dir: "" },
    skills: [] as Skill[],
    skillsMeta: { skills_dir: "", workspace_skills_dir: "" },
    editorKind: "pack",
    editorFullscreen: false,
    skillEditorFullscreen: false,
    skillEditorReadonly: false,
    skillAiOpen: false,
    skillAiBusy: false,
    skillAiHistory: [] as any[],
    skillAiUndoStack: [] as any[],
    skillAiAbort: null as AbortController | null,
    skillAiTimer: null as ReturnType<typeof setInterval> | null,
    skillAiLive: null as any,
    skillAiThinkOpen: false,
    skillAiPendingAsk: null as any,
    aiBuilderOpen: false,
    aiBuilderBusy: false,
    aiBuilderHistory: [] as any[],
    aiBuilderUndoStack: [] as any[],
    aiBuilderAbort: null as AbortController | null,
    aiBuilderTimer: null as ReturnType<typeof setInterval> | null,
    aiBuilderLive: null as any,
    aiBuilderThinkOpen: false,
    aiBuilderPendingAsk: null as any,
    modEditorFullscreen: false,
    modAiOpen: false,
    modAiBusy: false,
    modAiHistory: [] as any[],
    modAiUndoStack: [] as any[],
    modAiAbort: null as AbortController | null,
    modAiTimer: null as ReturnType<typeof setInterval> | null,
    modAiLive: null as any,
    modAiThinkOpen: false,
    skillAiRunSeq: 0,
    aiBuilderRunSeq: 0,
    modAiRunSeq: 0,
    modAiPendingAsk: null as any,
    mcpServers: [] as McpServer[],
    mcpMeta: { user_path: "", workspace_path: "" },
    mcpToolsCache: new Map<string, any>(),
    providers: [] as Provider[],
    models: [] as ModelInfo[],
    recentModels: [] as string[],
    modelsForProvider: "",
    provFormModels: [] as string[],
    provModelsLoading: false,
    provModelsError: "",
    provModelFetchTimer: null as ReturnType<typeof setTimeout> | null,
    provSnapshot: null as string | null,
    routingSnapshot: null as string | null,
    pendingLeaveAction: null as (() => void) | null,
    wsBrowsePath: "",
    wsBrowseParent: "",
    wsBrowseHome: "",
    liveTools: [] as any[],
    streamSay: "",
    streamReasoning: "",
    queueLen: 0,
    queuedText: "",
    loadSessionSeq: 0,
    sseStreamSeq: 0,
    liveStepSeq: 0,
    sseReconnectTimer: null as ReturnType<typeof setTimeout> | null,
    connWatchdogStarted: false,
    view: "chat",
    builtinLocked: false,
    justAddedSessionId: null as number | null,
    sse: null as EventSource | null,
    snippetTab: "curl",
    editingPackName: null as string | null,
    editingMcpName: null as string | null,
    editingThemeId: null as string | null,
    openKeys: new Set<string>(),
    activityCache: new Map<string, any[]>(),
    activityLoading: new Set<string>(),
    statusEntries: new Map<string, any>(),
    liveStepOpen: false,
    liveThinkOpen: false,
    stick: true,
    busySince: 0,
    busyTimer: null as ReturnType<typeof setInterval> | null,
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
    composerFullscreen: false,
    slashIndex: 0,
    slashMatches: [] as string[],
    mentionItems: [] as string[],
    mentionIndex: 0,
    mentionTokenStart: -1,
    workspaceFiles: [] as string[],
    workspaceFilesAt: 0,
    attachments: [] as Array<{ path: string; name: string; preview: string; bytes?: number }>,
    diffFiles: [] as any[],
    btwOpen: false,
    btwBusy: false,
    btwHistory: [] as Array<{ role: string; content: string }>,
    btwAbort: null as AbortController | null,
    submittingMessage: false,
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
    readonly?: boolean;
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
    id: string;
    name: string;
    is_light?: boolean;
    colors: Record<string, string>;
    custom?: boolean;
    source_path?: string;
    index?: number;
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

  interface CustomAgent {
    name: string;
    description?: string;
    [key: string]: any;
  }

  interface McpServer {
    name: string;
    transport?: string;
    [key: string]: any;
  }

  interface Profile {
    agent?: string;
    plain_chat?: boolean;
    agent_name?: string;
    role_description?: string;
    system_prompt?: string;
    replace_system_prompt?: boolean;
    agents?: CustomAgent[];
    [key: string]: any;
  }

  interface StatusInfo {
    version?: string;
    busy?: boolean;
    connected?: boolean;
    gladius_available?: boolean;
    model?: string;
    provider_id?: string;
    effort?: string;
    live_status?: string;
    context_window?: number;
    effective_context_window?: number;
    [key: string]: any;
  }

  interface ChatEvent {
    id?: any;
    turn: number;
    kind: string;
    body?: any;
    elapsed_ms?: number;
    cycle_ms?: number;
    [key: string]: any;
  }

  interface ChatEntry {
    type: string;
    event?: ChatEvent;
    [key: string]: any;
  }

  interface UpdateInfo {
    state?: string;
    version?: string;
    dismissed?: boolean;
    [key: string]: any;
  }
  const esc = (s: any): string =>
    String(s ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");

  const MAX_ACTIVITY_CACHE = 80;
  const MAX_OPEN_KEYS = 500;

  function cacheActivity(key: string, events: any[]) {
    if (state.activityCache.has(key)) state.activityCache.delete(key);
    state.activityCache.set(key, events);
    while (state.activityCache.size > MAX_ACTIVITY_CACHE) {
      const oldest = state.activityCache.keys().next().value;
      if (oldest === undefined) break;
      state.activityCache.delete(oldest);
    }
  }

  function pruneActivityForSession(sid: number, minTurn = 0) {
    const prefix = `${sid}:`;
    for (const k of Array.from(state.activityCache.keys())) {
      if (!k.startsWith(prefix)) continue;
      if (minTurn <= 0) {
        state.activityCache.delete(k);
      } else {
        const t = Number(k.slice(prefix.length));
        if (t >= minTurn) state.activityCache.delete(k);
      }
    }
  }

  function addOpenKey(key: string) {
    if (!key) return;
    if (state.openKeys.has(key)) state.openKeys.delete(key);
    state.openKeys.add(key);
    while (state.openKeys.size > MAX_OPEN_KEYS) {
      const oldest = state.openKeys.values().next().value;
      if (oldest === undefined) break;
      state.openKeys.delete(oldest);
    }
  }

  function pruneLiveOpenKeys() {
    for (const k of Array.from(state.openKeys)) {
      if (k.startsWith("live-") || k.startsWith("sub:live:")) {
        state.openKeys.delete(k);
      }
    }
  }

  function toast(msg: any, kind = "ok") {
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

  const uiSelectCloseFns: Array<() => void> = [];

  function closeAllUiSelects() {
    uiSelectCloseFns.forEach((fn) => fn());
  }

  function enhanceSelect(sel: HTMLSelectElement) {
    if (!sel || sel.dataset.uiSelect) return;
    sel.dataset.uiSelect = "1";
    const wrap = document.createElement("div");
    wrap.className = "ui-select" + (sel.classList.contains("field-input") ? " ui-select-field" : "");
    sel.parentNode!.insertBefore(wrap, sel);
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

    // Menus are anchored with fixed positioning so an `overflow: hidden`
    // ancestor (e.g. the composer box or a modal card) can never clip them.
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
    btn.addEventListener("click", (e: Event) => {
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

    // Programmatic `select.value = x` should update the visible label too.
    const desc = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, "value")!;
    Object.defineProperty(sel, "value", {
      configurable: true,
      get() {
        return desc.get!.call(sel);
      },
      set(v) {
        desc.set!.call(sel, v);
        syncLabel();
      },
    });
    syncLabel();
  }

  // ---------- In-app confirm / prompt dialog ----------

  let uiDialogResolve: ((value: any) => void) | null = null;

  function uiDialogOpen(opts: UiDialogOptions = {}): Promise<any> {
    if (uiDialogResolve) {
      const prev = uiDialogResolve;
      uiDialogResolve = null;
      prev(null);
    }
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

  function uiDialogFinish(result: any) {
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

  // Smoothly open/close a side dock (editor AI panes) without abrupt display jumps.
  function setDockPane(pane: any, open: boolean) {
    if (!pane) return;
    const anyPane = pane as any;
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

  async function copyText(text: any) {
    const str = String(text ?? "");
    if (navigator.clipboard && window.isSecureContext) {
      try {
        await navigator.clipboard.writeText(str);
        return true;
      } catch (_: any) {}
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
    } catch (_: any) {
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

