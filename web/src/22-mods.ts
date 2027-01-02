  // ---------- Web Mods Loader & window.ColoUI v1 ----------

  type ColoModListener = (payload: any) => void;
  interface ColoModViewDef {
    id: string;
    title: string;
    group?: "workspace" | "configure";
    icon?: string;
    render?: (el: HTMLElement) => void;
    onShow?: (el: HTMLElement) => void;
    onHide?: (el: HTMLElement) => void;
    rendered?: boolean;
  }
  interface ColoModInspTabDef {
    id: string;
    title: string;
    render?: (el: HTMLElement) => void;
    rendered?: boolean;
  }
  interface ColoModSlashDef {
    name: string;
    hint: string;
    arg?: boolean;
    run: (arg: string, raw: string) => any;
  }

  const coloModListeners = new Map<string, Set<ColoModListener>>();
  const coloModViews = new Map<string, ColoModViewDef>();
  const coloModInspTabs = new Map<string, ColoModInspTabDef>();
  const coloModSlashCommands = new Map<string, ColoModSlashDef>();
  const coloModToolRenderers = new Map<string, (ctx: any) => string | null | undefined>();
  const coloModMessageDecorators: Array<(container: HTMLElement, session: any) => void> = [];

  let modEditorState: { id: string; isNew: boolean; files: Record<string, string>; fileList: string[]; activeFile: string } | null = null;

  function coloModEmit(event: string, payload?: any) {
    const set = coloModListeners.get(event);
    if (!set || !set.size) return;
    for (const fn of Array.from(set)) {
      try {
        fn(payload);
      } catch (err) {
        console.error(`[ColoUI] listener error for "${event}":`, err);
      }
    }
  }

  function coloNotifyViewChange(view: string, prev: string) {
    if (prev && prev !== view) {
      const oldDef = coloModViews.get(prev);
      const oldEl = oldDef ? $(`view-${prev}`) : null;
      if (oldDef && oldDef.onHide && oldEl) {
        try {
          oldDef.onHide(oldEl);
        } catch (err) {
          console.error(`[ColoUI] view onHide("${prev}") error:`, err);
        }
      }
    }
    coloModEmit("view:change", { view, prev });
    const nextDef = coloModViews.get(view);
    const nextEl = nextDef ? $(`view-${view}`) : null;
    if (nextDef && nextEl) {
      if (!nextDef.rendered && typeof nextDef.render === "function") {
        nextDef.rendered = true;
        try {
          nextDef.render(nextEl);
        } catch (err) {
          console.error(`[ColoUI] view render("${view}") error:`, err);
        }
      }
      if (typeof nextDef.onShow === "function") {
        try {
          nextDef.onShow(nextEl);
        } catch (err) {
          console.error(`[ColoUI] view onShow("${view}") error:`, err);
        }
      }
    }
  }

  function coloNotifyInspectorTab(tabId: string) {
    const def = coloModInspTabs.get(tabId);
    const el = def ? $(`insp-${tabId}`) : null;
    if (def && el && !def.rendered && typeof def.render === "function") {
      def.rendered = true;
      try {
        def.render(el);
      } catch (err) {
        console.error(`[ColoUI] inspector tab "${tabId}" error:`, err);
      }
    }
  }

  function coloAllSlashCommands(): SlashCommand[] {
    const out: SlashCommand[] = [...SLASH_COMMANDS];
    for (const cmd of coloModSlashCommands.values()) {
      if (!out.some((x) => x.name === cmd.name)) {
        out.push({ name: cmd.name, hint: cmd.hint, arg: cmd.arg });
      }
    }
    return out;
  }

  async function coloRunModSlashCommand(name: string, arg: string, raw: string): Promise<boolean> {
    const cmd = coloModSlashCommands.get(name.toLowerCase());
    if (!cmd) return false;
    try {
      await cmd.run(arg, raw);
    } catch (err: any) {
      console.error(`[ColoUI] slash command "${name}" error:`, err);
      toast(err && err.message ? err.message : `Command ${name} failed`, "err");
    }
    return true;
  }

  function coloRenderModTool(opts: any): string {
    const rawName = String(opts && opts.cmdName ? opts.cmdName : "");
    const bare = rawName.startsWith("&") ? rawName.slice(1) : rawName;
    const fn = coloModToolRenderers.get(rawName) || coloModToolRenderers.get(bare);
    if (!fn) return "";
    try {
      const res = fn(opts);
      if (typeof res === "string" && res.trim()) {
        return res;
      }
    } catch (err) {
      console.error(`[ColoUI] tool renderer "${rawName}" error:`, err);
    }
    return "";
  }

  function coloRunMessageDecorators(container: HTMLElement, session: any) {
    if (!coloModMessageDecorators.length) return;
    for (const fn of coloModMessageDecorators) {
      try {
        fn(container, session);
      } catch (err) {
        console.error("[ColoUI] message decorator error:", err);
      }
    }
  }

  function initColoUI() {
    const ColoUI = {
      apiVersion: 1,
      on(event: string, fn: ColoModListener) {
        if (typeof fn !== "function") return () => {};
        let set = coloModListeners.get(event);
        if (!set) {
          set = new Set();
          coloModListeners.set(event, set);
        }
        set.add(fn);
        return () => set!.delete(fn);
      },
      off(event: string, fn: ColoModListener) {
        const set = coloModListeners.get(event);
        if (set) set.delete(fn);
      },
      registerView(def: ColoModViewDef) {
        if (!def || !def.id || !def.title) throw new Error("registerView requires { id, title }");
        const id = String(def.id).replace(/[^a-z0-9_-]/gi, "").toLowerCase();
        if (!id || $(`view-${id}`)) throw new Error(`View id "${id}" is invalid or already exists`);
        const entry: ColoModViewDef = { ...def, id, rendered: false };
        coloModViews.set(id, entry);

        const group = def.group === "workspace" ? "workspace" : "configure";
        const groupEl = qs(`.nav-group[data-group="${group}"] .nav-group-items`) || qs(".nav-list");
        if (groupEl) {
          const btn = document.createElement("button");
          btn.type = "button";
          btn.className = "nav-item";
          btn.dataset.view = id;
          btn.title = def.title;
          const iconHtml =
            def.icon ||
            `<svg viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="1.9"><circle cx="12" cy="12" r="9"/><path d="M12 8v8M8 12h8"/></svg>`;
          btn.innerHTML = `${iconHtml}<span>${esc(def.title)}</span>`;
          groupEl.appendChild(btn);
        }
        const body = qs(".workspace-body");
        if (body) {
          const sec = document.createElement("section");
          sec.className = "view mod-custom-view";
          sec.id = `view-${id}`;
          const insp = $("inspector");
          if (insp) body.insertBefore(sec, insp);
          else body.appendChild(sec);
        }
        return id;
      },
      registerInspectorTab(def: ColoModInspTabDef) {
        if (!def || !def.id || !def.title) throw new Error("registerInspectorTab requires { id, title }");
        const id = String(def.id).replace(/[^a-z0-9_-]/gi, "").toLowerCase();
        if (!id || $(`insp-${id}`)) throw new Error(`Inspector tab "${id}" is invalid or already exists`);
        coloModInspTabs.set(id, { ...def, id, rendered: false });
        const tabs = qs(".inspector-tabs");
        const body = qs(".inspector-body");
        if (tabs && body) {
          const btn = document.createElement("button");
          btn.type = "button";
          btn.className = "insp-tab";
          btn.dataset.tab = id;
          btn.textContent = def.title;
          tabs.appendChild(btn);

          const pane = document.createElement("div");
          pane.className = "insp-pane mod-custom-insp";
          pane.id = `insp-${id}`;
          body.appendChild(pane);
        }
        return id;
      },
      registerTopbarAction(def: { id: string; label: string; title?: string; className?: string; onClick: (ev: Event) => void }) {
        const host = $("topbar-mod-actions");
        if (!host || !def || !def.id || typeof def.onClick !== "function") return null;
        const btn = document.createElement("button");
        btn.type = "button";
        btn.className = def.className || "btn-ghost";
        btn.dataset.modAction = def.id;
        btn.textContent = def.label || def.id;
        if (def.title) btn.title = def.title;
        btn.addEventListener("click", def.onClick);
        host.appendChild(btn);
        return btn;
      },
      registerTopbarWidget(def: { id: string; className?: string; title?: string; render?: (el: HTMLElement) => void }) {
        const host = $("topbar-mod-actions");
        if (!host || !def || !def.id) return null;
        const wid = String(def.id).replace(/[^a-z0-9_-]/gi, "").toLowerCase();
        if (!wid) return null;
        let el = host.querySelector(`[data-mod-widget="${wid}"]`) as HTMLElement | null;
        if (el) {
          el.innerHTML = "";
        } else {
          el = document.createElement("div");
          el.dataset.modWidget = wid;
          host.appendChild(el);
        }
        el.className = def.className ? `mod-topbar-widget ${def.className}` : "mod-topbar-widget";
        if (def.title) el.title = def.title;
        if (typeof def.render === "function") {
          try {
            def.render(el);
          } catch (err) {
            console.error(`[ColoUI] topbar widget "${wid}" render error:`, err);
          }
        }
        return el;
      },
      registerComposerAction(def: { id: string; label: string; title?: string; onClick: (ev: Event) => void }) {
        const host = $("composer-mod-actions");
        if (!host || !def || !def.id || typeof def.onClick !== "function") return null;
        const btn = document.createElement("button");
        btn.type = "button";
        btn.className = "icon-btn";
        btn.dataset.modAction = def.id;
        btn.textContent = def.label || def.id;
        if (def.title) btn.title = def.title;
        btn.addEventListener("click", def.onClick);
        host.appendChild(btn);
        return btn;
      },
      registerSlashCommand(def: ColoModSlashDef) {
        if (!def || !def.name || typeof def.run !== "function") return;
        const nm = (def.name.startsWith("/") ? def.name : `/${def.name}`).toLowerCase();
        coloModSlashCommands.set(nm, {
          name: nm,
          hint: def.hint || "Custom mod command",
          arg: !!def.arg,
          run: def.run,
        });
      },
      registerToolRenderer(toolName: string, fn: (ctx: any) => string | null | undefined) {
        if (!toolName || typeof fn !== "function") return;
        coloModToolRenderers.set(toolName, fn);
      },
      registerMessageDecorator(fn: (container: HTMLElement, session: any) => void) {
        if (typeof fn === "function") coloModMessageDecorators.push(fn);
      },
      storage(modId: string) {
        const prefix = `colo.mod.${String(modId || "default")}.`;
        return {
          get(key: string, fallback: any = null) {
            try {
              const raw = localStorage.getItem(prefix + key);
              return raw === null ? fallback : JSON.parse(raw);
            } catch (_: any) {
              return fallback;
            }
          },
          set(key: string, val: any) {
            try {
              localStorage.setItem(prefix + key, JSON.stringify(val));
            } catch (_: any) {}
          },
          remove(key: string) {
            try {
              localStorage.removeItem(prefix + key);
            } catch (_: any) {}
          },
        };
      },
      api: (path: string, opts?: any) => api(path, opts),
      toast: (msg: string, kind?: any) => toast(msg, kind),
      escapeHtml: (s: any) => esc(s),
      switchView: (id: string) => switchView(id),
      getState: () => ({
        view: state.view,
        status: state.status ? { ...state.status } : null,
        activeSession: state.activeSession ? { ...state.activeSession } : null,
        theme: state.themes[state.activeThemeIdx] || null,
        safeMode: !!state.webModSafeMode,
      }),
      async sendMessage(text: string) {
        const msg = String(text || "").trim();
        if (!msg) return;
        const ta = $("composer-input");
        const form = $("composer-form");
        if (ta && form) {
          ta.value = msg;
          syncComposerHeight();
          syncComposerSendState();
          form.dispatchEvent(new Event("submit", { cancelable: true }));
        }
      },
    };
    (window as any).ColoUI = ColoUI;
  }

  function detectModSafeMode(): boolean {
    try {
      const qs = new URLSearchParams(window.location.search || "");
      const nm = qs.get("nomods");
      const sf = qs.get("safe");
      if (nm !== null && nm !== "0" && nm !== "false") return true;
      if (sf !== null && sf !== "0" && sf !== "false") return true;
    } catch (_: any) {}
    return false;
  }

  function modAssetUrl(id: string, rel: string, bust?: number): string {
    const cleanRel = String(rel || "")
      .split("/")
      .map((s) => encodeURIComponent(s))
      .join("/");
    const base = `/mods/${encodeURIComponent(id)}/${cleanRel}`;
    return bust ? `${base}?v=${bust}` : base;
  }

  async function bootWebMods() {
    state.webModSafeMode = detectModSafeMode();
    try {
      const res = await api("/api/web-mods");
      state.webMods = Array.isArray(res.mods) ? res.mods : [];
      state.webModsMeta = {
        mods_dir: res.mods_dir || "",
        disabled_by_flag: !!res.disabled_by_flag,
      };
    } catch (err: any) {
      console.warn("[ColoUI] failed to fetch /api/web-mods:", err);
      state.webMods = [];
    }
    const badge = $("badge-mods");
    if (badge) badge.textContent = String(state.webMods.length);

    const disabled = state.webModSafeMode || !!state.webModsMeta.disabled_by_flag;
    if (!disabled) {
      const bust = Date.now();
      for (const m of state.webMods) {
        if (!m.enabled || m.error) {
          state.webModRuntime.set(m.id, { status: m.error ? "error" : "disabled", error: m.error || "" });
          continue;
        }
        try {
          for (const css of m.styles || []) {
            const link = document.createElement("link");
            link.rel = "stylesheet";
            link.href = modAssetUrl(m.id, css, bust);
            link.dataset.coloMod = m.id;
            document.head.appendChild(link);
          }
          for (const js of m.scripts || []) {
            const modNs = await import(modAssetUrl(m.id, js, bust));
            const initFn = modNs && (typeof modNs.default === "function" ? modNs.default : typeof modNs.init === "function" ? modNs.init : null);
            if (initFn) {
              await initFn((window as any).ColoUI);
            }
          }
          state.webModRuntime.set(m.id, { status: "loaded" });
        } catch (err: any) {
          qsa(`link[data-colo-mod="${CSS.escape(m.id)}"]`, document.head).forEach((el) => el.remove());
          const msg = err && err.message ? err.message : String(err);
          console.error(`[mod:${m.id}] load failed:`, err);
          state.webModRuntime.set(m.id, { status: "error", error: msg });
        }
      }
    }
    if (
      state.activeSession &&
      (coloModToolRenderers.size > 0 || coloModMessageDecorators.length > 0)
    ) {
      if (coloModToolRenderers.size > 0) {
        renderChat();
      } else {
        coloRunMessageDecorators($("chat-messages"), state.activeSession);
      }
    }
    if (state.view === "mods") renderModsView();
    coloModEmit("ready", (window as any).ColoUI.getState());
  }

  async function loadWebMods(): Promise<boolean> {
    let ok = false;
    try {
      const res = await api("/api/web-mods");
      state.webMods = Array.isArray(res.mods) ? res.mods : [];
      state.webModsMeta = {
        mods_dir: res.mods_dir || "",
        disabled_by_flag: !!res.disabled_by_flag,
      };
      const badge = $("badge-mods");
      if (badge) badge.textContent = String(state.webMods.length);
      ok = true;
    } catch (e: any) {
      toast(e.message, "err");
    }
    renderModsView();
    return ok;
  }

  function renderModsView() {
    const grid = $("mods-grid");
    const banner = $("mods-safe-banner");
    const safeBtn = $("btn-mods-safemode");
    if (safeBtn) {
      safeBtn.href = state.webModSafeMode ? window.location.pathname : "?nomods=1";
      safeBtn.textContent = state.webModSafeMode ? "Exit Safe Mode" : "Safe Mode";
    }
    if (banner) {
      if (state.webModSafeMode) {
        banner.hidden = false;
        banner.innerHTML = `<strong>Safe Mode active</strong> (<code>?nomods=1</code>) — mods are not loaded in this tab. Click <strong>Exit Safe Mode</strong> to load enabled mods again.`;
      } else if (state.webModsMeta.disabled_by_flag) {
        banner.hidden = false;
        banner.innerHTML = `<strong>Mods disabled by server flag</strong> (<code>--no-web-mods</code> or <code>COLOSSEUM_NO_WEB_MODS=1</code>).`;
      } else {
        banner.hidden = true;
      }
    }
    if (state.webModsMeta && $("mods-paths")) {
      renderPathRows("mods-paths", [{ label: "Global", path: state.webModsMeta.mods_dir }]);
    }
    if (!grid) return;
    if (!state.webMods.length) {
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">No Web Mods installed yet. Click <strong>+ New Mod</strong> (or run <code>colo mod create my-mod</code> / <code>/mods create my-mod</code> in TUI).</p></div>`;
      return;
    }
    grid.innerHTML = state.webMods
      .map((m) => {
        const rt = state.webModRuntime.get(m.id);
        const err = m.error || (rt && rt.error) || "";
        const pillCls = err ? "error" : rt && rt.status === "loaded" ? "loaded" : "";
        const pillLbl = err
          ? "error"
          : rt && rt.status === "loaded"
          ? "loaded"
          : !m.enabled
          ? "disabled"
          : state.webModSafeMode
          ? "safe mode"
          : state.webModsMeta.disabled_by_flag
          ? "disabled by flag"
          : "pending reload";
        const filesSummary = [
          ...(m.styles || []).map((x: string) => `css:${x}`),
          ...(m.scripts || []).map((x: string) => `js:${x}`),
        ].join(" · ");
        return `
          <article class="mod-card${err ? " has-error" : ""}">
            <div class="mod-card-head">
              <div>
                <div class="mod-card-title">
                  <strong>${esc(m.name || m.id)}</strong>
                  <span class="mod-status-pill ${pillCls}">${esc(pillLbl)}</span>
                </div>
                <span class="mod-card-id">${esc(m.id)} · v${esc(m.version || "1.0.0")} · ord ${Number(m.order ?? 100)}</span>
              </div>
              <button type="button" class="chip-btn mod-toggle-btn" data-mid="${esc(m.id)}" data-next="${m.enabled ? "0" : "1"}">${m.enabled ? "Disable" : "Enable"}</button>
            </div>
            ${m.description ? `<p class="mod-card-desc">${esc(m.description)}</p>` : ""}
            ${filesSummary ? `<div class="mod-card-meta">${esc(filesSummary)}</div>` : ""}
            ${err ? `<div class="mod-card-err">${esc(err)}</div>` : ""}
            <div class="mod-card-acts">
              <button type="button" class="chip-btn mod-edit-btn" data-mid="${esc(m.id)}">Edit Files</button>
              <button type="button" class="chip-btn mod-ai-btn" data-mid="${esc(m.id)}" title="Open AI Mod Builder for this mod">✦ AI</button>
              <button type="button" class="chip-btn mod-del-btn" data-mid="${esc(m.id)}" style="color:var(--removed);margin-left:auto">Delete</button>
            </div>
          </article>`;
      })
      .join("");

    qselAll(grid, ".mod-toggle-btn").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const id = btn.dataset.mid;
        const next = btn.dataset.next === "1";
        try {
          const res = await api(`/api/web-mods/${encodeURIComponent(id)}`, {
            method: "PATCH",
            body: { enabled: next },
          });
          state.webMods = res.mods || [];
          renderModsView();
          toast(`Mod '${id}' ${next ? "enabled" : "disabled"} — reload page to apply`);
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
    qselAll(grid, ".mod-edit-btn").forEach((btn) => {
      btn.addEventListener("click", () => openModEditor(btn.dataset.mid));
    });
    qselAll(grid, ".mod-ai-btn").forEach((btn) => {
      btn.addEventListener("click", () => openModEditor(btn.dataset.mid, { openAI: true }));
    });
    qselAll(grid, ".mod-del-btn").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const id = btn.dataset.mid;
        if (!(await uiConfirm(`Delete Web Mod '${id}' and all its files?`, { danger: true, okLabel: "Delete" }))) {
          return;
        }
        try {
          const res = await api(`/api/web-mods/${encodeURIComponent(id)}`, { method: "DELETE" });
          state.webMods = res.mods || [];
          state.webModRuntime.delete(id);
          const badge = $("badge-mods");
          if (badge) badge.textContent = String(state.webMods.length);
          renderModsView();
          toast(`Deleted mod '${id}' — reload page to clear loaded scripts`);
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
  }

  function getModFileLang(filename: string): string {
    const fn = String(filename || "").trim().toLowerCase();
    const dot = fn.lastIndexOf(".");
    const ext = dot > 0 ? fn.slice(dot + 1) : "";
    if (ext === "json") return "json";
    if (ext === "css" || ext === "scss") return "css";
    if (ext === "html" || ext === "htm" || ext === "svg" || ext === "xml") return "html";
    if (ext === "md" || ext === "markdown") return "md";
    if (ext === "txt") return "plain";
    return "js";
  }

  function setModEditorFullscreen(on: boolean) {
    state.modEditorFullscreen = !!on;
    const dlg = $("mod-editor-dialog");
    const bd = $("mod-editor-modal");
    const btn = $("btn-mod-fullscreen");
    if (dlg) dlg.classList.toggle("fullscreen", state.modEditorFullscreen);
    if (bd) bd.classList.toggle("editor-fullscreen", state.modEditorFullscreen);
    if (btn) {
      btn.classList.toggle("active", state.modEditorFullscreen);
      btn.textContent = state.modEditorFullscreen ? "⤡ Exit Fullscreen" : "⛶ Fullscreen";
    }
    requestAnimationFrame(syncModEditorView);
  }

  function setModAiOpen(on: boolean) {
    state.modAiOpen = !!on;
    const pane = $("mod-ai-pane");
    const btn = $("btn-mod-ai-toggle");
    setDockPane(pane, state.modAiOpen);
    if (btn) btn.classList.toggle("active", state.modAiOpen);
    refreshAiBuilderModelBadge();
    if (state.modAiOpen && $("mod-ai-prompt")) {
      requestAnimationFrame(() => $("mod-ai-prompt").focus());
    }
  }

  function setModValStatus(kind: string, msg: string) {
    const el = $("mod-val-status");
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

  function syncModEditorView() {
    const ta = $("mod-editor-textarea");
    const hi = $("mod-highlight");
    const pre = $("mod-pre");
    const gutter = $("mod-gutter");
    if (!ta || !hi) return;
    const text = ta.value || "";
    const active = modEditorState ? modEditorState.activeFile : "mod.js";
    const lang = getModFileLang(active);

    const idBadge = $("mod-id-badge");
    if (idBadge) {
      idBadge.textContent = modEditorState ? (modEditorState.isNew ? "NEW" : modEditorState.id.toUpperCase()) : "MOD";
    }
    const langBadge = $("mod-lang-badge");
    if (langBadge) langBadge.textContent = lang.toUpperCase();

    const rendered = highlightCode(text, active);
    hi.innerHTML = text.endsWith("\n") ? rendered + " " : rendered || " ";

    const lines = text.split("\n");
    const nums: string[] = [];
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
    const stat = $("mod-stat");
    if (stat) {
      stat.textContent = `Ln ${ln}, Col ${col} · ${lines.length} line${lines.length === 1 ? "" : "s"} · ${lang.toUpperCase()}`;
    }
  }

  function modEditorSortFiles(list: string[]): string[] {
    const prio = (f: string) => (f === "mod.json" ? 0 : f === "mod.js" ? 1 : f === "style.css" ? 2 : 3);
    return Array.from(new Set(list)).sort((a, b) => prio(a) - prio(b) || a.localeCompare(b));
  }

  function renderModEditorTabs() {
    if (!modEditorState) return;
    const tabs = $("mod-editor-tabs");
    const ta = $("mod-editor-textarea");
    const meta = $("mod-editor-meta");
    if (!tabs || !ta) return;
    tabs.innerHTML = modEditorState.fileList
      .map(
        (f) =>
          `<button type="button" class="mod-editor-tab${f === modEditorState!.activeFile ? " active" : ""}" data-file="${esc(f)}">${esc(f)}</button>`
      )
      .join("");
    qselAll(tabs, ".mod-editor-tab").forEach((b) => {
      b.addEventListener("click", () => {
        if (!modEditorState) return;
        modEditorState.files[modEditorState.activeFile] = ta.value;
        modEditorState.activeFile = b.dataset.file;
        renderModEditorTabs();
      });
    });
    ta.value = modEditorState.files[modEditorState.activeFile] ?? "";
    if (meta) {
      const prefix = modEditorState.isNew ? (modEditorState.id || "new-mod") + " (unsaved)" : modEditorState.id;
      meta.textContent = `${prefix} / ${modEditorState.activeFile}`;
    }
    syncModEditorView();
  }

  function resetModAiState() {
    stopModAiRun();
    state.modAiHistory = [];
    state.modAiUndoStack = [];
    state.modAiPendingAsk = null;
    state.modAiLive = null;
    updateModAiUndoBtn();
    renderModAiLog();
  }

  let openModSeq = 0;

  function openNewModWithAI() {
    openModSeq++;
    const defaultFiles: Record<string, string> = {
      "mod.json": JSON.stringify(
        {
          id: "my-mod",
          name: "My Mod",
          version: "1.0.0",
          description: "Custom Web UI mod",
          enabled: true,
          order: 100,
          styles: ["style.css"],
          scripts: ["mod.js"],
        },
        null,
        2
      ) + "\n",
      "style.css": "/* Scoped Web UI mod styles */\n",
      "mod.js":
        "// Colosseum Web UI mod (window.ColoUI v1)\nexport default function init(ColoUI) {\n  // Describe what you want in the AI Mod Builder ->\n}\n",
    };
    modEditorState = {
      id: "",
      isNew: true,
      files: defaultFiles,
      fileList: ["mod.json", "mod.js", "style.css"],
      activeFile: "mod.js",
    };
    resetModAiState();
    setModValStatus("", "");
    $("mod-editor-title").textContent = "New Web Mod";
    renderModEditorTabs();
    setModEditorFullscreen(false);
    setModAiOpen(true);
    $("mod-editor-modal").hidden = false;
    requestAnimationFrame(() => {
      if ($("mod-ai-prompt")) $("mod-ai-prompt").focus();
    });
  }

  async function openModEditor(id: string, opts: { openAI?: boolean } = {}) {
    const seq = ++openModSeq;
    try {
      const res = await api(`/api/web-mods/${encodeURIComponent(id)}`);
      if (seq !== openModSeq) return;
      const files: Record<string, string> = res.files || {};
      const editable = modEditorSortFiles(Object.keys(files));
      if (!editable.length) {
        toast("No editable text files found in mod", "err");
        return;
      }
      const preferred = ["mod.js", "style.css", "mod.json"].find((f) => editable.includes(f)) || editable[0];
      modEditorState = { id, isNew: false, files, fileList: editable, activeFile: preferred };
      resetModAiState();
      setModValStatus("", "");
      $("mod-editor-title").textContent = `Edit Web Mod: ${res.mod && res.mod.name ? res.mod.name : id}`;
      renderModEditorTabs();
      setModEditorFullscreen(false);
      setModAiOpen(!!opts.openAI);
      $("mod-editor-modal").hidden = false;
      requestAnimationFrame(() => {
        if (opts.openAI && $("mod-ai-prompt")) $("mod-ai-prompt").focus();
        else if ($("mod-editor-textarea")) $("mod-editor-textarea").focus();
      });
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  function slugifyModId(raw: string): string {
    return String(raw || "")
      .toLowerCase()
      .replace(/[^a-z0-9_-]+/g, "-")
      .replace(/^[-_]+|[-_]+$/g, "")
      .slice(0, 64);
  }

  async function saveModEditor(reloadAfter: boolean) {
    if (!modEditorState) return;
    const ta = $("mod-editor-textarea");
    if (ta) modEditorState.files[modEditorState.activeFile] = ta.value;
    try {
      if (modEditorState.isNew) {
        let metaObj: any = {};
        try {
          metaObj = JSON.parse(modEditorState.files["mod.json"] || "{}");
        } catch (je: any) {
          throw new Error(`Invalid mod.json: ${je.message}`);
        }
        let targetId = slugifyModId(metaObj.id || modEditorState.id || metaObj.name || "");
        if (!targetId || !/^[a-z0-9][a-z0-9_-]{0,63}$/.test(targetId)) {
          throw new Error("mod.json must contain a valid lowercase slug 'id' (a-z, 0-9, -, _)");
        }
        const dispName = String(metaObj.name || targetId);
        const desc = String(metaObj.description || "");
        const exists = (state.webMods || []).some((m: any) => m.id === targetId);
        if (exists) {
          const okOverwrite = await uiConfirm(
            `Web Mod '${targetId}' already exists. Overwrite its files?`,
            { danger: true, okLabel: "Overwrite" }
          );
          if (!okOverwrite) return;
        } else {
          await api("/api/web-mods", {
            method: "POST",
            body: { id: targetId, name: dispName, description: desc },
          });
        }
        const res = await api(`/api/web-mods/${encodeURIComponent(targetId)}`, {
          method: "PATCH",
          body: { files: modEditorState.files },
        });
        modEditorState.id = targetId;
        modEditorState.isNew = false;
        $("mod-editor-title").textContent = `Edit Web Mod: ${dispName}`;
        state.webMods = res.mods || state.webMods;
        const badge = $("badge-mods");
        if (badge) badge.textContent = String(state.webMods.length);
        renderModsView();
        syncModEditorView();
        const meta = $("mod-editor-meta");
        if (meta) meta.textContent = `${modEditorState.id} / ${modEditorState.activeFile}`;
        if (reloadAfter) {
          window.location.reload();
          return;
        }
        toast(`Saved new mod '${targetId}'`);
        return;
      }
      const res = await api(`/api/web-mods/${encodeURIComponent(modEditorState.id)}`, {
        method: "PATCH",
        body: { files: modEditorState.files },
      });
      state.webMods = res.mods || state.webMods;
      renderModsView();
      if (reloadAfter) {
        window.location.reload();
        return;
      }
      toast(`Saved mod '${modEditorState.id}'`);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  // ---------- AI Web Mod Builder Client ----------

  function updateModAiUndoBtn() {
    const btn = $("btn-mod-ai-undo");
    if (!btn) return;
    const n = (state.modAiUndoStack || []).length;
    btn.hidden = n === 0;
    btn.disabled = !!state.modAiBusy;
    const lbl = n > 0 ? `Undo last AI turn (${n})` : "Undo AI edit";
    btn.title = lbl;
    btn.setAttribute("aria-label", lbl);
  }

  function undoModAiTurn(targetIdx?: number) {
    if (state.modAiBusy) {
      toast("Stop AI build before undoing", "err");
      return;
    }
    let snap: any = null;
    if (typeof targetIdx === "number") {
      const msg = (state.modAiHistory || [])[targetIdx];
      snap = msg && msg.undoSnap ? msg.undoSnap : null;
    } else if (state.modAiUndoStack && state.modAiUndoStack.length > 0) {
      snap = state.modAiUndoStack.pop();
    }
    if (!snap || !modEditorState) return;
    modEditorState.files = { ...snap.files };
    modEditorState.fileList = modEditorSortFiles(Object.keys(modEditorState.files));
    modEditorState.activeFile = modEditorState.files[snap.activeFile] !== undefined
      ? snap.activeFile
      : modEditorState.fileList[0] || "mod.json";
    if (typeof snap.modId === "string") modEditorState.id = snap.modId;
    const keepLen = Math.min(state.modAiHistory.length, snap.historyIdx);
    state.modAiHistory.length = Math.max(0, keepLen);
    state.modAiUndoStack = (state.modAiUndoStack || []).filter(
      (s: any) => s.historyIdx < snap.historyIdx
    );
    state.modAiPendingAsk = null;
    const promptEl = $("mod-ai-prompt");
    if (promptEl && snap.prompt && (typeof targetIdx === "number" || !promptEl.value.trim())) {
      promptEl.value = snap.prompt;
      promptEl.focus();
    }
    setModValStatus("", "");
    renderModEditorTabs();
    updateModAiUndoBtn();
    renderModAiLog();
    toast("Undid AI turn");
  }

  function wireModAiLogStick(log: HTMLElement) {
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

  function isModAiLogSticky(log: HTMLElement) {
    wireModAiLogStick(log);
    const gap = log.scrollHeight - log.scrollTop - log.clientHeight;
    return log.dataset.stick !== "0" && gap <= 24;
  }

  function renderModAiLog(forceScroll = false) {
    const log = $("mod-ai-log");
    const empty = $("mod-ai-empty");
    if (!log) return;
    wireModAiLogStick(log);
    if (forceScroll) log.dataset.stick = "1";
    const shouldStick = forceScroll || isModAiLogSticky(log);
    const items = state.modAiHistory || [];
    const hasLive = !!state.modAiLive;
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
          state.modAiPendingAsk &&
          state.modAiPendingAsk === m.ask &&
          !state.modAiBusy;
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
                return `<button type="button" class="ask-opt-btn editor-ai-ask-btn" data-mod-ai-ans="${esc(lbl)}" ${isActiveAsk ? "" : "disabled"}>${isMulti ? `<span class="ask-chk" aria-hidden="true">○</span> ` : ""}<strong>${esc(lbl)}</strong>${desc ? ` <span class="muted-text">— ${esc(desc)}</span>` : ""}</button>`;
              })
              .join("")}
          </div>
          ${isMulti && isActiveAsk ? `<div style="margin-top:6px"><button type="button" class="btn-primary btn-sm" data-mod-ai-ask-submit disabled>Submit selection</button></div>` : ""}
          ${isActiveAsk ? `<div class="muted-text" style="font-size:11px;margin-top:5px">Pick an option above or type a custom reply below.</div>` : ""}`;
        if (isActiveAsk) {
          const selected = new Set<string>();
          const submitMulti = qsel(askWrap, "[data-mod-ai-ask-submit]");
          qselAll(askWrap, "[data-mod-ai-ans]").forEach((b) => {
            b.addEventListener("click", () => {
              const ans = b.dataset.modAiAns || "";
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
                state.modAiPendingAsk = null;
                runModAiBuilder(ans);
              }
            });
          });
          if (submitMulti) {
            submitMulti.addEventListener("click", () => {
              if (!selected.size) return;
              m.askAnswered = true;
              state.modAiPendingAsk = null;
              runModAiBuilder(Array.from(selected).join(", "));
            });
          }
        }
        div.appendChild(askWrap);
      }
      const copyRaw = aiBuilderMsgCopyText(m);
      const canUndo = !state.modAiBusy && !!m.undoSnap;
      if (copyRaw || canUndo) {
        const foot = document.createElement("div");
        foot.className = "editor-ai-msg-foot";
        const actions = document.createElement("div");
        actions.className = "editor-ai-msg-actions";
        if (canUndo) {
          const uBtn = document.createElement("button");
          uBtn.type = "button";
          uBtn.className = "tiny-copy-btn";
          uBtn.title = "Undo this AI turn and restore previous mod files";
          uBtn.setAttribute("aria-label", uBtn.title);
          uBtn.innerHTML = ICON_UNDO;
          const undoTargetIdx = idx;
          uBtn.addEventListener("click", () => undoModAiTurn(undoTargetIdx));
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
    renderModAiLiveCard(shouldStick);
    if (shouldStick) log.scrollTop = log.scrollHeight;
  }

  function renderModAiLiveCard(forceStick: boolean | null = null) {
    const log = $("mod-ai-log");
    if (!log) return;
    const shouldStick = forceStick !== null ? forceStick : isModAiLogSticky(log);
    const live = state.modAiLive;
    let card = qsel(log, ".editor-ai-live");
    if (!live) {
      if (card) card.remove();
      return;
    }
    const empty = $("mod-ai-empty");
    if (empty) empty.hidden = true;
    if (!card) {
      card = document.createElement("div");
      card.className = "editor-ai-live";
      card.innerHTML = `
        <div class="editor-ai-live-head">
          <span class="spinner accent" aria-hidden="true"></span>
          <span class="sb-label shimmer" data-mod-live-status></span>
          <span class="editor-ai-live-meta" data-mod-live-meta></span>
        </div>
        <div class="think think-live editor-ai-think" data-mod-live-think hidden>
          <button type="button" class="think-head" data-mod-think-toggle>
            <span class="step-dot run" data-mod-think-dot aria-hidden="true"></span>
            <span class="think-title shimmer" data-mod-think-title>Reasoning</span>
            <span class="think-meta" data-mod-think-meta></span>
            <span class="think-mode-hint" data-mod-think-hint></span>
            <span class="chev" aria-hidden="true"></span>
          </button>
          <div class="think-window" data-mod-think-win></div>
        </div>
        <div class="editor-ai-tools" data-mod-live-tools hidden></div>
        <div class="editor-ai-live-say msg-body" data-mod-live-say hidden></div>`;
      const tgl = qsel(card, "[data-mod-think-toggle]");
      if (tgl) {
        tgl.addEventListener("click", () => {
          state.modAiThinkOpen = !state.modAiThinkOpen;
          renderModAiLiveCard();
        });
      }
      log.appendChild(card);
    }

    const stEl = qsel(card, "[data-mod-live-status]");
    const metaEl = qsel(card, "[data-mod-live-meta]");
    const lbl = live.status || (live.reasoning ? "Thinking" : "Building");
    const fullLbl = /(\.\.\.|…)$/.test(lbl) ? lbl : `${lbl}…`;
    if (stEl && stEl.textContent !== fullLbl) stEl.textContent = fullLbl;

    const secs = ((Date.now() - live.startedAt) / 1000).toFixed(1);
    const metaParts: string[] = [];
    if (live.step > 0) metaParts.push(`step ${live.step}`);
    metaParts.push(`${secs}s`);
    const metaStr = metaParts.join(" · ");
    if (metaEl && metaEl.textContent !== metaStr) metaEl.textContent = metaStr;

    const footerSt = $("mod-ai-status");
    if (footerSt) {
      const fTxt = `${fullLbl} (${metaStr})`;
      if (footerSt.textContent !== fTxt) footerSt.textContent = fTxt;
    }

    const thinkBox = qsel(card, "[data-mod-live-think]");
    const hasThink = !!(live.reasoning && live.reasoning.trim());
    if (thinkBox) {
      thinkBox.hidden = !hasThink;
      if (hasThink) {
        const thinkDone = !!(
          (live.say && live.say.trim()) ||
          (live.tools && live.tools.length > 0) ||
          (live.status && !/^(Thinking|Connecting)/i.test(live.status))
        );
        thinkBox.classList.toggle("open", !!state.modAiThinkOpen);
        thinkBox.classList.toggle("done", thinkDone);
        const tDot = qsel(card, "[data-mod-think-dot]");
        const tTitle = qsel(card, "[data-mod-think-title]");
        if (tDot) tDot.className = thinkDone ? "step-dot ok" : "step-dot run";
        if (tTitle) tTitle.classList.toggle("shimmer", !thinkDone);
        const tMeta = qsel(card, "[data-mod-think-meta]");
        const tHint = qsel(card, "[data-mod-think-hint]");
        const tWin = qsel(card, "[data-mod-think-win]");
        const cm = `${fmtChars(live.reasoning.length)} chars`;
        const hi = state.modAiThinkOpen ? "fold" : "expand";
        if (tMeta && tMeta.textContent !== cm) tMeta.textContent = cm;
        if (tHint && tHint.textContent !== hi) tHint.textContent = hi;
        if (tWin && tWin.textContent !== live.reasoning) {
          const atBottom =
            !state.modAiThinkOpen ||
            tWin.scrollHeight - tWin.scrollTop - tWin.clientHeight <= 24;
          tWin.textContent = live.reasoning;
          if (atBottom) tWin.scrollTop = tWin.scrollHeight;
        }
      }
    }

    const toolsEl = qsel(card, "[data-mod-live-tools]");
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

    const sayEl = qsel(card, "[data-mod-live-say]");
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

  function stopModAiRun() {
    state.modAiRunSeq++;
    if (state.modAiAbort) {
      try {
        state.modAiAbort.abort();
      } catch (_: any) {}
      state.modAiAbort = null;
    }
  }

  async function runModAiBuilder(overridePrompt: string | null = null) {
    if (state.modAiBusy) {
      stopModAiRun();
      return;
    }
    if (!modEditorState) return;
    const promptEl = $("mod-ai-prompt");
    const prompt =
      typeof overridePrompt === "string"
        ? overridePrompt.trim()
        : (promptEl && promptEl.value.trim()) || "";
    if (!prompt) {
      toast("Describe the Web Mod you want to build", "err");
      if (promptEl) promptEl.focus();
      return;
    }
    if (!state.status || !state.status.connected) {
      toast("Connect a provider & model first in Providers & Models", "err");
      return;
    }
    if (state.modAiPendingAsk) {
      state.modAiHistory.forEach((h) => {
        if (h.ask === state.modAiPendingAsk) h.askAnswered = true;
      });
      state.modAiPendingAsk = null;
    }

    const ta = $("mod-editor-textarea");
    if (ta) modEditorState.files[modEditorState.activeFile] = ta.value;

    state.modAiBusy = true;
    const runSeq = ++state.modAiRunSeq;
    const controller = new AbortController();
    state.modAiAbort = controller;
    const sendBtn = $("btn-mod-ai-send");
    const stEl = $("mod-ai-status");
    if (sendBtn) {
      sendBtn.disabled = false;
      sendBtn.textContent = "Stop";
      sendBtn.classList.add("danger-stop");
    }

    const priorHistory = state.modAiHistory
      .filter((x) => !x.isErr)
      .map((x) => ({
        role: x.role,
        text: x.ask
          ? `${x.text ? x.text + "\n" : ""}[Asked user]: ${x.ask.question}${x.ask.body ? "\n" + x.ask.body : ""}`
          : x.text,
      }));
    const turnSnap = {
      files: { ...modEditorState.files },
      activeFile: modEditorState.activeFile,
      modId: modEditorState.id,
      historyIdx: state.modAiHistory.length,
      prompt,
    };
    state.modAiUndoStack.push(turnSnap);
    updateModAiUndoBtn();

    state.modAiHistory.push({ role: "user", text: prompt, undoSnap: turnSnap });
    state.modAiLive = {
      startedAt: Date.now(),
      step: 1,
      status: "Connecting to sandboxed agent",
      reasoning: "",
      say: "",
      tools: [],
    };
    renderModAiLog(true);
    if (promptEl && typeof overridePrompt !== "string") promptEl.value = "";

    if (state.modAiTimer) clearInterval(state.modAiTimer);
    state.modAiTimer = setInterval(() => {
      if (state.modAiLive) renderModAiLiveCard();
    }, 250);

    const applyModFiles = (filesObj: Record<string, string>, focusPath?: string, modId?: string, modName?: string, valid?: boolean, valErr?: string) => {
      if (!modEditorState || !filesObj) return;
      modEditorState.files = { ...filesObj };
      modEditorState.fileList = modEditorSortFiles(Object.keys(modEditorState.files));
      if (modId && modEditorState.isNew) modEditorState.id = modId;
      if (modName && modEditorState.isNew) $("mod-editor-title").textContent = `New Web Mod: ${modName}`;
      if (focusPath && modEditorState.files[focusPath] !== undefined) {
        modEditorState.activeFile = focusPath;
      } else if (modEditorState.files[modEditorState.activeFile] === undefined) {
        modEditorState.activeFile = modEditorState.fileList[0] || "mod.json";
      }
      renderModEditorTabs();
      if (typeof valid === "boolean") {
        setModValStatus(
          valid ? "ok" : "err",
          valid
            ? `✓ Valid mod${modId ? ` '${modId}'` : ""}`
            : `✗ ${valErr || "Incomplete mod"}`
        );
      }
    };

    try {
      const resp = await fetch("/api/web-mods/ai-build?stream=1", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          Accept: "text/event-stream",
        },
        body: JSON.stringify({
          prompt,
          mod_id: modEditorState.id,
          active_file: modEditorState.activeFile,
          is_new: !!modEditorState.isNew,
          files: modEditorState.files,
          history: priorHistory,
          stream: true,
        }),
        signal: controller.signal,
      });

      const ctype = (resp.headers.get("content-type") || "").toLowerCase();
      let res: any = null;
      if (!resp.ok && !ctype.includes("text/event-stream")) {
        const errJson = await resp.json().catch(() => ({}));
        throw new Error(errJson.error || `HTTP ${resp.status}`);
      }

      if (ctype.includes("text/event-stream") && resp.body) {
        const reader = resp.body.getReader();
        const dec = new TextDecoder();
        let buf = "";

        const handleSseBlock = (block: string) => {
          if (runSeq !== state.modAiRunSeq) return;
          if (!block.trim()) return;
          let evName = "message";
          const dataLines: string[] = [];
          for (const line of block.split(/\r?\n/)) {
            if (line.startsWith("event:")) evName = line.slice(6).trim();
            else if (line.startsWith("data:")) dataLines.push(line.slice(5).trimStart());
          }
          if (!dataLines.length) return;
          let payload: any = null;
          try {
            payload = JSON.parse(dataLines.join("\n"));
          } catch (_: any) {
            return;
          }
          const live = state.modAiLive;
          if (!live) return;
          if (evName === "start") {
            live.status = `Thinking (${payload.model || "model"})`;
            renderModAiLiveCard();
          } else if (evName === "status") {
            live.status = payload.status || "Working";
            if (payload.step) live.step = payload.step;
            renderModAiLiveCard();
          } else if (evName === "reasoning") {
            if (typeof payload.delta === "string") live.reasoning = (live.reasoning || "") + payload.delta;
            else live.reasoning = payload.text || "";
            if (!live.status || live.status.startsWith("Connecting")) live.status = "Thinking";
            if (payload.step) live.step = payload.step;
            renderModAiLiveCard();
          } else if (evName === "say") {
            if (typeof payload.delta === "string") live.say = (live.say || "") + payload.delta;
            else live.say = payload.text || "";
            live.status = "Writing summary";
            renderModAiLiveCard();
          } else if (evName === "tool_start") {
            const label =
              payload.name === "set_file"
                ? `Writing ${payload.argument || "file"}`
                : payload.name === "delete_file"
                ? `Deleting ${payload.argument || "file"}`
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
            renderModAiLiveCard();
          } else if (evName === "tool_result") {
            const last = live.tools[live.tools.length - 1];
            const ok = payload.kind !== "err";
            const note = ok ? "ok" : (payload.output || "error").slice(0, 72);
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
              payload.name === "web" || payload.name === "fetch"
                ? "Analyzing web results"
                : "Working";
            renderModAiLiveCard();
          } else if (evName === "mod_file") {
            if (payload.files) {
              const isMidBatchPending =
                !payload.valid && /references missing file/i.test(payload.validation_error || "");
              applyModFiles(
                payload.files,
                payload.deleted ? undefined : payload.path,
                payload.mod_id,
                payload.mod_name,
                isMidBatchPending ? undefined : payload.valid,
                isMidBatchPending ? undefined : payload.validation_error
              );
              if (isMidBatchPending) {
                setModValStatus("", "Writing referenced files…");
              }
            }
          } else if (evName === "step_done") {
            live.step = (payload.step || live.step) + 1;
            renderModAiLiveCard();
          } else if (evName === "done") {
            res = payload;
          }
        };

        while (true) {
          const { value, done } = await reader.read();
          if (runSeq !== state.modAiRunSeq) return;
          if (done) break;
          buf += dec.decode(value, { stream: true });
          let idx: number;
          while ((idx = buf.indexOf("\n\n")) !== -1) {
            const blk = buf.slice(0, idx);
            buf = buf.slice(idx + 2);
            handleSseBlock(blk);
          }
        }
        if (runSeq !== state.modAiRunSeq) return;
        buf += dec.decode();
        if (buf.trim()) handleSseBlock(buf);
      } else {
        res = await resp.json();
      }
      if (runSeq !== state.modAiRunSeq) return;

      if (!res) {
        throw new Error("AI builder stream ended without a final response");
      }
      if (res.has_draft && res.files) {
        const focus = (res.changed_files && res.changed_files[res.changed_files.length - 1]) || undefined;
        applyModFiles(res.files, focus, res.mod_id, res.mod_name, res.valid, res.validation_error);
      }
      if (res.outcome === "ask" && res.ask && res.ask.question) {
        const timing = res.elapsed_ms
          ? `<span class="muted-text">${(res.elapsed_ms / 1000).toFixed(1)}s</span>`
          : "";
        state.modAiLive = null;
        state.modAiPendingAsk = res.ask;
        state.modAiHistory.push({
          role: "assistant",
          text: res.message || "",
          ask: res.ask,
          askAnswered: false,
          meta: `<span class="editor-val-badge">? Clarification needed</span> ${timing}`,
          isErr: false,
          undoSnap: turnSnap,
        });
        renderModAiLog();
        if (promptEl) promptEl.focus();
      } else {
        const hasDraft = !!res.has_draft;
        const ok = !!res.ok;
        const badgeHtml =
          hasDraft && res.valid
            ? `<span class="editor-val-badge ok">✓ Valid mod${res.mod_id ? ` '${esc(res.mod_id)}'` : ""}</span>`
            : hasDraft
            ? `<span class="editor-val-badge err">✗ ${esc(res.validation_error || "Validation error")}</span>`
            : ok
            ? `<span class="editor-val-badge">Reply</span>`
            : `<span class="editor-val-badge err">Error</span>`;
        const timing = res.elapsed_ms ? `<span class="muted-text">${(res.elapsed_ms / 1000).toFixed(1)}s</span>` : "";
        const changedHtml = (res.changed_files || []).map((f: string) => `<code>${esc(f)}</code>`).join(" ");
        state.modAiLive = null;
        state.modAiHistory.push({
          role: "assistant",
          text:
            res.message ||
            (hasDraft && res.valid
              ? "Updated mod files in editor."
              : res.error || "Failed to generate mod."),
          meta: `${badgeHtml} ${changedHtml} ${timing}`,
          isErr: !ok,
          undoSnap: turnSnap,
        });
        renderModAiLog();
        if (hasDraft && res.valid) {
          toast(`AI built valid mod '${res.mod_id || "draft"}' — click Save & Reload to apply`);
        } else if (!ok && res.error) {
          toast(res.error, "err");
        }
      }
    } catch (err: any) {
      if (runSeq !== state.modAiRunSeq) return;
      state.modAiLive = null;
      if (err && err.name === "AbortError") {
        state.modAiHistory.push({
          role: "assistant",
          text: "Build stopped.",
          isErr: true,
          undoSnap: turnSnap,
        });
        renderModAiLog();
        toast("AI build cancelled");
      } else {
        state.modAiHistory.push({
          role: "assistant",
          text: err.message,
          isErr: true,
          undoSnap: turnSnap,
        });
        renderModAiLog();
        toast(err.message, "err");
      }
    } finally {
      if (runSeq === state.modAiRunSeq) {
        if (state.modAiTimer) {
          clearInterval(state.modAiTimer);
          state.modAiTimer = null;
        }
        state.modAiAbort = null;
        state.modAiLive = null;
        state.modAiBusy = false;
        if (sendBtn) {
          sendBtn.disabled = false;
          sendBtn.textContent = "Build with AI";
          sendBtn.classList.remove("danger-stop");
        }
        if (stEl) stEl.textContent = "";
        updateModAiUndoBtn();
        renderModAiLog();
      }
    }
  }

  function initModsUI() {
    const installBtn = $("btn-mod-install");
    installBtn?.addEventListener("click", async () => {
      const url = window.prompt(
        "Paste a direct mod.json URL from a trusted source. Installing replaces any mod with the same ID. Enabled scripts run with Web UI access on page reload."
      )?.trim();
      if (!url) return;
      if (!/^https?:\/\//i.test(url)) {
        toast("Enter an HTTP or HTTPS URL for mod.json", "err");
        return;
      }
      installBtn.disabled = true;
      installBtn.textContent = "Installing…";
      try {
        const res = await api("/api/web-mods", { method: "POST", body: { install_path: url } });
        await loadWebMods();
        toast(`Installed '${res.mod.id}'. Reload the page to apply changes.`);
      } catch (err: any) {
        toast(err.message, "err");
      } finally {
        installBtn.disabled = false;
        installBtn.textContent = "Install from URL";
      }
    });

    const reloadBtn = $("btn-mods-reload");
    if (reloadBtn) {
      reloadBtn.addEventListener("click", async () => {
        if (await loadWebMods()) toast("Reloaded mods from disk");
      });
    }

    const aiNewBtn = $("btn-mod-ai-new");
    if (aiNewBtn) aiNewBtn.addEventListener("click", () => openNewModWithAI());

    const createBtn = $("btn-mod-create");
    const createModal = $("mod-create-modal");
    const closeCreate = () => {
      if (createModal) createModal.hidden = true;
    };
    if (createBtn && createModal) {
      createBtn.addEventListener("click", () => {
        $("mod-create-id").value = "";
        $("mod-create-name").value = "";
        $("mod-create-desc").value = "";
        createModal.hidden = false;
        $("mod-create-id").focus();
      });
      $("mod-create-close").addEventListener("click", closeCreate);
      $("mod-create-cancel").addEventListener("click", closeCreate);
      createModal.addEventListener("click", (e: any) => {
        if (tgt(e) === createModal) closeCreate();
      });
      $("mod-create-form").addEventListener("submit", async (e: Event) => {
        e.preventDefault();
        const id = $("mod-create-id").value.trim().toLowerCase();
        const name = $("mod-create-name").value.trim();
        const description = $("mod-create-desc").value.trim();
        try {
          const res = await api("/api/web-mods", {
            method: "POST",
            body: { id, name, description },
          });
          state.webMods = res.mods || [];
          const badge = $("badge-mods");
          if (badge) badge.textContent = String(state.webMods.length);
          closeCreate();
          renderModsView();
          toast(`Created mod '${id}'`);
          openModEditor(id);
        } catch (err: any) {
          toast(err.message, "err");
        }
      });
    }

    const editModal = $("mod-editor-modal");
    const closeEdit = () => {
      stopModAiRun();
      setModEditorFullscreen(false);
      if (editModal) editModal.hidden = true;
      modEditorState = null;
    };
    if (editModal) {
      $("mod-editor-close").addEventListener("click", closeEdit);
      $("mod-editor-cancel").addEventListener("click", closeEdit);
      $("mod-editor-save").addEventListener("click", () => saveModEditor(false));
      $("mod-editor-save-reload").addEventListener("click", () => saveModEditor(true));
      editModal.addEventListener("click", (e: any) => {
        if (tgt(e) === editModal) closeEdit();
      });
    }

    if ($("btn-mod-fullscreen")) {
      $("btn-mod-fullscreen").addEventListener("click", () =>
        setModEditorFullscreen(!state.modEditorFullscreen)
      );
    }
    if ($("btn-mod-ai-toggle")) {
      $("btn-mod-ai-toggle").addEventListener("click", () => setModAiOpen(!state.modAiOpen));
    }
    if ($("btn-mod-ai-send")) {
      $("btn-mod-ai-send").addEventListener("click", () => runModAiBuilder());
    }
    if ($("mod-ai-prompt")) {
      $("mod-ai-prompt").addEventListener("keydown", (e: any) => {
        if (e.key === "Enter" && !e.shiftKey && !e.isComposing) {
          e.preventDefault();
          if (!state.modAiBusy) runModAiBuilder();
        }
      });
    }
    if ($("btn-mod-ai-undo")) {
      $("btn-mod-ai-undo").addEventListener("click", () => undoModAiTurn());
    }
    if ($("btn-mod-ai-reset")) {
      $("btn-mod-ai-reset").addEventListener("click", () => {
        if (state.modAiBusy) stopModAiRun();
        state.modAiHistory = [];
        state.modAiUndoStack = [];
        state.modAiPendingAsk = null;
        updateModAiUndoBtn();
        renderModAiLog();
      });
    }
    qsa("[data-mod-ai-idea]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idea = btn.dataset.modAiIdea || "";
        if ($("mod-ai-prompt")) {
          $("mod-ai-prompt").value = idea;
          $("mod-ai-prompt").focus();
        }
      });
    });
    if ($("btn-mod-copy")) {
      $("btn-mod-copy").addEventListener("click", () => {
        const ta = $("mod-editor-textarea");
        if (ta) {
          copyText(ta.value);
          flashCopied($("btn-mod-copy"));
        }
      });
    }
    if ($("btn-mod-add-file")) {
      $("btn-mod-add-file").addEventListener("click", () => {
        if (!modEditorState) return;
        const raw = window.prompt("New file relative path (e.g. helper.js or panel.css):", "");
        const rel = String(raw || "").trim().replace(/\\/g, "/");
        if (!rel) return;
        if (rel.startsWith("/") || rel.includes("..") || /[^a-zA-Z0-9._/\-]/.test(rel)) {
          toast("Invalid relative file path", "err");
          return;
        }
        const ta = $("mod-editor-textarea");
        if (ta) modEditorState.files[modEditorState.activeFile] = ta.value;
        if (modEditorState.files[rel] === undefined) {
          modEditorState.files[rel] = "";
          modEditorState.fileList = modEditorSortFiles([...modEditorState.fileList, rel]);
        }
        modEditorState.activeFile = rel;
        renderModEditorTabs();
        if (ta) ta.focus();
      });
    }

    const modTa = $("mod-editor-textarea");
    if (modTa) {
      modTa.addEventListener("input", () => {
        if (modEditorState) modEditorState.files[modEditorState.activeFile] = modTa.value;
        syncModEditorView();
      });
      modTa.addEventListener("click", syncModEditorView);
      modTa.addEventListener("keyup", syncModEditorView);
      modTa.addEventListener("scroll", () => {
        const pre = $("mod-pre");
        const gutter = $("mod-gutter");
        if (pre) {
          pre.scrollTop = modTa.scrollTop;
          pre.scrollLeft = modTa.scrollLeft;
        }
        if (gutter) gutter.scrollTop = modTa.scrollTop;
      });
      modTa.addEventListener("keydown", (e: any) => {
        if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "s") {
          e.preventDefault();
          saveModEditor(false);
          return;
        }
        if (e.key === "Tab") {
          e.preventDefault();
          const s = modTa.selectionStart || 0;
          const end = modTa.selectionEnd || 0;
          modTa.value = modTa.value.slice(0, s) + "  " + modTa.value.slice(end);
          modTa.selectionStart = modTa.selectionEnd = s + 2;
          if (modEditorState) modEditorState.files[modEditorState.activeFile] = modTa.value;
          syncModEditorView();
        }
      });
    }
  }

  // Boot
  initColoUI();
  initEvents();
  initModsUI();
  refreshAll()
    .then(async () => {
      connectSSE();
      loadUpdateStatus(false);
      await bootWebMods();
    })
    .catch((e: any) => {
      $("conn-dot").classList.add("offline");
      toast(`Failed to load workspace: ${e.message}`, "err");
    });
