// ---------------------------------------------------------------------------
  // Slash commands, /btw side-channel chat, and capability-aware UI
  // ---------------------------------------------------------------------------

  interface SlashCommand {
    name: string;
    hint: string;
    arg?: boolean;
  }

  const SLASH_COMMANDS: SlashCommand[] = [
    { name: "/btw", hint: "Ask a side-channel question without interrupting the agent", arg: true },
    { name: "/new", hint: "Start a new draft session" },
    { name: "/clear", hint: "Start a new draft session" },
    { name: "/compact", hint: "Compact context (fast = mechanical, new = separate summary)", arg: true },
    { name: "/stats", hint: "Open the compact stats panel" },
    { name: "/status", hint: "Quick provider / model / context status" },
    { name: "/diff", hint: "Open the workspace diff file list" },
    { name: "/todo", hint: "Open the todo checklist" },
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
    { name: "/packs", hint: "Open Studio" },
    { name: "/theme", hint: "Open Themes" },
    { name: "/mods", hint: "Open Web Mods manager" },
    { name: "/cd", hint: "Change workspace directory", arg: true },
    { name: "/dir", hint: "Change workspace directory", arg: true },
    { name: "/agent", hint: "Switch active agent (or open Agents tab)", arg: true },
    { name: "/reasoning", hint: "Toggle reasoning & &memo display in UI", arg: true },
    { name: "/memo", hint: "Enable or disable protocol &memo checkpoint", arg: true },
    { name: "/stop", hint: "Stop the active turn" },
    { name: "/reset", hint: "Reset all sessions (requires confirm)", arg: true },
    { name: "/gladius", hint: "Open Gladius provider controls (only when installed)" },
    { name: "/help", hint: "Show slash command help" },
  ];

  function syncGladiusAvailability() {
    const available = !!(state.status && state.status.gladius_available);
    const hasGladiusProvider = (state.providers || []).some((p: any) => p && p.kind === "gladius");
    const show = available || hasGladiusProvider;
    const preset = qsa('[data-preset="gladius"]');
    preset.forEach((el: any) => {
      el.hidden = !show;
      el.style.display = show ? "" : "none";
    });
    const opt = qsa('#prov-kind option[value="gladius"]');
    opt.forEach((el: any) => {
      el.hidden = !show;
      el.disabled = !show;
      el.style.display = show ? "" : "none";
    });
  }

  function openInspectorTab(name: string) {
    const insp = $("inspector");
    if (insp) {
      insp.classList.remove("collapsed");
      if (window.innerWidth <= 1120) insp.classList.add("open");
    }
    const tab = qsa(".insp-tab").find((t: any) => t.dataset.tab === name);
    if (tab) tab.click();
  }

  function showSlashHelp() {
    const all =
      typeof coloAllSlashCommands === "function" ? coloAllSlashCommands() : SLASH_COMMANDS;
    uiDialogOpen({
      title: "Slash commands",
      message: all.map((c: any) => `${c.name}${c.arg ? " …" : ""} — ${c.hint}`).join("\n"),
      okLabel: "Close",
    });
  }

  async function setConfig(fields: Record<string, any>, okMsg: string) {
    try {
      await api("/api/config", { method: "PATCH", body: fields });
      await refreshStatus();
      if ("show_reasoning" in fields) {
        renderChat();
        renderLiveRegion();
      }
      toast(okMsg);
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  async function compactContext(mode = "manual") {
    if (!state.activeSession) {
      toast("Open a session before compacting", "err");
      return;
    }
    const sid = state.activeSession.id;
    try {
      toast(mode === "mechanical" ? "Compacting programmatically…" : "Compacting context…");
      const res = await api(`/api/sessions/${sid}/compact`, {
        method: "POST",
        body: { mode },
      });
      await refreshStatus();
      if (state.activeSession && state.activeSession.id === sid) {
        await loadSession(sid);
      }
      toast(res.summary || "Context compacted");
    } catch (e: any) {
      toast(e.message, "err");
    }
  }

  async function runSlashCommand(raw: string) {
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
          /^(fast|mechanical|programmatic)$/i.test(arg)
            ? "mechanical"
            : /^new$/i.test(arg)
            ? "separate"
            : "manual"
        );
        return;
      case "/stats":
        openInspectorTab("stats");
        return;
      case "/status":
        try {
          await refreshStatus();
        } catch (e: any) {
          toast(e.message, "err");
        }
        openInspectorTab("stats");
        return;
      case "/diff":
        openInspectorTab("diff");
        refreshDiff();
        return;
      case "/todo":
        openInspectorTab("todo");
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
            if (state.activeSession && state.activeSession.id === sid) {
              state.activeSession.title = arg;
              $("topbar-title").textContent = arg;
            }
            toast("Session renamed");
          } catch (e: any) {
            toast(e.message, "err");
          }
        } else {
          const next = await uiPrompt("Rename Session", (state.activeSession && state.activeSession.title) || "", {
            okLabel: "Rename",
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
        const allowed = new Set([
          "off", "none", "minimal", "low", "medium", "high", "xhigh", "max",
          ...((state.status && Array.isArray(state.status.effort_levels))
            ? state.status.effort_levels.map((v: any) => String(v).toLowerCase())
            : []),
        ]);
        if (lvl && allowed.has(lvl)) {
          const norm = lvl === "none" ? "off" : lvl;
          await setConfig({ effort: norm }, `Reasoning effort set to ${norm}`);
        } else {
          const shown =
            state.status && Array.isArray(state.status.effort_levels) && state.status.effort_levels.length
              ? state.status.effort_levels.join(" | ")
              : "off | minimal | low | medium | high | xhigh | max";
          toast(`Usage: /effort ${shown}`, "err");
        }
        return;
      }
      case "/context":
        if (!arg) {
          try {
            await refreshStatus();
            const st = state.status || {};
            toast(
              `Context window: ${(st.effective_context_window || 0).toLocaleString()} tokens (${st.context_window_auto ? "auto" : "manual"})`
            );
          } catch (e: any) {
            toast(e.message, "err");
          }
        } else if (/^auto$/i.test(arg) || arg === "0") {
          await setConfig({ context_window: 0 }, "Context window set to Auto");
        } else {
          const n = Number(arg);
          if (!Number.isFinite(n) || n < 4096 || n > 20000000) {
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
      case "/mods":
        switchViewNow("mods");
        return;
      case "/cd":
      case "/dir":
        if (!arg) {
          openWorkspaceModal();
        } else {
          await applyWorkspaceSwitch(arg);
        }
        return;
      case "/agent":
        if (!arg) {
          switchViewNow("packs");
          setStudioTab("agents");
        } else {
          await switchActiveAgent(arg);
        }
        return;
      case "/reasoning": {
        const next = arg ? /^(on|show|true)$/i.test(arg) : !(state.status && state.status.show_reasoning);
        await setConfig({ show_reasoning: next }, next ? "Reasoning shown" : "Reasoning hidden");
        return;
      }
      case "/memo": {
        const next = arg
          ? /^(on|true|enable)$/i.test(arg)
          : !(state.status && state.status.memo_protocol);
        await setConfig(
          { memo_protocol: next },
          `Protocol &memo ${next ? "enabled" : "disabled"}`
        );
        return;
      }
      case "/stop":
      case "/cancel":
        if (sid) {
          try {
            await api(`/api/sessions/${sid}/cancel`, { method: "POST" });
            toast("Cancellation requested");
          } catch (e: any) {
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
        if (typeof coloRunModSlashCommand === "function" && (await coloRunModSlashCommand(name, arg, text))) {
          return;
        }
        toast(`Unknown slash command: ${name}. Type / for the command palette.`, "err");
    }
  }

  function slashMatchesFor(input: string): SlashCommand[] {
    const s = String(input || "");
    if (!s.startsWith("/") || /\s/.test(s)) return [];
    const all =
      typeof coloAllSlashCommands === "function" ? coloAllSlashCommands() : SLASH_COMMANDS;
    return all.filter((c: any) => {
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
    menu.innerHTML = matches
      .map(
        (c, i) => `
          <button type="button" class="slash-item ${i === state.slashIndex ? "active" : ""}" data-slash="${esc(c.name)}">
            <span class="slash-name">${esc(c.name)}</span>
            <span class="slash-hint">${esc(c.hint)}</span>
          </button>`
      )
      .join("");
    menu.hidden = false;
    qsa(".slash-item", menu).forEach((b: any) => {
      b.addEventListener("mousedown", (e: any) => {
        e.preventDefault();
        acceptSlashCommand(b.dataset.slash);
      });
    });
  }

  function acceptSlashCommand(name: string) {
    const all =
      typeof coloAllSlashCommands === "function" ? coloAllSlashCommands() : SLASH_COMMANDS;
    const cmd = all.find((c) => c.name === name);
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

  function handleSlashMenuKey(e: any): boolean {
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
      const chosenName = state.slashMatches[state.slashIndex];
      const all =
        typeof coloAllSlashCommands === "function" ? coloAllSlashCommands() : SLASH_COMMANDS;
      const chosen = all.find((c) => c.name === chosenName);
      const ta = $("composer-input");
      if (
        e.key === "Enter" &&
        chosen &&
        !chosen.arg &&
        ta &&
        ta.value.trim().toLowerCase() === chosen.name
      ) {
        hideSlashMenu();
        return false;
      }
      e.preventDefault();
      e.stopImmediatePropagation();
      acceptSlashCommand(chosenName);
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
    document.addEventListener("click", (e: any) => {
      const menu = $("slash-menu");
      if (menu && !menu.hidden && !menu.contains(tgt(e)) && tgt(e) !== $("composer-input")) {
        hideSlashMenu();
      }
    });
  }

  // ---------------------------------------------------------------------------
  // /btw modal
  // ---------------------------------------------------------------------------

  function wireBtwStick(box: HTMLElement) {
    if (box.dataset.stickWired) return;
    box.dataset.stickWired = "1";
    box.dataset.stick = "1";
    box.addEventListener("scroll", () => {
      const gap = box.scrollHeight - box.scrollTop - box.clientHeight;
      box.dataset.stick = gap <= 24 ? "1" : "0";
    });
  }

  function btwIsSticky(box: HTMLElement | null) {
    if (!box) return false;
    wireBtwStick(box);
    const gap = box.scrollHeight - box.scrollTop - box.clientHeight;
    return box.dataset.stick !== "0" && gap <= 24;
  }

  function btwScrollBottom(force = false) {
    const box = $("btw-messages");
    if (!box) return;
    wireBtwStick(box);
    if (force) box.dataset.stick = "1";
    if (box.dataset.stick !== "0") box.scrollTop = box.scrollHeight;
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
    qsa("[data-btw-q]", $("btw-messages")).forEach((b: any) => {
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
    box.innerHTML = state.btwHistory
      .map(
        (m) => `<div class="btw-msg ${m.role === "assistant" ? "assistant" : "user"}">
          <div class="btw-role">${m.role === "assistant" ? "BTW" : "You"}</div>
          <div class="btw-text">${esc(m.content)}</div>
        </div>`
      )
      .join("");
    btwScrollBottom(true);
  }

  function appendBtwBubble(role: string, text: string) {
    const box = $("btw-messages");
    if (!box) return null;
    const wasSticky = role === "user" || btwIsSticky(box);
    const empty = $("btw-empty");
    if (empty) empty.remove();
    const el = document.createElement("div");
    el.className = `btw-msg ${role === "assistant" ? "assistant" : "user"}`;
    el.innerHTML = `<div class="btw-role">${role === "assistant" ? "BTW" : "You"}</div><div class="btw-text"></div>`;
    qsel(el, ".btw-text").textContent = text;
    box.appendChild(el);
    if (wasSticky) btwScrollBottom(role === "user");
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
      } catch (_: any) {}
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

  async function askBtw(question: string) {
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
        signal: ctrl.signal,
      });
      if (!res.ok) {
        let msg = `HTTP ${res.status}`;
        try {
          const data = await res.json();
          msg = data.error || msg;
        } catch (_: any) {}
        throw new Error(msg);
      }
      if (!res.body) throw new Error("Streaming is not supported by this browser");
      const reader = res.body.getReader();
      const decoder = new TextDecoder();
      let buffer = "";
      const handleBlock = (block: string) => {
        let event = "message";
        const dataLines: string[] = [];
        for (const line of block.split("\n")) {
          if (line.startsWith("event:")) event = line.slice(6).trim();
          else if (line.startsWith("data:")) dataLines.push(line.slice(5).trimStart());
        }
        if (!dataLines.length) return;
        let data: any = {};
        try {
          data = JSON.parse(dataLines.join("\n"));
        } catch (_: any) {
          return;
        }
        if (event === "btw_delta") {
          const wasSticky = btwIsSticky($("btw-messages"));
          answer += data.text || "";
          if (target) target.textContent = answer;
          if (wasSticky) btwScrollBottom(false);
        } else if (event === "btw_done") {
          const wasSticky = btwIsSticky($("btw-messages"));
          answer = data.text || answer;
          if (target) target.textContent = answer;
          if (wasSticky) btwScrollBottom(false);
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
      for (;;) {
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
      if (failed) state.btwHistory.pop(); // remove the failed user question from local history
    } catch (e: any) {
      if (state.btwAbort === ctrl && e.name !== "AbortError") {
        if (target) target.textContent = `Error: ${e.message}`;
        toast(e.message, "err");
        state.btwHistory.pop();
      }
    } finally {
      if (state.btwAbort === ctrl) {
        state.btwBusy = false;
        state.btwAbort = null;
        if ($("btw-send")) $("btw-send").disabled = false;
        if (state.btwOpen) $("btw-input").focus();
      }
    }
  }

  function initBtwModal() {
    if (!$("btw-modal")) return;
    $("btw-close").addEventListener("click", closeBtw);
    $("btw-modal").addEventListener("click", (e: any) => {
      if (tgt(e) === $("btw-modal")) closeBtw();
    });
    $("btw-form").addEventListener("submit", (e: any) => {
      e.preventDefault();
      const inp = $("btw-input");
      const q = (inp.value || "").trim();
      if (!q) return;
      inp.value = "";
      askBtw(q);
    });
    $("btw-input").addEventListener("keydown", (e: any) => {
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
