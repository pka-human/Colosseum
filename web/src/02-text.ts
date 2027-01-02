  // ---------- Shared inline SVG icons (no emoji/text glyphs in controls) ----------

  const ICON_COPY = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><rect x="9" y="9" width="12" height="12" rx="2"/><path d="M5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1"/></svg>`;
  const ICON_CHECK = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M20 6 9 17l-5-5"/></svg>`;
  const ICON_UNDO = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M9 14 4 9l5-5"/><path d="M4 9h11a5 5 0 0 1 0 10h-4"/></svg>`;
  const ICON_REDO = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="m15 14 5-5-5-5"/><path d="M20 9H9a5 5 0 0 0 0 10h4"/></svg>`;

  // ---------- Theme-Synced Syntax Highlighter (Matches TUI rich.c) ----------

  function detectCodeLang(langOrPath: any) {
    if (!langOrPath) return "code";
    let s = String(langOrPath).trim().toLowerCase();
    // Strip optional line range suffix like `src/main.c:10-40`
    s = s.replace(/:\d+(?:-\d+)?$/, "");
    // Extract basename / extension if path-like
    const base = s.split(/[\\/]/).pop()!;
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

  function highlightHtmlXml(code: string) {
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

  function highlightJson(code: string) {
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

  function highlightCss(code: string) {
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

  function highlightIniYaml(code: string) {
    return code
      .split("\n")
      .map((ln: string) => {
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
      })
      .join("\n");
  }

  function highlightMdInline(text: string) {
    // Strictly color-only tokens (no font-weight/size changes) so overlay caret stays 1:1 aligned.
    const re =
      /(`[^`\n]+`)|(\[[^\]\n]+\]\([^)\n]+\))|(\*\*[^*\n]+\*\*|__[^_\n]+__)|(\*[^*\n]+\*)|((?:^|\s)&[a-z_][a-z0-9_-]*)/g;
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

  function highlightMarkdown(code: any) {
    const lines = String(code ?? "").split("\n");
    const out: string[] = [];
    let inFrontmatter = false;
    let inFence = false;
    let fenceLang = "";
    let fenceBuf: string[] = [];

    const flushFence = () => {
      if (!fenceBuf.length) return;
      const body = fenceBuf.join("\n");
      const hl = fenceLang ? highlightCode(body, fenceLang) : `<span class="tok-str">${esc(body)}</span>`;
      out.push(...splitHighlightedLines(hl));
      fenceBuf = [];
    };

    for (let i = 0; i < lines.length; i++) {
      const ln = lines[i];

      // YAML frontmatter at top of SKILL.md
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

      // Fenced code blocks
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

      // Headings
      const hm = ln.match(/^(\s*#{1,6})(\s+.*)$/);
      if (hm) {
        out.push(`<span class="tok-kw">${esc(hm[1])}</span><span class="tok-typ">${esc(hm[2])}</span>`);
        continue;
      }
      // Horizontal rule
      if (/^\s*([-*_])(?:\s*\1){2,}\s*$/.test(ln)) {
        out.push(`<span class="tok-com">${esc(ln)}</span>`);
        continue;
      }
      // Blockquote
      const qm = ln.match(/^(\s*>\s?)(.*)$/);
      if (qm) {
        out.push(`<span class="tok-kw">${esc(qm[1])}</span><span class="tok-com">${highlightMdInline(qm[2])}</span>`);
        continue;
      }
      // List item / task list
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

  function highlightCode(code: any, langOrPath: any) {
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
      return src
        .split("\n")
        .map((ln) => {
          if (ln.startsWith("+") && !ln.startsWith("+++")) return `<span class="tok-str">${esc(ln)}</span>`;
          if (ln.startsWith("-") && !ln.startsWith("---")) return `<span class="tok-err">${esc(ln)}</span>`;
          if (ln.startsWith("@@") || ln.startsWith("diff ")) return `<span class="tok-typ">${esc(ln)}</span>`;
          return esc(ln);
        })
        .join("\n");
    }

    const commentRe =
      lang === "lua"
        ? "--\\[\\[[\\s\\S]*?\\]\\]|--[^\\n]*"
        : lang === "sql"
        ? "--[^\\n]*|/\\*[\\s\\S]*?\\*/"
        : lang === "py" || lang === "sh"
        ? "#[^\\n]*"
        : lang === "c"
        ? "//[^\\n]*|/\\*[\\s\\S]*?\\*/"
        : "//[^\\n]*|#[^\\n]*|/\\*[\\s\\S]*?\\*/";
    const prepRe = lang === "c" ? "|(^\\s*#[a-z]+\\b)" : "|(^&[a-z]+\\b)";
    const re = new RegExp(
      `(${commentRe})` +
        `|("(?:\\\\.|[^"\\\\\\n])*"|'(?:\\\\.|[^'\\\\\\n])*'|\`(?:\\\\.|[^\`\\\\])*\`)` +
        `${prepRe}` +
        `|(\\b(?:async|await|def|class|import|from|if|else|elseif|elif|elsif|for|while|loop|repeat|until|return|raise|throw|try|catch|finally|assert|in|not|and|or|with|as|int|long|short|unsigned|signed|double|float|bool|char|const|constexpr|void|static|extern|inline|typedef|struct|enum|union|sizeof|typeof|auto|let|var|function|export|default|new|delete|this|self|super|fn|pub|mod|use|impl|trait|match|where|case|switch|break|continue|do|then|fi|esac|done|end|local|select|from|join|left|right|inner|outer|on|group|order|by|having|limit|insert|into|values|update|set|create|table|drop|alter|distinct|package|chan|go|defer|range|interface|map|True|False|None|true|false|null|nil|nullptr|NULL|undefined)\\b)` +
        `|(\\b(?:0x[0-9a-fA-F]+|0b[01]+|[0-9]+(?:\\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)\\b)` +
        `|(\\b[A-Za-z_]\\w*(?=\\s*\\())` +
        `|(\\b[A-Z][A-Za-z_0-9]*\\b)`,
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

  // Split flat-span highlighted HTML into per-line HTML strings, safely reopening multiline tokens.
  function splitHighlightedLines(highlightedHtml: string) {
    const rawLines = highlightedHtml.split("\n");
    const out: string[] = [];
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

  function renderCodeViewer(code: string, langOrPath: string, opts: CodeViewerOptions = {}) {
    const lines = String(code ?? "").split("\n");
    if (lines.length > 1 && lines[lines.length - 1] === "") lines.pop();
    const startNum = opts.startLine || 1;
    const nums = opts.lineNumbers || null; // optional array of explicit line number strings
    const showNums = opts.numbered !== false;
    const htmlLines = splitHighlightedLines(highlightCode(lines.join("\n"), langOrPath));
    if (!showNums) {
      return `<pre class="act-code${opts.cls ? ` ${opts.cls}` : ""}">${htmlLines.join("\n")}</pre>`;
    }
    const rows = htmlLines
      .map((hl, idx) => {
        const lnNum = nums ? nums[idx] ?? "" : String(startNum + idx);
        return `<div class="code-row"><span class="code-ln">${esc(lnNum)}</span><span class="code-tx">${hl || " "}</span></div>`;
      })
      .join("");
    return `<div class="act-code code-numbered${opts.cls ? ` ${opts.cls}` : ""}">${rows}</div>`;
  }

  function renderReadOutput(text: any, filePath: any) {
    const lines = String(text || "").split("\n");
    // Detect `&read` numbered lines (`12\tcode...`) vs directory listing (`dir/` / `file`).
    const numberedCount = lines.filter((l) => /^\d+\t/.test(l)).length;
    if (numberedCount >= Math.max(1, Math.floor(lines.length * 0.5))) {
      const nums: string[] = [];
      const codeLines: string[] = [];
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

  // ---------- Full GFM Markdown Renderer (Zero-Dependency, Safe) ----------

  function sanitizeHref(url: any) {
    const u = String(url || "").trim();
    if (/^\/\//.test(u)) return "";
    if (/^(https?:\/\/|mailto:|#|\/)/i.test(u)) return u;
    return "";
  }

  function sanitizeImgSrc(url: any) {
    const u = String(url || "").trim();
    if (/^(https?:\/\/|data:image\/(png|jpeg|jpg|gif|webp|svg\+xml);base64,|\/)/i.test(u)) return u;
    return "";
  }

  function splitTableRowCells(row: string) {
    let s = row.trim();
    if (s.startsWith("|")) s = s.slice(1);
    if (s.endsWith("|") && !s.endsWith("\\|")) s = s.slice(0, -1);
    const out: string[] = [];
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

  function renderInline(text: any, sharedSlots?: string[]): string {
    const isTop = !sharedSlots;
    const slots = sharedSlots || [];
    const stash = (html: string) => {
      slots.push(html);
      return `\u0000${slots.length - 1}\u0000`;
    };
    let s = String(text ?? "");
    if (isTop) s = s.replace(/\u0000/g, "");
    // 1. Protect double-backtick and single-backtick inline code spans first
    s = s.replace(/``([\s\S]+?)``/g, (_, c) => stash(`<code>${esc(c.trim())}</code>`));
    s = s.replace(/`([^`\n]+)`/g, (_, c) => stash(`<code>${esc(c)}</code>`));
    // 2. Protect backslash-escaped markdown punctuation
    s = s.replace(/\\([\\`*_{}[\]()#+\-.!|~>])/g, (_, ch) => stash(esc(ch)));
    // 3. Images ![alt](url)
    s = s.replace(/!\[([^\]]*)\]\(([^)\s]+(?:\([^)\s]*\)[^)\s]*)*)(?:\s+"([^"]*)")?\)/g, (_, alt, url, title) => {
      const safe = sanitizeImgSrc(url);
      if (!safe) return stash(esc(alt || url));
      return stash(
        `<img class="md-img" src="${esc(safe)}" alt="${esc(alt)}"${title ? ` title="${esc(title)}"` : ""} loading="lazy">`
      );
    });
    // 4. Links [label](url) supporting balanced parens in URLs
    s = s.replace(/\[([^\]]+)\]\(([^)\s]+(?:\([^)\s]*\)[^)\s]*)*)(?:\s+"([^"]*)")?\)/g, (_, label, url, title) => {
      const safe = sanitizeHref(url);
      if (!safe) return stash(esc(label));
      const ext = /^https?:\/\//i.test(safe) ? ' target="_blank" rel="noopener"' : "";
      return stash(
        `<a href="${esc(safe)}"${ext}${title ? ` title="${esc(title)}"` : ""}>${renderInline(label, slots)}</a>`
      );
    });
    // 5. Autolinks <https://...>
    s = s.replace(/<(https?:\/\/[^\s<>]+)>/g, (_, url) =>
      stash(`<a href="${esc(url)}" target="_blank" rel="noopener">${esc(url)}</a>`)
    );
    // 5b. @file tags: highlight the token (including quoted paths with spaces).
    s = s.replace(/(^|[\s(\[{])@(?:"([^"\n]+)"|([^\s@<>]+))/g, (_whole, pre, quoted, bare) => {
      const token = quoted != null ? `@"${quoted}"` : `@${bare}`;
      return pre + stash(`<span class="md-mention">${esc(token)}</span>`);
    });
    // 5c. Bare http(s) URLs (before emphasis so underscores inside URLs aren't mangled)
    s = s.replace(/(^|[\s(])(https?:\/\/[^\s<)\u0000]+[^\s<).,;:!?'"\u0000])/g, (_, pre, url) =>
      pre + stash(`<a href="${esc(url)}" target="_blank" rel="noopener">${esc(url)}</a>`)
    );

    s = esc(s);
    // 6. Bold + Italic, Bold (** and __), Italic (* and _), Strikethrough (~~)
    s = s.replace(/\*\*\*([^*\n]+)\*\*\*/g, "<strong><em>$1</em></strong>");
    s = s.replace(/(^|[^\w])___([^_\n]+)___(?!\w)/g, "$1<strong><em>$2</em></strong>");
    s = s.replace(/\*\*([^*\n]+(?:\*(?!\*)[^*\n]*)*)\*\*/g, "<strong>$1</strong>");
    s = s.replace(/(^|[^\w])__([^_\n]+)__(?!\w)/g, "$1<strong>$2</strong>");
    s = s.replace(/(^|[^*\w])\*([^*\n]+)\*(?!\w)/g, "$1<em>$2</em>");
    s = s.replace(/(^|[^\w])_([^_\n]+)_(?!\w)/g, "$1<em>$2</em>");
    s = s.replace(/~~([^~\n]+)~~/g, "<del>$1</del>");
    // 7. Restore stashed HTML tokens (top-level only so nested slots stay protected)
    if (isTop) {
      for (let pass = 0; pass < 8 && s.includes("\u0000"); pass++) {
        s = s.replace(/\u0000(\d+)\u0000/g, (_, i) => slots[Number(i)] ?? "");
      }
    }
    return s;
  }

  function renderTable(rows: string[]) {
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
    const thHtml = head
      .map((h, i) => `<th style="text-align:${aligns[i] || "left"}">${renderInline(h)}</th>`)
      .join("");
    const tbHtml = body
      .map(
        (r) =>
          `<tr>${head
            .map((_, i) => `<td style="text-align:${aligns[i] || "left"}">${renderInline(r[i] ?? "")}</td>`)
            .join("")}</tr>`
      )
      .join("");
    return `<div class="md-table-wrap"><table class="md-table"><thead><tr>${thHtml}</tr></thead><tbody>${tbHtml}</tbody></table></div>`;
  }

  function renderMarkdown(md: any) {
    if (!md) return "";
    const src = String(md).replace(/\r\n/g, "\n");
    const lines = src.split("\n");
    let html = "";
    const listStack: Array<{ tag: string; indent: number }> = []; // [{ tag: "ul"|"ol", indent: number }]
    let para: string[] = [];

    const closePara = () => {
      if (para.length) html += `<p>${para.map((l) => renderInline(l)).join("<br>")}</p>`;
      para = [];
    };
    const closeListsTo = (minIndent = -1) => {
      while (listStack.length && listStack[listStack.length - 1].indent > minIndent) {
        html += `</${listStack.pop()!.tag}>`;
      }
    };

    for (let i = 0; i < lines.length; i++) {
      const line = lines[i];

      // Fenced code blocks (``` or ~~~)
      const fenceOpen = line.match(/^\s{0,3}(`{3,}|~{3,})([^\n]*)$/);
      if (fenceOpen) {
        closePara();
        closeListsTo(-1);
        const fence = fenceOpen[1];
        const fenceCh = fence[0];
        const fenceLen = fence.length;
        const lang = (fenceOpen[2] || "").trim().split(/\s+/)[0] || "text";
        const codeLines: string[] = [];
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

      // GFM Pipe tables
      if (
        line.includes("|") &&
        i + 1 < lines.length &&
        /^\s*\|?\s*:?-{2,}:?\s*(\|\s*:?-{2,}:?\s*)*\|?\s*$/.test(lines[i + 1]) &&
        lines[i + 1].includes("|")
      ) {
        closePara();
        closeListsTo(-1);
        const rows = [line, lines[i + 1]];
        i += 2;
        while (i < lines.length && lines[i].trim() && lines[i].includes("|")) rows.push(lines[i++]);
        i--;
        html += renderTable(rows);
        continue;
      }

      // Headings (# through ######)
      const h = line.match(/^\s{0,3}(#{1,6})\s+(.*?)(?:\s+#+\s*)?$/);
      if (h) {
        closePara();
        closeListsTo(-1);
        const lvl = h[1].length;
        html += `<h${lvl}>${renderInline(h[2])}</h${lvl}>`;
        continue;
      }

      // Horizontal rules
      if (/^\s{0,3}([-*_])(\s*\1){2,}\s*$/.test(line)) {
        closePara();
        closeListsTo(-1);
        html += "<hr>";
        continue;
      }

      // Multi-line / nested blockquotes (recursive Markdown!)
      if (/^\s{0,3}>\s?/.test(line)) {
        closePara();
        closeListsTo(-1);
        const bqLines: string[] = [];
        while (i < lines.length && /^\s{0,3}>\s?/.test(lines[i])) {
          bqLines.push(lines[i++].replace(/^\s{0,3}>\s?/, ""));
        }
        i--;
        html += `<blockquote>${renderMarkdown(bqLines.join("\n"))}</blockquote>`;
        continue;
      }

      // Nested unordered / ordered / task lists
      const lm = line.match(/^(\s*)(?:([-*+])|(\d+)[.)])\s+(.*)$/);
      if (lm) {
        closePara();
        const indent = lm[1].replace(/\t/g, "  ").length;
        const want = lm[2] ? "ul" : "ol";
        while (listStack.length && listStack[listStack.length - 1].indent > indent) {
          html += `</${listStack.pop()!.tag}>`;
        }
        if (
          !listStack.length ||
          listStack[listStack.length - 1].indent < indent ||
          listStack[listStack.length - 1].tag !== want
        ) {
          if (listStack.length && listStack[listStack.length - 1].indent === indent) {
            html += `</${listStack.pop()!.tag}>`;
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
          const sym = ch === " " ? "○" : ch === "~" ? "◐" : "✓";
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

