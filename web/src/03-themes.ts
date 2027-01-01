  // ---------- Themes ----------

  function applyTheme(theme: Theme) {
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
    if (cyc) cyc.title = `Theme: ${theme.name} — click for next`;
    if (typeof coloModEmit === "function") coloModEmit("theme:change", theme);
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
    ["emphasis", "Emphasis"],
  ];

  function renderThemesGallery() {
    const grid = $("themes-grid");
    const pathsEl = $("themes-paths");
    if (pathsEl && state.themesMeta) {
      renderPathRows("themes-paths", [
        { label: "Global", path: state.themesMeta.themes_dir },
        { label: "Workspace", path: state.themesMeta.workspace_themes_dir },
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
      grid.innerHTML = `<div class="card"><p class="muted-text" style="margin:0">${
        state.themeFilter === "custom"
          ? "No custom themes yet. Click <strong>+ Custom Theme</strong> or <strong>Import JSON</strong> to create one (works in both Web UI and TUI)."
          : `No themes match "${esc(state.themeQuery)}".`
      }</p></div>`;
      return;
    }

    grid.innerHTML = list
      .map((t) => {
        const c = t.colors;
        const active = t.index === state.activeThemeIdx;
        return `
          <div class="theme-card-wrap">
            <button type="button" class="theme-card ${active ? "active" : ""}" data-theme-idx="${t.index}">
              <div class="theme-preview" style="background:${c.ink};color:${c.text}">
                <div class="tp-lines">
                  <div><span style="color:${c.keyword}">&amp;read</span> <span style="color:${c.string}">src/agent.c</span></div>
                  <div style="color:${c.muted}">§out 128 lines &middot; 92% cache</div>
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
      })
      .join("");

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
        if (!(await uiConfirm(`Delete custom theme '${btn.dataset.tid}'?`, { danger: true, okLabel: "Delete" }))) return;
        try {
          const res = await api(`/api/themes/${encodeURIComponent(btn.dataset.tid)}`, { method: "DELETE" });
          state.themes = res.themes || [];
          state.activeThemeIdx = res.active || 0;
          $("badge-themes").textContent = String(state.themes.length);
          if (res.theme) applyTheme(res.theme);
          renderThemesGallery();
          toast(`Deleted theme '${btn.dataset.tid}'`);
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    });
  }

  function updateThemeEditorPreview() {
    const prev = $("th-live-preview");
    if (!prev) return;
    const vals: Record<string, string> = {};
    qsa("#th-color-grid .color-field").forEach((f) => {
      vals[f.dataset.key] = qsel(f, ".color-field-hex").value.trim() || "#000000";
    });
    prev.style.background = vals.ink || "#101010";
    prev.style.color = vals.text || "#ffffff";
    prev.style.borderColor = vals.border || "#2c2c2c";
    prev.innerHTML = `
      <div style="display:flex;justify-content:space-between;align-items:center;padding:6px 8px;border-radius:4px;background:${esc(vals.panel)}">
        <span style="color:${esc(vals.heading)};font-weight:600">Colosseum</span>
        <span style="color:${esc(vals.accent)}">active · 94% cache</span>
      </div>
      <div style="padding:6px 8px;border-radius:4px;background:${esc(vals.raised)}">
        <span style="color:${esc(vals.keyword)}">&amp;edit</span> <span style="color:${esc(vals.string)}">src/themes.c</span>
        <div style="color:${esc(vals.added)}">+ added custom theme support</div>
        <div style="color:${esc(vals.removed)}">- hardcoded palette limit</div>
        <div style="color:${esc(vals.muted)}">/* Works in both Web UI &amp; native TUI */</div>
      </div>`;
  }

  function fillThemeEditorColors(colors: Record<string, string>) {
    const grid = $("th-color-grid");
    grid.innerHTML = THEME_COLOR_KEYS.map(([key, label]) => {
      const hex = (colors && colors[key]) || "#101010";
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

  function openThemeModal(baseTheme: Theme | null = null, asClone = false) {
    const baseSel = $("th-base");
    baseSel.innerHTML = state.themes
      .map((t) => `<option value="${esc(t.id)}">${esc(t.name)}${t.custom ? " (custom)" : ""}</option>`)
      .join("");
    const src = baseTheme || state.themes[state.activeThemeIdx] || state.themes[0];
    state.editingThemeId = baseTheme && baseTheme.custom && !asClone ? baseTheme.id : null;
    $("theme-modal-title").textContent = state.editingThemeId
      ? `Edit Custom Theme: ${baseTheme!.name}`
      : "Create Custom Theme";
    $("th-name").value = state.editingThemeId
      ? baseTheme!.name
      : asClone && baseTheme
      ? `${baseTheme!.name} Custom`
      : "";
    $("th-light").checked = !!(src && src.is_light);
    $("th-scope").value =
      baseTheme && baseTheme.source_path && baseTheme.source_path.includes(".colosseum")
        ? "workspace"
        : "global";
    if (src) baseSel.value = src.id;
    fillThemeEditorColors((src && src.colors) || {});
    $("theme-modal").hidden = false;
  }

  async function selectTheme(idx: number) {
    try {
      const res = await api("/api/theme", { method: "POST", body: { index: idx } });
      state.activeThemeIdx = res.theme.index;
      applyTheme(res.theme);
      renderThemesGallery();
      toast(`Theme set to ${res.theme.name}`);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

