  // ---------- Providers & Models ----------

  function providerEndpointLabel(p: any) {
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
      model: $("prov-model").value.trim(),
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
      show_reasoning: $("cfg-show-reasoning").checked,
      memo_protocol: $("cfg-memo-protocol").checked,
      auto_title: $("cfg-auto-title").checked,
    });
  }

  function getProvidersDirtyInfo() {
    const modalOpen = $("provider-modal") && !$("provider-modal").hidden;
    const provDirty = modalOpen && state.provSnapshot !== null && captureProviderFormState() !== state.provSnapshot;
    const routingDirty =
      state.routingSnapshot !== null && captureRoutingFormState() !== state.routingSnapshot;
    return { provDirty, routingDirty, any: provDirty || routingDirty };
  }

  function syncProvidersUnsavedUI() {
    const badge = $("providers-unsaved-badge");
    if (badge) badge.hidden = !getProvidersDirtyInfo().any;
  }

  function confirmLeaveProviders(proceedFn: () => void) {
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
      const msg = state.provModelsError
        ? `Could not fetch models: ${esc(state.provModelsError)}`
        : "Enter your API key (and Base URL) to load models, or type any model ID.";
      menu.innerHTML = `<div class="popover-empty">${msg}</div>`;
      if (!menu.hidden) positionProvModelMenu();
      return;
    }
    const cur = $("prov-model").value.trim();
    menu.innerHTML = filtered
      .map(
        (id) =>
          `<button type="button" class="pop-model ${id === cur ? "active" : ""}" data-mid="${esc(id)}"><span class="pop-model-id">${esc(id)}</span>${id === cur ? `<span class="pop-model-check">✓</span>` : ""}</button>`
      )
      .join("");
    qselAll(menu, ".pop-model").forEach((btn) => {
      btn.addEventListener("mousedown", (e: any) => {
        // Use mousedown so blur doesn't close menu before click fires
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

  let provFormModelsSeq = 0;

  async function fetchModelsForProviderForm(silent = false) {
    const kind = $("prov-kind").value;
    const url = $("prov-url").value.trim();
    const key = $("prov-key").value.trim();
    const id = $("prov-id").value.trim();
    if (kind !== "gladius" && !url) {
      if (!silent) toast("Enter a Base URL first", "err");
      return;
    }
    const seq = ++provFormModelsSeq;
    state.provModelsLoading = true;
    state.provModelsError = "";
    const st = $("prov-models-status");
    if (st) st.textContent = "Loading...";
    if (!$("prov-model-menu").hidden) renderProvModelMenu();
    try {
      const res = await api("/api/models", {
        method: "POST",
        body: {
          id: id || undefined,
          kind,
          base_url: url,
          api_key: key || undefined,
          user_agent: ($("prov-user-agent") && $("prov-user-agent").value.trim()) || undefined,
        },
      });
      if (seq !== provFormModelsSeq) return;
      if (!res.ok) {
        state.provFormModels = [];
        state.provModelsError = res.error || "Failed to fetch models";
        if (st) st.textContent = "";
        if (!silent) toast(state.provModelsError, "err");
      } else {
        const ids = (res.models || []).map((m: any): string => m.id).filter(Boolean);
        state.provFormModels = [...new Set<string>(ids)];
        state.provModelsError = "";
        if (st) {
          st.textContent = state.provFormModels.length
            ? `${state.provFormModels.length} model${state.provFormModels.length === 1 ? "" : "s"}`
            : "0 models";
        }
        // Also refresh routing datalist when helpful
        const dl = $("models-datalist");
        if (dl && state.provFormModels.length) {
          const merged = [...new Set([...state.provFormModels, ...state.models, ...state.recentModels])];
          dl.innerHTML = merged.map((mid) => `<option value="${esc(mid)}"></option>`).join("");
        }
        if (!silent) toast(`Loaded ${state.provFormModels.length} models`);
      }
    } catch (err: any) {
      if (seq !== provFormModelsSeq) return;
      state.provModelsError = err.message;
      if (st) st.textContent = "";
      if (!silent) toast(err.message, "err");
    } finally {
      if (seq === provFormModelsSeq) {
        state.provModelsLoading = false;
        renderProvModelMenu();
      }
    }
  }

  function scheduleProvModelFetch() {
    clearTimeout(state.provModelFetchTimer!);
    if (!canAutoFetchProvModels()) return;
    state.provModelFetchTimer = setTimeout(() => {
      fetchModelsForProviderForm(true);
    }, 500);
  }

  function openProviderModal(p: Provider | null = null) {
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
    $("prov-url").placeholder = isGladius
      ? "Optional — blank uses managed local gladius serve"
      : kind === "anthropic"
      ? "https://api.anthropic.com/v1"
      : kind === "google"
      ? "https://generativelanguage.googleapis.com/v1beta"
      : "https://api.openai.com/v1";
    $("prov-model").placeholder = isGladius
      ? "e.g. frontier"
      : kind === "anthropic"
      ? "e.g. claude-opus-5-6"
      : kind === "google"
      ? "e.g. gemini-4-neon"
      : "e.g. gpt-6.3-astra";
  }

  function editProviderInForm(p: any) {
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

  async function selectProviderById(pid: string) {
    try {
      await api(`/api/providers/${encodeURIComponent(pid)}/select`, { method: "POST" });
      state.models = [];
      state.modelsForProvider = "";
      await Promise.all([refreshStatus(), loadProviders(), loadPacks()]);
      renderProviderPopover();
      const sel = state.providers.find((x) => x.id === pid);
      toast(`Switched provider to ${(sel && sel.name) || pid}`);
      await fetchModelsForActive(true);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  async function selectModelById(modelId: string) {
    const clean = String(modelId || "").trim();
    if (!clean) return;
    try {
      await api("/api/config", { method: "PATCH", body: { model: clean } });
      await Promise.all([refreshStatus(), loadProviders()]);
      renderProviderPopover();
      toast(`Model set to ${clean}`);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  async function fetchModelsForActive(silent = false) {
    const targetPid = (state.status && state.status.provider_id) || "";
    try {
      const res = await api("/api/models");
      if (((state.status && state.status.provider_id) || "") !== targetPid) return;
      const fetched = (res.models || []).map((m: any): string => m.id).filter(Boolean);
      const recent = (res.recent || []).filter(Boolean);
      state.models = [...new Set([...fetched, ...recent])];
      state.recentModels = recent;
      state.modelsForProvider = targetPid;
      const dl = $("models-datalist");
      if (dl) dl.innerHTML = state.models.map((id) => `<option value="${esc(id)}"></option>`).join("");
      renderProviderPopover();
      if (!silent) toast(`Loaded ${state.models.length} model${state.models.length === 1 ? "" : "s"}`);
    } catch (err: any) {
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
      pList.innerHTML = state.providers
        .map((p) => {
          const ep = providerEndpointLabel(p);
          const tip = `${p.name}${p.model ? ` · ${p.model}` : ""}${ep ? ` · ${ep}` : ""}`;
          return `
            <button type="button" class="pop-provider ${p.active ? "active" : ""}" data-pid="${esc(p.id)}" title="${esc(tip)}">
              <span class="pop-radio" aria-hidden="true">${p.active ? "✓" : ""}</span>
              <span class="pop-provider-name">${esc(p.name)}</span>
            </button>`;
        })
        .join("");
      qselAll(pList, ".pop-provider").forEach((btn) => {
        btn.addEventListener("click", () => selectProviderById(btn.dataset.pid));
      });
    }

    const mBox = $("popover-models");
    const q = ($("popover-model-input").value || "").trim().toLowerCase();
    const curModel = (state.status && state.status.model) || "";
    const curProv = state.providers.find((x) => x.active);
    const pool = [...new Set([curModel, curProv && curProv.model, ...state.models, ...state.recentModels].filter(Boolean))];
    const filtered = pool.filter((id) => !q || id.toLowerCase().includes(q)).slice(0, 40);
    if (!filtered.length) {
      mBox.innerHTML = q
        ? `<button type="button" class="pop-model" data-mid="${esc($("popover-model-input").value.trim())}">Use "${esc($("popover-model-input").value.trim())}"</button>`
        : `<div class="popover-empty">Click <strong>Fetch models</strong> or type a model ID above.</div>`;
    } else {
      mBox.innerHTML = filtered
        .map(
          (id) =>
            `<button type="button" class="pop-model ${id === curModel ? "active" : ""}" data-mid="${esc(id)}"><span class="pop-model-id">${esc(id)}</span>${id === curModel ? `<span class="pop-model-check">✓</span>` : ""}</button>`
        )
        .join("");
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
      try { await loadProviders(); } catch (_: any) {}
    }
    closeAllUiSelects();
    $("popover-model-input").value = "";
    pop.hidden = false;
    $("topbar-model-pill").setAttribute("aria-expanded", "true");
    // Position under the model pill, clamped inside main-column
    const pillRect = $("topbar-model-pill").getBoundingClientRect();
    const colRect = qs(".main-column").getBoundingClientRect();
    const popW = Math.min(340, colRect.width - 16);
    const left = Math.max(8, Math.min(pillRect.left - colRect.left, colRect.width - popW - 8));
    pop.style.left = `${left}px`;
    pop.style.width = `${popW}px`;
    pop.style.bottom = `${Math.max(8, colRect.bottom - pillRect.top + 10)}px`;
    renderProviderPopover();
    const curPid = (state.status && state.status.provider_id) || "";
    if (curPid && state.modelsForProvider !== curPid) {
      fetchModelsForActive(true);
    }
  }

  async function loadProviders() {
    const res = await api("/api/providers");
    state.providers = res.providers || [];
    syncGladiusAvailability();
    const list = $("providers-list");
    list.innerHTML = !state.providers.length
      ? `<p class="muted-text">No providers configured yet. Click <strong>+ Add Provider</strong> above.</p>`
      : state.providers
          .map((p) => {
            const ep = providerEndpointLabel(p);
            const keyTag = p.has_key ? "key set" : p.kind === "gladius" ? "local" : "no key";
            return `
              <div class="provider-item selectable ${p.active ? "active" : ""}" data-id="${esc(p.id)}" role="button" tabindex="0">
                <span class="pop-radio" aria-hidden="true">${p.active ? "✓" : ""}</span>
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
          })
          .join("");

    qselAll(list, ".provider-item").forEach((card) => {
      const pid = card.dataset.id;
      const activate = () => {
        if (!card.classList.contains("active")) selectProviderById(pid);
      };
      card.addEventListener("click", (ev: any) => {
        if (tgt(ev).closest(".provider-acts")) return;
        activate();
      });
      card.addEventListener("keydown", (ev: any) => {
        if (ev.key === "Enter" || ev.key === " ") {
          ev.preventDefault();
          activate();
        }
      });
    });
    qselAll(list, ".prov-edit").forEach((b) => {
      b.addEventListener("click", (ev: any) => {
        ev.stopPropagation();
        editProviderInForm(state.providers.find((x) => x.id === b.dataset.id));
      });
    });
    qselAll(list, ".prov-del").forEach((b) => {
      b.addEventListener("click", async (ev: any) => {
        ev.stopPropagation();
        if (!(await uiConfirm(`Delete provider '${b.dataset.id}'?`, { danger: true, okLabel: "Delete" }))) return;
        try {
          await api(`/api/providers/${encodeURIComponent(b.dataset.id)}`, { method: "DELETE" });
          await Promise.all([refreshStatus(), loadProviders(), loadPacks()]);
          toast("Provider deleted");
        } catch (e: any) {
          toast(e.message, "err");
        }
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
        $("cfg-context-window").value =
          state.status.context_window && !state.status.context_window_auto
            ? String(state.status.context_window)
            : "";
      }
      if ($("cfg-context-hint")) {
        const eff = state.status.effective_context_window || 128000;
        const trig = Math.floor((eff * 85) / 100);
        $("cfg-context-hint").textContent = state.status.context_window_auto
          ? `Auto-detected: ${eff.toLocaleString()} tokens for ${state.status.model || "active model"} (auto-compacts at ~${trig.toLocaleString()} / 85%)`
          : `Manual override: ${eff.toLocaleString()} tokens (auto-compacts at ~${trig.toLocaleString()} / 85%). Clear to restore Auto.`;
      }
      if ($("cfg-user-agent")) {
        $("cfg-user-agent").value = state.status.user_agent || "";
      }
      $("cfg-show-reasoning").checked = !!state.status.show_reasoning;
      $("cfg-memo-protocol").checked = !!state.status.memo_protocol;
      $("cfg-auto-title").checked = !!state.status.auto_title;
    }
    if (state.provSnapshot === null) {
      state.provSnapshot = captureProviderFormState();
    }
    state.routingSnapshot = captureRoutingFormState();
    syncProvidersUnsavedUI();
    // Auto-fetch models for the active provider when entering Providers view if key is set!
    const activeProv = state.providers.find((x) => x.active);
    if (activeProv && (activeProv.has_key || activeProv.kind === "gladius") && state.modelsForProvider !== activeProv.id) {
      fetchModelsForActive(true);
    }
  }

