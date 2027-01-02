  // ---------- Event Wiring ----------

  function setComposerFullscreen(on: boolean) {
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
      ta.title = state.composerFullscreen
        ? "Enter adds a newline — use Send to submit (Esc to exit)"
        : "Enter to send, Shift+Enter for newline";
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
    const navList = qs(".nav-list");
    if (navList) {
      navList.addEventListener("click", (e: Event) => {
        const b = tgt(e).closest(".nav-item");
        if (b && b.dataset && b.dataset.view) switchView(b.dataset.view);
      });
    }

    $("btn-sidebar-toggle").addEventListener("click", () =>
      setSidebarOpen(!$("sidebar").classList.contains("open"))
    );
    $("btn-sidebar-collapse").addEventListener("click", () => {
      state.sidebarCollapsed = !state.sidebarCollapsed;
      localStorage.setItem("colo.sidebarCollapsed", state.sidebarCollapsed ? "1" : "0");
      applySidebarCollapsed();
    });
    applySidebarCollapsed();

    // Update modal & version badge interactions
    $("brand-ver").addEventListener("click", async () => {
      if (state.updateInfo && state.updateInfo.state === "available") {
        renderUpdateUI(state.updateInfo, true);
      } else {
        $("update-modal").hidden = false;
        try {
          await api("/api/update/check", { method: "POST" });
          await loadUpdateStatus(true);
        } catch (e: any) {
          toast(e.message, "err");
        }
      }
    });
    const dismissUpdateModal = async () => {
      if (state.updateInfo && ["downloading", "verifying", "installing", "restarting"].includes(state.updateInfo.state!)) {
        return;
      }
      $("update-modal").hidden = true;
      if (state.updateInfo && state.updateInfo.state === "available") {
        try {
          await api("/api/update/dismiss", { method: "POST" });
          state.updateInfo.dismissed = true;
        } catch (_: any) {}
      }
    };
    $("update-modal-close").addEventListener("click", dismissUpdateModal);
    $("btn-update-later").addEventListener("click", dismissUpdateModal);
    $("btn-update-check").addEventListener("click", async () => {
      try {
        await api("/api/update/check", { method: "POST" });
        await loadUpdateStatus(true);
      } catch (e: any) {
        toast(e.message, "err");
      }
    });
    $("btn-update-apply").addEventListener("click", async () => {
      try {
        $("btn-update-apply").disabled = true;
        await api("/api/update/apply", { method: "POST" });
        await loadUpdateStatus(true);
      } catch (e: any) {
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
    $("topbar-model-pill").addEventListener("click", (e: any) => {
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
    $("popover-model-input").addEventListener("keydown", async (e: any) => {
      if (e.key === "Enter") {
        e.preventDefault();
        const val = tgt(e).value.trim();
        if (val) {
          await selectModelById(val);
          closeProviderPopover();
        }
      }
    });
    document.addEventListener("click", (e: any) => {
      const pop = $("provider-popover");
      if (pop && !pop.hidden && !pop.contains(tgt(e)) && !$("topbar-model-pill").contains(tgt(e))) {
        closeProviderPopover();
      }
    });
    qsa("#studio-tabs .seg-btn").forEach((b: any) => {
      b.addEventListener("click", () => setStudioTab(b.dataset.tab));
    });
    for (const id of ["chat-messages", "live-region"]) {
      const root = $(id);
      if (!root) continue;
      root.addEventListener("click", async (ev: any) => {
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
        } catch (e: any) {
          toast(e.message, "err");
        }
      });
    }

    $("btn-new-session").addEventListener("click", () => {
      confirmLeaveProviders(() => {
        // Like metcode's startNewChat: never spawn another empty session.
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
        // No session is created yet: the draft becomes a real session on first send.
        startDraftSession();
      });
    });

    // Workspace directory switcher
    $("workspace-pill").addEventListener("click", openWorkspaceModal);
    $("ws-modal-close").addEventListener("click", () => ($("workspace-modal").hidden = true));
    $("ws-modal-cancel").addEventListener("click", () => ($("workspace-modal").hidden = true));
    $("workspace-modal").addEventListener("click", (e: any) => {
      if (tgt(e) === $("workspace-modal")) $("workspace-modal").hidden = true;
    });
    $("ws-path-form").addEventListener("submit", (e: any) => {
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

    $("topbar-effort").addEventListener("change", async (e: any) => {
      try {
        await api("/api/config", { method: "PATCH", body: { effort: tgt(e).value } });
        toast(`Reasoning effort set to ${tgt(e).value}`);
      } catch (err: any) {
        toast(err.message, "err");
      }
    });

    $("btn-compact").addEventListener("click", async () => {
      if (!state.activeSession) return;
      const sid = state.activeSession.id;
      const btn = $("btn-compact");
      if (btn.disabled) return;
      btn.disabled = true;
      const oldTxt = btn.textContent;
      btn.textContent = "Compacting…";
      try {
        toast("Compacting context…");
        const res = await api(`/api/sessions/${sid}/compact`, { method: "POST" });
        await refreshStatus();
        if (state.activeSession && state.activeSession.id === sid) {
          await loadSession(sid);
        }
        toast(res.summary || "Context compacted");
      } catch (e: any) {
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

    // Inspector tabs (delegated so mod-registered tabs work seamlessly)
    const inspTabs = qs(".inspector-tabs");
    if (inspTabs) {
      inspTabs.addEventListener("click", (e: Event) => {
        const t = tgt(e).closest(".insp-tab");
        if (!t || !t.dataset || !t.dataset.tab) return;
        qsa(".insp-tab").forEach((x: any) => x.classList.toggle("active", x === t));
        qsa(".insp-pane").forEach((p) => p.classList.toggle("active", p.id === `insp-${t.dataset.tab}`));
        if (t.dataset.tab === "diff") refreshDiff();
        if (typeof coloNotifyInspectorTab === "function") coloNotifyInspectorTab(t.dataset.tab);
      });
    }
    if ($("btn-subagent-back")) {
      $("btn-subagent-back").addEventListener("click", () => closeSubagentChat());
    }
    if ($("btn-subagent-ro-back")) {
      $("btn-subagent-ro-back").addEventListener("click", () => closeSubagentChat());
    }
    if ($("btn-subagent-ro-stop")) {
      $("btn-subagent-ro-stop").addEventListener("click", () => {
        if (state.viewingSubagent) stopSubagentByName(state.viewingSubagent.name);
      });
    }
    if ($("insp-agents")) {
      $("insp-agents").addEventListener("click", (ev: any) => {
        const openBtn = tgt(ev).closest("[data-sub-open]");
        if (openBtn) {
          openSubagentChat(openBtn.dataset.subOpen, Number(openBtn.dataset.subRound || 0));
          return;
        }
        const stopBtn = tgt(ev).closest("[data-sub-stop]");
        if (stopBtn) {
          stopSubagentByName(stopBtn.dataset.subStop);
          return;
        }
        const tog = tgt(ev).closest("[data-sub-toggle]");
        if (tog) {
          const k = tog.dataset.subToggle;
          if (state.openKeys.has(k)) state.openKeys.delete(k);
          else addOpenKey(k);
          renderInspector();
          renderLiveRegion();
        }
      });
    }
    $("btn-refresh-diff").addEventListener("click", refreshDiff);
    if ($("diff-content")) {
      $("diff-content").addEventListener("click", (ev: any) => {
        const row = tgt(ev).closest("[data-diff-file]");
        if (row) openDiffModal(Number(row.dataset.diffFile));
      });
    }
    if ($("diff-modal-close")) $("diff-modal-close").addEventListener("click", () => ($("diff-modal").hidden = true));
    if ($("diff-modal")) {
      $("diff-modal").addEventListener("click", (e: any) => {
        if (tgt(e) === $("diff-modal")) $("diff-modal").hidden = true;
      });
    }
    if ($("diff-modal-content")) {
      $("diff-modal-content").addEventListener("click", (e: any) => {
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
        const img = $("lightbox-img") as HTMLImageElement | null;
        if (img) {
          img.classList.remove("zoomed");
          img.src = "";
        }
      };
      if ($("lightbox-close")) $("lightbox-close").addEventListener("click", closeLightbox);
      $("image-lightbox-modal").addEventListener("click", (e: any) => {
        if (tgt(e) === $("image-lightbox-modal")) closeLightbox();
      });
      if ($("lightbox-img")) {
        $("lightbox-img").addEventListener("click", () => {
          $("lightbox-img").classList.toggle("zoomed");
        });
      }
      document.addEventListener("keydown", (e: KeyboardEvent) => {
        if (e.key === "Escape" && !$("image-lightbox-modal").hidden) {
          e.preventDefault();
          closeLightbox();
        }
      });
    }

    // Starter prompts
    qsa(".starter-card").forEach((c) => {
      c.addEventListener("click", () => {
        const inp = $("composer-input");
        inp.value = c.dataset.prompt;
        inp.dispatchEvent(new Event("input"));
        $("composer-form").requestSubmit();
      });
    });

    // Composer auto-resize & Enter submit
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
    document.addEventListener("keydown", (e: any) => {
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
    ta.addEventListener("keydown", (e: any) => {
      if (handleMentionMenuKey(e)) return;
      if (handleSlashMenuKey(e)) return;
      // Enter submits only in the compact composer; fullscreen is for writing
      // long prompts, so Enter inserts a newline and Send submits explicitly.
      if (e.key === "Enter" && !e.shiftKey && !state.composerFullscreen) {
        e.preventDefault();
        $("composer-form").requestSubmit();
      }
    });

    $("composer-form").addEventListener("submit", async (e: any) => {
      e.preventDefault();
      if (state.viewingSubagent || state.submittingMessage) return;
      if ($("btn-send").dataset.mode === "stop") return;
      clearChatError();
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
      state.submittingMessage = true;
      try {
        // Display keeps the raw @file tags; the model gets normalized paths + attachment block.
        const text = composeComposerMessage(rawText);
        const displayText = rawText || "Attached images";
        if (state.draftSession) {
          try {
            const s = await api("/api/sessions", { method: "POST" });
            state.justAddedSessionId = s.id;
            await loadSession(s.id);
          } catch (err: any) {
            toast(err.message, "err");
            return;
          }
        }
        if (!state.activeSession) return;
        const sid = state.activeSession.id;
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
          const res = await api(`/api/sessions/${sid}/message`, {
            method: "POST",
            body: { text: displayText, model_text: text },
          });
          if (res.queued) {
            const ql = res.queue_len || 1;
            if (state.activeSession && state.activeSession.id === sid) {
              updateQueueUI(ql, res.queued_text || displayText);
            }
            toast(ql > 1 ? `Added to queued message (${ql} grouped)` : "Queued message to steer active turn");
          } else if (state.activeSession && state.activeSession.id === sid) {
            await loadSession(sid, { forceScroll: true });
          }
        } catch (err: any) {
          if (!wasBusyBefore) updateBusyUI(false);
          ta.value = rawText;
          restoreComposerAttachments(pendingAttachments);
          syncComposerHeight();
          syncSendState();
          toast(err.message, "err");
        }
      } finally {
        state.submittingMessage = false;
      }
    });

    if ($("btn-chat-error-dismiss")) {
      $("btn-chat-error-dismiss").addEventListener("click", () => clearChatError());
    }
    if ($("btn-redo")) $("btn-redo").addEventListener("click", () => redoSessionTurn());
    $("btn-send").addEventListener("click", async (e: any) => {
      const btn = $("btn-send");
      if (btn.dataset.mode !== "stop") return;
      e.preventDefault();
      if (!state.activeSession) return;
      try {
        await api(`/api/sessions/${state.activeSession.id}/cancel`, { method: "POST" });
        toast("Cancellation requested");
      } catch (err: any) {
        toast(err.message, "err");
      }
    });

    // Studio controls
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
      try {
        await api("/api/packs/reload", { method: "POST" });
        await Promise.all([loadProfile(), loadPacks()]);
        if (!$("prompt-preview-card").hidden) await loadPromptPreview();
        toast("Reloaded packs, agents & skills from disk");
      } catch (err: any) {
        toast(err.message, "err");
      }
    });

    // Direct upload + drag-and-drop for Agents & Packs separately
    const wireInlineDropzone = (zoneId: string, inputId: string, btnId: string, kind: string) => {
      const zone = $(zoneId);
      const inp = $(inputId);
      const btn = $(btnId);
      if (btn && inp) btn.addEventListener("click", () => inp.click());
      if (zone && inp) {
        zone.addEventListener("click", () => inp.click());
        zone.addEventListener("dragover", (e: any) => {
          e.preventDefault();
          zone.classList.add("dragover");
        });
        zone.addEventListener("dragleave", () => zone.classList.remove("dragover"));
        zone.addEventListener("drop", (e: any) => {
          e.preventDefault();
          zone.classList.remove("dragover");
          uploadAddonFiles(e.dataTransfer && e.dataTransfer.files, kind);
        });
      }
      if (inp) {
        inp.addEventListener("change", (e: any) => {
          uploadAddonFiles(tgt(e).files, kind);
          tgt(e).value = "";
        });
      }
    };
    wireInlineDropzone("agent-drop-zone", "agent-file-input", "btn-upload-agent", "agent");
    wireInlineDropzone("pack-page-drop-zone", "pack-page-file-input", "btn-upload-pack", "pack");

    // Global Skills dropzone, file upload & Markdown modal
    const skZone = $("skill-drop-zone");
    const skInp = $("skill-file-input");
    const skUpBtn = $("btn-upload-skill");
    if (skUpBtn && skInp) skUpBtn.addEventListener("click", () => skInp.click());
    if (skZone && skInp) {
      skZone.addEventListener("click", () => skInp.click());
      skZone.addEventListener("dragover", (e: any) => {
        e.preventDefault();
        skZone.classList.add("dragover");
      });
      skZone.addEventListener("dragleave", () => skZone.classList.remove("dragover"));
      skZone.addEventListener("drop", (e: any) => {
        e.preventDefault();
        skZone.classList.remove("dragover");
        uploadSkillFiles(e.dataTransfer && e.dataTransfer.files);
      });
    }
    if (skInp) {
      skInp.addEventListener("change", (e: any) => {
        uploadSkillFiles(tgt(e).files);
        tgt(e).value = "";
      });
    }
    if ($("btn-skill-ai-new")) {
      $("btn-skill-ai-new").addEventListener("click", () =>
        openSkillEditorModal({ openAI: true, fullscreen: true })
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
      $("sk-ai-prompt").addEventListener("keydown", (e: any) => {
        if (e.key === "Enter" && !e.shiftKey && !e.isComposing) {
          e.preventDefault();
          if (!state.skillAiBusy) runSkillAiBuilder();
        }
      });
    }
    if ($("btn-sk-ai-undo")) {
      $("btn-sk-ai-undo").addEventListener("click", () => undoSkillAiBuilderTurn());
    }
    if ($("btn-sk-ai-reset")) {
      $("btn-sk-ai-reset").addEventListener("click", () => {
        stopSkillAiRun();
        state.skillAiHistory = [];
        state.skillAiPendingAsk = null;
        state.skillAiUndoStack = [];
        updateSkillAiUndoBtn();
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
      $("btn-sk-fullscreen").addEventListener("click", () =>
        setSkillEditorFullscreen(!state.skillEditorFullscreen)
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
      skTa.addEventListener("keydown", (e: any) => {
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
            const rm = v.slice(lineStart, lineStart + 2) === "  " ? 2 : v[lineStart] === "\t" ? 1 : 0;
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
    const skDrop = $("skill-editor-drop-zone");
    if (skDrop) {
      skDrop.addEventListener("dragover", (e: any) => {
        if (state.skillEditorReadonly) return;
        e.preventDefault();
        skDrop.classList.add("dragover");
      });
      skDrop.addEventListener("dragleave", () => skDrop.classList.remove("dragover"));
      skDrop.addEventListener("drop", async (e: any) => {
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
      $("skill-editor-modal").addEventListener("click", (e: any) => {
        if (tgt(e) === $("skill-editor-modal")) closeSkillModal();
      });
    }
    if ($("skill-editor-form")) {
      $("skill-editor-form").addEventListener("submit", async (e: any) => {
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
            body: { filename, content, scope },
          });
          closeSkillModal();
          await loadSkills();
          toast(`Saved ${scope} skill '${res.installed || filename}'`);
        } catch (err: any) {
          toast(err.message, "err");
        }
      });
    }

    $("btn-pack-install").addEventListener("click", () => openPackInstallModal({ kind: "pack" }));
    if ($("btn-pack-editor-new")) {
      $("btn-pack-editor-new").addEventListener("click", () => openPackInstallModal({ kind: "pack" }));
    }
    if ($("btn-pack-ai-open")) {
      $("btn-pack-ai-open").addEventListener("click", () =>
        openPackInstallModal({ kind: "pack", openAI: true, fullscreen: true })
      );
    }
    if ($("btn-pack-ai-custom")) {
      $("btn-pack-ai-custom").addEventListener("click", () =>
        openPackInstallModal({ kind: "pack", openAI: true })
      );
    }
    if ($("btn-agent-new")) {
      $("btn-agent-new").addEventListener("click", () => openPackInstallModal({ kind: "agent" }));
    }
    if ($("btn-agent-ai")) {
      $("btn-agent-ai").addEventListener("click", () =>
        openPackInstallModal({ kind: "agent", openAI: true, fullscreen: true })
      );
    }

    const closePackEditor = () => {
      stopAiBuilderRun();
      setEditorFullscreen(false);
      $("pack-install-modal").hidden = true;
    };
    $("pack-install-close").addEventListener("click", closePackEditor);
    $("pack-install-cancel").addEventListener("click", closePackEditor);
    $("pack-install-modal").addEventListener("click", (e: any) => {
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
        const ta = $("pi-content");
        if (ta.value.trim() && !(await uiConfirm("Clear editor contents?", { okLabel: "Clear" }))) return;
        ta.value = "";
        setEditorValStatus("", "");
        syncPackEditorView();
        ta.focus();
      });
    }
    if ($("btn-pi-ai-send")) {
      $("btn-pi-ai-send").addEventListener("click", () => runAiPackBuilder());
    }
    if ($("pi-ai-prompt")) {
      $("pi-ai-prompt").addEventListener("keydown", (e: any) => {
        if (e.key === "Enter" && !e.shiftKey && !e.isComposing) {
          e.preventDefault();
          if (!state.aiBuilderBusy) runAiPackBuilder();
        }
      });
    }
    if ($("btn-pi-ai-undo")) {
      $("btn-pi-ai-undo").addEventListener("click", () => undoAiPackBuilderTurn());
    }
    if ($("btn-pi-ai-reset")) {
      $("btn-pi-ai-reset").addEventListener("click", () => {
        stopAiBuilderRun();
        state.aiBuilderHistory = [];
        state.aiBuilderPendingAsk = null;
        state.aiBuilderUndoStack = [];
        updateAiBuilderUndoBtn();
        renderAiBuilderLog();
      });
    }
    qsa("[data-ai-idea]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idea = btn.dataset.aiIdea || "";
        if (/\bagent\b/i.test(idea)) setEditorKind("agent");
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
        // Safety guard: templates only insert when editor is empty!
        if (($("pi-content").value || "").trim().length > 0) return;
        const tpl = ADDON_TEMPLATES[btn.dataset.piTpl];
        if (!tpl) return;
        setEditorKind(tpl.kind === "agent" ? "agent" : "pack");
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
    piTa.addEventListener("keydown", (e: any) => {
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
    const handlePackFile = (file: any) => {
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
    $("pack-file-input").addEventListener("change", (e: any) => {
      handlePackFile(tgt(e).files && tgt(e).files[0]);
      tgt(e).value = "";
    });
    const dz = $("pack-drop-zone");
    dz.addEventListener("dragover", (e: any) => {
      e.preventDefault();
      dz.classList.add("dragover");
    });
    dz.addEventListener("dragleave", () => dz.classList.remove("dragover"));
    dz.addEventListener("drop", (e: any) => {
      e.preventDefault();
      dz.classList.remove("dragover");
      handlePackFile(e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0]);
    });
    $("pack-install-form").addEventListener("submit", async (e: any) => {
      e.preventDefault();
      const source = $("pi-source").value.trim();
      const content = $("pi-content").value;
      const filename = $("pi-filename").value.trim() || (state.editorKind === "agent" ? "agent.lua" : "addon.lua");
      const scope = $("pi-scope").value;
      const endpoint = state.editorKind === "agent" ? "/api/agents/install" : "/api/packs/install";
      try {
        const res = await api(endpoint, {
          method: "POST",
          body: source ? { source, scope } : { filename, content, scope },
        });
        closePackEditor();
        await Promise.all([loadProfile(), loadPacks()]);
        if (!$("prompt-preview-card").hidden) await loadPromptPreview();
        const label = res.is_agent ? "agent" : "pack";
        toast(`Saved ${label} '${res.name || filename}'`);
      } catch (err: any) {
        setEditorValStatus("err", `✗ ${err.message}`);
        toast(err.message, "err");
      }
    });

    $("btn-pack-create").addEventListener("click", () => openPackModal(null));
    $("pack-modal-close").addEventListener("click", () => ($("pack-modal").hidden = true));
    $("pack-modal-cancel").addEventListener("click", () => ($("pack-modal").hidden = true));
    $("pack-modal").addEventListener("click", (e: any) => {
      if (tgt(e) === $("pack-modal")) $("pack-modal").hidden = true;
    });
    // In-app dialog wiring (confirm / prompt)
    $("ui-dialog-ok").addEventListener("click", () => {
      const inp = $("ui-dialog-input");
      uiDialogFinish(inp.hidden ? true : inp.value);
    });
    $("ui-dialog-cancel").addEventListener("click", () => uiDialogFinish($("ui-dialog-input").hidden ? false : null));
    $("ui-dialog").addEventListener("click", (e: any) => {
      if (tgt(e) === $("ui-dialog")) uiDialogFinish($("ui-dialog-input").hidden ? false : null);
    });
    $("ui-dialog-input").addEventListener("keydown", (e: any) => {
      if (e.key === "Enter") {
        e.preventDefault();
        $("ui-dialog-ok").click();
      }
    });
    document.addEventListener(
      "keydown",
      (e: any) => {
        if (e.key === "Escape" && !$("ui-dialog").hidden) {
          e.stopPropagation();
          uiDialogFinish($("ui-dialog-input").hidden ? false : null);
        }
      },
      true
    );
    document.addEventListener("keydown", (e: any) => {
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
        if ($("mod-editor-modal") && !$("mod-editor-modal").hidden && state.modEditorFullscreen) {
          setModEditorFullscreen(false);
          return;
        }
        for (const mid of [
          "provider-modal",
          "pack-modal",
          "pack-install-modal",
          "skill-editor-modal",
          "mod-editor-modal",
          "mod-create-modal",
          "workspace-modal",
          "unsaved-modal",
          "mcp-modal",
          "mcp-import-modal",
          "theme-modal",
          "diff-modal",
          "btw-modal",
        ]) {
          const el = $(mid);
          if (el && !el.hidden) {
            if (mid === "pack-install-modal") stopAiBuilderRun();
            if (mid === "skill-editor-modal") stopSkillAiRun();
            if (mid === "mod-editor-modal") stopModAiRun();
            if (mid === "btw-modal") {
              closeBtw();
            } else {
              el.hidden = true;
            }
          }
        }
        if ($("sidebar").classList.contains("open")) {
          setSidebarOpen(false);
        } else if (state.viewingSubagent && !qs(".modal-backdrop:not([hidden])")) {
          closeSubagentChat();
        }
      }
    });
    $("btn-add-cmd-row").addEventListener("click", () => addCmdEditorRow());

    $("pack-form").addEventListener("submit", async (e: any) => {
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
        enabled: true,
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
            commands,
          },
        });
        $("pack-modal").hidden = true;
        await Promise.all([loadProfile(), loadPacks()]);
        if (!$("prompt-preview-card").hidden) await loadPromptPreview();
        toast("Custom pack saved");
      } catch (err: any) {
        toast(err.message, "err");
      }
    });

    // MCP Servers controls
    $("btn-mcp-reload").addEventListener("click", async () => {
      try {
        await api("/api/mcp/reload", { method: "POST" });
        state.mcpToolsCache.clear();
        await loadMcpServers();
        toast("Reloaded MCP servers from disk");
      } catch (err: any) {
        toast(err.message, "err");
      }
    });
    $("btn-mcp-add").addEventListener("click", () => openMcpModal(null));
    $("mcp-transport").addEventListener("change", syncMcpTransportFields);
    $("mcp-modal-close").addEventListener("click", () => ($("mcp-modal").hidden = true));
    $("mcp-modal-cancel").addEventListener("click", () => ($("mcp-modal").hidden = true));
    $("mcp-modal").addEventListener("click", (e: any) => {
      if (tgt(e) === $("mcp-modal")) $("mcp-modal").hidden = true;
    });
    $("mcp-form").addEventListener("submit", async (e: any) => {
      e.preventDefault();
      const transport = $("mcp-transport").value;
      const args = $("mcp-args")
        .value.split("\n")
        .map((s: string) => s.trim())
        .filter(Boolean);
      const env: Record<string, string> = {};
      $("mcp-env")
        .value.split("\n")
        .forEach((ln: string) => {
          const eq = ln.indexOf("=");
          if (eq > 0) env[ln.slice(0, eq).trim()] = ln.slice(eq + 1).trim();
        });
      const headers: Record<string, string> = {};
      $("mcp-headers")
        .value.split("\n")
        .forEach((ln: string) => {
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
            enabled: $("mcp-enabled").checked,
          },
        });
        $("mcp-modal").hidden = true;
        await loadMcpServers();
        toast("MCP server saved");
      } catch (err: any) {
        toast(err.message, "err");
      }
    });
    $("btn-mcp-import").addEventListener("click", () => {
      $("mcp-import-json").value = "";
      $("mcp-import-modal").hidden = false;
    });
    $("mcp-import-close").addEventListener("click", () => ($("mcp-import-modal").hidden = true));
    $("mcp-import-cancel").addEventListener("click", () => ($("mcp-import-modal").hidden = true));
    $("mcp-import-modal").addEventListener("click", (e: any) => {
      if (tgt(e) === $("mcp-import-modal")) $("mcp-import-modal").hidden = true;
    });
    $("mcp-import-form").addEventListener("submit", async (e: any) => {
      e.preventDefault();
      try {
        const res = await api("/api/mcp/import", {
          method: "POST",
          body: { json: $("mcp-import-json").value, scope: $("mcp-import-scope").value },
        });
        $("mcp-import-modal").hidden = true;
        await loadMcpServers();
        toast(`Imported ${res.imported || 0} MCP server(s)`);
      } catch (err: any) {
        toast(err.message, "err");
      }
    });

    // Themes search, filter & custom theme editor/importer
    $("theme-search").addEventListener("input", (e: any) => {
      state.themeQuery = tgt(e).value;
      renderThemesGallery();
    });
    $("theme-filter").querySelectorAll(".seg-btn").forEach((b: any) => {
      b.addEventListener("click", () => {
        state.themeFilter = b.dataset.filter;
        $("theme-filter").querySelectorAll(".seg-btn").forEach((x: any) => x.classList.toggle("active", x === b));
        renderThemesGallery();
      });
    });
    $("btn-theme-create").addEventListener("click", () => openThemeModal(null, false));
    $("btn-theme-import").addEventListener("click", () => $("theme-import-file").click());
    $("theme-import-file").addEventListener("change", (e: any) => {
      const f = tgt(e).files && tgt(e).files[0];
      tgt(e).value = "";
      if (!f) return;
      const reader = new FileReader();
      reader.onload = async () => {
        try {
          const res = await api("/api/themes", {
            method: "POST",
            body: { raw_json: String(reader.result || ""), select: true },
          });
          state.themes = res.themes || [];
          state.activeThemeIdx = res.active || 0;
          $("badge-themes").textContent = String(state.themes.length);
          if (res.theme) applyTheme(res.theme);
          renderThemesGallery();
          toast(`Imported theme '${(res.theme && res.theme.name) || f.name}'`);
        } catch (err: any) {
          toast(err.message, "err");
        }
      };
      reader.readAsText(f);
    });
    $("theme-modal-close").addEventListener("click", () => ($("theme-modal").hidden = true));
    $("theme-modal-cancel").addEventListener("click", () => ($("theme-modal").hidden = true));
    $("theme-modal").addEventListener("click", (e: any) => {
      if (tgt(e) === $("theme-modal")) $("theme-modal").hidden = true;
    });
    $("th-base").addEventListener("change", () => {
      const base = state.themes.find((x: any) => x.id === $("th-base").value);
      if (base) {
        $("th-light").checked = !!base.is_light;
        fillThemeEditorColors(base.colors || {});
      }
    });
    $("theme-form").addEventListener("submit", async (e: any) => {
      e.preventDefault();
      const colors: Record<string, string> = {};
      qsa("#th-color-grid .color-field").forEach((f) => {
        colors[f.dataset.key] = qsel(f, ".color-field-hex").value.trim();
      });
      try {
        const res = await api("/api/themes", {
          method: "POST",
          body: {
            id: state.editingThemeId || undefined,
            name: $("th-name").value.trim(),
            is_light: $("th-light").checked,
            scope: $("th-scope").value,
            colors,
            select: true,
          },
        });
        $("theme-modal").hidden = true;
        state.themes = res.themes || [];
        state.activeThemeIdx = res.active || 0;
        $("badge-themes").textContent = String(state.themes.length);
        if (res.theme) applyTheme(res.theme);
        renderThemesGallery();
        toast(`Saved & applied custom theme '${(res.theme && res.theme.name) || ""}'`);
      } catch (err: any) {
        toast(err.message, "err");
      }
    });

    // Providers presets, auto model fetch, combobox & unsaved changes guard
    const presets: Record<string, any> = {
      openai: { name: "OpenAI", kind: "openai", url: "https://api.openai.com/v1", model: "gpt-6.3-astra" },
      anthropic: { name: "Anthropic", kind: "anthropic", url: "https://api.anthropic.com/v1", model: "claude-opus-5-6" },
      google: { name: "Google Gemini", kind: "google", url: "https://generativelanguage.googleapis.com/v1beta", model: "gemini-4-neon" },
      local: { name: "Ollama Local", kind: "openai", url: "http://127.0.0.1:11434/v1", model: "qwen3-coder" },
      gladius: { name: "Gladius", kind: "gladius", url: "", model: "frontier" },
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
        if (document.activeElement !== $("prov-model")) {
          closeProvModelMenu();
        }
      }, 150);
    });
    $("btn-prov-model-toggle").addEventListener("click", (e: any) => {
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
    document.addEventListener("click", (e: any) => {
      const combo = $("prov-model-combo");
      const menu = $("prov-model-menu");
      if (combo && menu && !menu.hidden && !combo.contains(tgt(e))) {
        closeProvModelMenu();
      }
    });
    window.addEventListener("resize", () => positionProvModelMenu());
    window.addEventListener(
      "scroll",
      (e: Event) => {
        const menu = $("prov-model-menu");
        if (!menu || menu.hidden) return;
        const target = tgt(e);
        if (target && (target === menu || (menu.contains && menu.contains(target)))) return;
        positionProvModelMenu();
      },
      true
    );

    $("btn-prov-add").addEventListener("click", () => openProviderModal(null));
    $("prov-modal-close").addEventListener("click", closeProviderModal);
    $("btn-prov-cancel-edit").addEventListener("click", closeProviderModal);
    $("provider-modal").addEventListener("click", (e: any) => {
      if (tgt(e) === $("provider-modal")) closeProviderModal();
    });
    qsa("[data-preset]").forEach((b: any) => {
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
          id: $("prov-id").value.trim() || undefined,
          name: $("prov-name").value.trim(),
          kind,
          base_url: url,
          api_key: $("prov-key").value.trim(),
          user_agent: $("prov-user-agent") ? $("prov-user-agent").value.trim() : "",
          model: $("prov-model").value.trim(),
        },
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
          show_reasoning: $("cfg-show-reasoning").checked,
          memo_protocol: $("cfg-memo-protocol").checked,
          auto_title: $("cfg-auto-title").checked,
        },
      });
      await Promise.all([refreshStatus(), loadProviders()]);
      renderChat();
      renderLiveRegion();
      state.routingSnapshot = captureRoutingFormState();
      syncProvidersUnsavedUI();
      toast("Model routing & settings saved");
      return true;
    }

    $("provider-form").addEventListener("submit", async (e: any) => {
      e.preventDefault();
      try {
        await saveProviderForm();
      } catch (err: any) {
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
    ["cfg-effort", "cfg-show-reasoning", "cfg-memo-protocol", "cfg-auto-title"].forEach((id) => {
      $(id).addEventListener("change", syncProvidersUnsavedUI);
    });

    $("routing-form").addEventListener("submit", async (e: any) => {
      e.preventDefault();
      try {
        await saveRoutingForm();
      } catch (err: any) {
        toast(err.message, "err");
      }
    });

    // Unsaved changes confirmation modal buttons
    const closeUnsavedModal = () => {
      $("unsaved-modal").hidden = true;
      state.pendingLeaveAction = null;
    };
    $("unsaved-close").addEventListener("click", closeUnsavedModal);
    $("btn-unsaved-stay").addEventListener("click", closeUnsavedModal);
    $("unsaved-modal").addEventListener("click", (e: any) => {
      if (tgt(e) === $("unsaved-modal")) closeUnsavedModal();
    });
    $("btn-unsaved-discard").addEventListener("click", () => {
      const next = state.pendingLeaveAction;
      $("unsaved-modal").hidden = true;
      state.pendingLeaveAction = null;
      closeProviderModal();
      resetProviderForm();
      if (state.status) {
        $("slot-main").value = state.status.model || "";
        $("slot-explore").value = state.status.model_explore || "";
        $("slot-work").value = state.status.model_work || "";
        $("slot-review").value = state.status.model_review || "";
        $("slot-title").value = state.status.model_title || "";
        if ($("cfg-context-window")) {
          $("cfg-context-window").value =
            state.status.context_window && !state.status.context_window_auto
              ? String(state.status.context_window)
              : "";
        }
        if ($("cfg-user-agent")) {
          $("cfg-user-agent").value = state.status.user_agent || "";
        }
        syncEffortOptions(state.status.effort_levels, state.status.effort || "medium");
        $("cfg-show-reasoning").checked = !!state.status.show_reasoning;
        $("cfg-memo-protocol").checked = !!state.status.memo_protocol;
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
      } catch (err: any) {
        toast(err.message, "err");
      }
    });
    window.addEventListener("beforeunload", (e: any) => {
      if (state.view === "providers" && getProvidersDirtyInfo().any) {
        e.preventDefault();
        e.returnValue = "";
      }
    });

    // Backend hub snippets & playground
    $("snippet-tabs").querySelectorAll(".seg-btn").forEach((b: any) => {
      b.addEventListener("click", () => {
        state.snippetTab = b.dataset.snip;
        $("snippet-tabs").querySelectorAll(".seg-btn").forEach((x: any) => x.classList.toggle("active", x === b));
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

    $("playground-form").addEventListener("submit", async (e: any) => {
      e.preventDefault();
      const prompt = $("pg-prompt").value.trim();
      if (!prompt) return;
      const packs = qsa("input:checked", $("pg-packs")).map((i: any) => i.value);
      const btn = $("pg-run-btn");
      const out = $("pg-output");
      btn.disabled = true;
      btn.textContent = "Running...";
      out.hidden = false;
      out.textContent = "Calling POST /api/run ...";
      try {
        const res = await api("/api/run", { method: "POST", body: { prompt, packs } });
        out.textContent = JSON.stringify(res, null, 2);
      } catch (err: any) {
        out.textContent = `Error: ${err.message}`;
      } finally {
        btn.disabled = false;
        btn.textContent = "Run via /api/run";
      }
    });
  }
