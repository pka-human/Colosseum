  // ---------- Chat Rendering (Terminal-Grade Status Blocks & Thoughts) ----------

  function countLines(s: any) {
    if (!s) return 0;
    const t = String(s).replace(/\n+$/, "");
    return t ? t.split("\n").length : 0;
  }

  function fmtChars(n: number) {
    return n >= 1000 ? `${(n / 1000).toFixed(n >= 10000 ? 0 : 1)}k` : String(n);
  }

  function fmtDuration(ms: number) {
    if (!ms || ms < 1) return "";
    if (ms < 1000) return `${Math.round(ms)}ms`;
    const s = ms / 1000;
    if (s < 10) return `${s.toFixed(1)}s`;
    if (s < 60) return `${Math.round(s)}s`;
    return `${Math.floor(s / 60)}m ${Math.round(s % 60)}s`;
  }

  function shortPath(p: any, maxLen = 40) {
    if (!p) return "";
    const norm = String(p).replace(/\\/g, "/").replace(/\/+$/, "");
    if (norm.length <= maxLen) return norm;
    const parts = norm.split("/").filter(Boolean);
    return parts.length >= 2 ? parts.slice(-2).join("/") : norm.slice(-maxLen);
  }

  function lastNonEmptyLine(text: any) {
    const lines = String(text || "").split("\n").map((l) => l.trim()).filter(Boolean);
    return lines.length ? lines[lines.length - 1] : "";
  }

  function isProtocolErrorBody(body: any) {
    if (!body) return false;
    return /^(parse|cut|truncated|trailing):/.test(body);
  }

  function extractTokenAfter(s: string, prefix: string) {
    if (!s || !s.startsWith(prefix)) return "";
    let rest = s.slice(prefix.length).trimStart();
    if (!rest) return "";
    rest = rest.split(/\r?\n/)[0];
    const cut = rest.search(/(?::(?:\s|$)|\slines=|\s\()/);
    const tok = (cut >= 0 ? rest.slice(0, cut) : rest).trim();
    return tok ? shortPath(tok, 38) : "";
  }

  // Exact port of tui/chat.c derive_single_label()
  function deriveSingleLabel(ev: ChatEvent) {
    const b = ev.body || "";
    if (ev.kind === "err") {
      if (b.startsWith("parse:")) return "Protocol parse error";
      if (b.startsWith("cut:")) return "Cut error (forged §)";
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
    if (b.startsWith("wait:") || b.startsWith("wait ") || b.startsWith("§from ")) {
      const idx = b.startsWith("§from ") ? 0 : b.indexOf("§from ");
      if (idx >= 0) {
        const fr = b.slice(idx + 6);
        const name = (fr.match(/^(\S+)/) || [])[1];
        const verdict = (fr.match(/verdict=(\S+)/) || [])[1];
        const status = (fr.match(/status=(\S+)/) || [])[1];
        const turns = (fr.match(/turns=(\S+)/) || [])[1];
        if (name) {
          const badge = verdict || (status && status !== "done" ? status : "");
          if (badge && turns) return `Subagent ${name} finished (${badge} · ${turns} turns)`;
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

  // Exact port of tui/chat.c derive_activity_label()
  function deriveActivityLabel(evs: ChatEvent[]) {
    let nAll = 0, nReads = 0, nWrites = 0, nBash = 0, nLook = 0, nSub = 0, nWait = 0, nErr = 0;
    let onlyEv: ChatEvent | null = null, waitEv: ChatEvent | null = null;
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
      else if (/^(wait:|wait |§from )/.test(b)) { nWait++; waitEv = e; }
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
    const parts: string[] = [];
    if (nWait) parts.push("wait");
    if (nSub) parts.push("subagent");
    if (nReads) parts.push("read");
    if (nWrites) parts.push("edit");
    if (nBash) parts.push("shell");
    if (nLook) parts.push("inspect");
    const label = parts.length
      ? parts.join(" & ").replace(/^./, (c) => c.toUpperCase())
      : "Tool actions";
    return { label, hasError };
  }

  // Exact port of src/session.c activity_summary(..., true)
  function activitySummary(evs: ChatEvent[]) {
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
    const out: string[] = [];
    if (edits) out.push(`${edits} edit${edits === 1 ? "" : "s"}`);
    if (tools) out.push(`${tools} tool${tools === 1 ? "" : "s"}`);
    if (errors) out.push(`${errors} error${errors === 1 ? "" : "s"}`);
    return out.join(", ");
  }

  // Groups raw session events into messages + terminal status blocks, nesting thoughts under statuses.
  function projectChat(events: ChatEvent[]) {
    const entries: any[] = [];
    let group: any = null;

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

      // Preserve exact chronological order inside each turn so &say is never reordered or wrapped,
      // and thoughts before &say stay before &say instead of teleporting beneath it.
      const pendingThoughts: ChatEvent[] = [];
      let carriedStatus: ChatEvent | null = null;
      let timedTurn = 0;
      const attachPendingThoughtsToGroup = (g: any, turn: any) => {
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
        if (e.kind === "memo" || e.kind === "reasoning") {
          const allowReasoning = !state.status || state.status.show_reasoning !== false;
          if (allowReasoning && e.body && e.body.trim()) {
            if (hasWorkInTurn && !hasSayInTurn) {
              pendingThoughts.push(e);
            } else {
              entries.push({ type: "message", event: e });
              group = null;
            }
          }
          continue;
        }
        if (
          e.kind === "say" ||
          e.kind === "user" ||
          e.kind === "partial" ||
          e.kind === "compact" ||
          e.kind === "ask"
        ) {
          // If this turn emitted an explicit &status BEFORE &say with zero actions yet,
          // defer it onto the turn's actual action group after &say instead of leaving an
          // orphan empty status line floating above &say (matches TUI order).
          if (
            e.kind === "say" &&
            group &&
            group.explicitStatus &&
            group.actionCount === 0 &&
            group.turns.length === 0 &&
            entries[entries.length - 1] === group
          ) {
            const hasMoreActions = events
              .slice(i + 1, end)
              .some((x) => x.kind === "out" || x.kind === "err" || x.kind === "command");
            if (hasMoreActions) {
              carriedStatus = group.events.find((x: any) => x.kind === "status") || null;
              entries.pop();
            }
          }
          flushPendingThoughtsAsMessages();
          entries.push({ type: "message", event: e });
          group = null;
          continue;
        }
        const isStatus = e.kind === "status";
        const isInlineCmd = e.kind === "command" || e.kind === "aborted";
        if (!isStatus && !isInlineCmd && e.kind !== "out" && e.kind !== "err") continue;

        const protoErr = e.kind === "err" && isProtocolErrorBody(e.body);
        if (!group || protoErr || (isStatus && group.status !== e.body)) {
          const useCarried = !isStatus && carriedStatus;
          group = {
            type: "status",
            key: `sb-${e.turn}-${useCarried ? carriedStatus!.id : e.id}`,
            status: isStatus ? e.body : (useCarried ? carriedStatus!.body : ""),
            explicitStatus: isStatus || !!useCarried,
            events: useCarried ? [carriedStatus] : [],
            inlineDetails: null as Map<number, any[]> | null,
            thoughts: [],
            turnThoughts: new Map(),
            allTurns: [],
            turns: [],
            elapsedMs: useCarried ? (carriedStatus!.elapsed_ms || 0) : 0,
            actionCount: 0,
            errorCount: 0,
            hasError: false,
          };
          if (useCarried) carriedStatus = null;
          entries.push(group);
        }
        attachPendingThoughtsToGroup(group, e.turn);
        if (isInlineCmd) {
          if (!group.inlineDetails) group.inlineDetails = new Map();
          const list = group.inlineDetails.get(e.turn) || [];
          list.push(e);
          group.inlineDetails.set(e.turn, list);
          if (!group.turns.includes(e.turn)) group.turns.push(e.turn);
          if (!group.allTurns.includes(e.turn)) group.allTurns.push(e.turn);
          continue;
        }
        group.events.push(e);
        if (group.inlineDetails && (e.kind === "out" || e.kind === "err")) {
          const list = group.inlineDetails.get(e.turn) || [];
          list.push(e);
          group.inlineDetails.set(e.turn, list);
        }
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
        entry.hasError = entry.events.some((ev: any) => ev.kind === "err");
      }
      entry.counts = activitySummary(entry.events);
    }
    return entries;
  }

