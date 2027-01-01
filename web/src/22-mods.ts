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

  let modEditorState: { id: string; files: Record<string, string>; fileList: string[]; activeFile: string } | null = null;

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
          const msg = err && err.message ? err.message : String(err);
          console.error(`[mod:${m.id}] load failed:`, err);
          state.webModRuntime.set(m.id, { status: "error", error: msg });
        }
      }
    }
    if (state.view === "mods") renderModsView();
    coloModEmit("ready", (window as any).ColoUI.getState());
  }

  async function loadWebMods() {
    try {
      const res = await api("/api/web-mods");
      state.webMods = Array.isArray(res.mods) ? res.mods : [];
      state.webModsMeta = {
        mods_dir: res.mods_dir || "",
        disabled_by_flag: !!res.disabled_by_flag,
      };
      const badge = $("badge-mods");
      if (badge) badge.textContent = String(state.webMods.length);
    } catch (e: any) {
      toast(e.message, "err");
    }
    renderModsView();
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
    if (meta) meta.textContent = `${modEditorState.id}/${modEditorState.activeFile}`;
  }

  async function openModEditor(id: string) {
    try {
      const res = await api(`/api/web-mods/${encodeURIComponent(id)}`);
      const files: Record<string, string> = res.files || {};
      const editable = Object.keys(files);
      if (!editable.length) {
        toast("No editable text files found in mod", "err");
        return;
      }
      const preferred = ["mod.js", "style.css", "mod.json"].find((f) => editable.includes(f)) || editable[0];
      modEditorState = { id, files, fileList: editable, activeFile: preferred };
      $("mod-editor-title").textContent = `Edit Web Mod: ${res.mod && res.mod.name ? res.mod.name : id}`;
      renderModEditorTabs();
      $("mod-editor-modal").hidden = false;
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  async function saveModEditor(reloadAfter: boolean) {
    if (!modEditorState) return;
    const ta = $("mod-editor-textarea");
    if (ta) modEditorState.files[modEditorState.activeFile] = ta.value;
    try {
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

  function initModsUI() {
    const reloadBtn = $("btn-mods-reload");
    if (reloadBtn) reloadBtn.addEventListener("click", () => loadWebMods().then(() => toast("Reloaded mods from disk")));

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
