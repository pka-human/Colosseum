  // ---------- Rotating Colosseum art ----------

  const coloArt = {
    canvas: null as HTMLCanvasElement | null,
    ctx: null as CanvasRenderingContext2D | null,
    colors: { accent: "#ffc799", mint: "#99ffe4" },
    yaw: 0.24,
    raf: 0,
    lastFrame: 0,
    dpr: 1,
    vpW: 0,
    vpH: 0,
    plateW: 0,
    plateH: 0,
    pixels: new Uint8Array(0),
    step: 4,
    bays: Array.from({ length: 32 }, () => ({ index: 0, depth: 0 })),
    reduced: false as boolean,
    visible: false,
  };
  const COLO_ART_SPEED = 0.095;
  const COLO_ART_FRAME_MS = 33;
  const COLO_ART_K_RY = 0.2;
  const COLO_ART_K_TIER = 0.24426;
  const COLO_ART_SPAN = 2 * COLO_ART_K_RY + 3 * COLO_ART_K_TIER;

  function readColoArtColors() {
    const cs = getComputedStyle(document.documentElement);
    coloArt.colors.accent = (cs.getPropertyValue("--accent") || "#ffc799").trim();
    coloArt.colors.mint = (cs.getPropertyValue("--added") || "#99ffe4").trim();
  }

  function coloArtResize() {
    const c = coloArt.canvas;
    if (!c || c.classList.contains("hidden-art")) return;
    // Never let an intrinsic canvas size feed back into its own backing store.
    const cw = Math.min(c.clientWidth, Math.max(1, window.innerWidth));
    const ch = Math.min(c.clientHeight, Math.max(1, window.innerHeight));
    if (!cw || !ch) return;
    coloArt.dpr = Math.min(window.devicePixelRatio || 1, 2);
    coloArt.vpW = cw;
    coloArt.vpH = ch;
    c.width = Math.floor(cw * coloArt.dpr);
    c.height = Math.floor(ch * coloArt.dpr);
    coloArt.step = cw < 260 ? 3 : cw < 420 ? 4 : 5;
    coloArt.plateW = Math.max(24, Math.floor(cw / coloArt.step));
    coloArt.plateH = Math.max(18, Math.floor(ch / coloArt.step));
    coloArt.pixels = new Uint8Array(coloArt.plateW * coloArt.plateH);
    coloArtRender();
  }

  function coloArtProject(p: any, angle: number, height: number, radius: number) {
    const x = Math.cos(angle) * radius;
    const z = Math.sin(angle) * radius;
    return {
      x: p.cx + p.rx * (x * p.cosine - z * p.sine),
      y: p.cy + p.ry * (x * p.sine + z * p.cosine) - height * p.tier,
    };
  }

  function coloArtStroke(p: any, a: any, b: any, ink: number) {
    const n = Math.ceil(Math.max(Math.abs(b.x - a.x), Math.abs(b.y - a.y)));
    const pw = p.w;
    const ph = p.h;
    const buf = p.pixels;
    if (n === 0) {
      const x = Math.round(a.x);
      const y = Math.round(a.y);
      if (x >= 0 && x < pw && y >= 0 && y < ph) buf[y * pw + x] = ink;
      return;
    }
    const dx = (b.x - a.x) / n;
    const dy = (b.y - a.y) / n;
    for (let i = 0; i <= n; i++) {
      const x = Math.round(a.x + dx * i);
      const y = Math.round(a.y + dy * i);
      if (x >= 0 && x < pw && y >= 0 && y < ph) buf[y * pw + x] = ink;
    }
  }

  function coloArtArc(p: any, a: number, b: number, z: number, r: number, ink: number, segs?: number) {
    const steps = segs || 9;
    let prev = coloArtProject(p, a, z, r);
    for (let i = 1; i <= steps; i++) {
      const next = coloArtProject(p, a + (b - a) * (i / steps), z, r);
      coloArtStroke(p, prev, next, ink);
      prev = next;
    }
  }

  function coloArtBayTiers(index: number) {
    const n = ((index % 32) + 32) % 32;
    return n < 10 || n >= 28 ? 1 : n < 13 || n >= 25 ? 2 : 3;
  }

  // One bay owns both vertical boundaries. Whichever bay is painted later
  // redraws the shared separator, so pillars no longer vanish on the far side
  // while the model rotates.
  function coloArtColumn(p: any, angle: number, tiers: number, pen: number) {
    for (let floor = 0; floor < tiers; floor++) {
      coloArtStroke(
        p,
        coloArtProject(p, angle, floor, 1),
        coloArtProject(p, angle, floor + 0.86, 1),
        pen === 3 ? 2 : pen
      );
    }
    coloArtStroke(p, coloArtProject(p, angle, tiers, 1), coloArtProject(p, angle, tiers, 0.94), 3);
  }

  function coloArtDrawBay(p: any, index: number, tiers: number, pen: number) {
    const a = (index * Math.PI) / 16;
    const b = ((index + 1) * Math.PI) / 16;
    const maskCols = Math.max(32, Math.ceil(p.rx * (b - a) * 1.45));
    for (let i = 0; i <= maskCols; i++) {
      const t = a + (b - a) * (i / maskCols);
      coloArtStroke(p, coloArtProject(p, t, 0, 1), coloArtProject(p, t, tiers, 1), 0);
    }
    for (let floor = 0; floor < tiers; floor++) {
      coloArtArc(p, a, b, floor, 1, pen, 9);
      let prev = coloArtProject(p, a + (b - a) * 0.18, floor + 0.08, 1);
      for (let i = 0; i <= 12; i++) {
        const t = (Math.PI * i) / 12;
        const next = coloArtProject(
          p,
          a + (b - a) * (0.5 - 0.32 * Math.cos(t)),
          floor + 0.47 + 0.33 * Math.sin(t),
          1
        );
        coloArtStroke(p, prev, next, pen);
        prev = next;
      }
      coloArtStroke(p, prev, coloArtProject(p, a + (b - a) * 0.82, floor + 0.08, 1), pen);
    }
    coloArtArc(p, a, b, tiers, 1, 3, 9);
    coloArtArc(p, a, b, tiers, 0.94, pen, 9);
    const edgeLeft = Math.max(tiers, coloArtBayTiers(index - 1));
    const edgeRight = Math.max(tiers, coloArtBayTiers(index + 1));
    coloArtColumn(p, a, edgeLeft, pen);
    coloArtColumn(p, b, edgeRight, pen);
  }

  function coloArtRender() {
    const { plateW, plateH, pixels, ctx } = coloArt;
    if (!plateW || !plateH || !ctx) return;
    pixels.fill(0);

    // Continuous circular rotation, like the reference scene.
    const angle = coloArt.yaw;
    const cosine = Math.cos(angle);
    const sine = Math.sin(angle);

    // Draft backdrop: the model is only shown before a conversation starts.
    const maxRx = (plateW - 4) * 0.46;
    const maxRy = (plateH - 4) / COLO_ART_SPAN;
    const r = 0.94 * Math.min(maxRx, maxRy);
    const cx = (plateW - 1) * 0.5;
    const cy = (plateH - 1) * 0.54 + 1.45 * (r * COLO_ART_K_TIER);

    const p = {
      w: plateW,
      h: plateH,
      pixels,
      cx,
      rx: r,
      ry: r * COLO_ART_K_RY,
      tier: r * COLO_ART_K_TIER,
      cy,
      cosine,
      sine,
    };

    for (let i = 0; i < 32; i++) {
      const a = ((i + 0.5) * Math.PI) / 16;
      coloArt.bays[i].index = i;
      coloArt.bays[i].depth = Math.cos(a) * sine + Math.sin(a) * cosine;
    }
    coloArt.bays.sort((l, r2) => l.depth - r2.depth);

    coloArtArc(p, 0, Math.PI, 0.16, 0.5, 4, 24);
    coloArtArc(p, Math.PI, 2 * Math.PI, 0.16, 0.5, 4, 24);
    for (let rr = 6; rr <= 8; rr++) {
      coloArtArc(p, 0, Math.PI, 0.16, rr * 0.1, 1, 24);
      coloArtArc(p, Math.PI, 2 * Math.PI, 0.16, rr * 0.1, 1, 24);
    }

    for (let i = 0; i < 32; i++) {
      const n = coloArt.bays[i].index;
      coloArtDrawBay(p, n, coloArtBayTiers(n), coloArt.bays[i].depth < 0 ? 1 : 2);
    }

    ctx.setTransform(coloArt.dpr, 0, 0, coloArt.dpr, 0, 0);
    ctx.clearRect(0, 0, coloArt.vpW, coloArt.vpH);

    const step = coloArt.step;
    const dotSize = step <= 2 ? 1.15 : step <= 3 ? 1.5 : step <= 4 ? 1.8 : 2.2;
    const offset = (step - dotSize) * 0.5;
    const haloSize = dotSize + 2.2;
    const haloOffset = (step - haloSize) * 0.5;
    const { accent, mint } = coloArt.colors;

    // Group coordinates by ink once, then emit each ink layer as a single path
    // fill instead of thousands of individual fillRect calls.
    const buckets: number[][] = [[], [], [], [], []];
    for (let y = 0; y < plateH; y++) {
      const row = y * plateW;
      for (let x = 0; x < plateW; x++) {
        const ink = pixels[row + x];
        if (ink) {
          const arr = buckets[ink];
          arr.push(x, y);
        }
      }
    }

    const paint = (ink: number, color: string, alpha: number, size: number, off: number) => {
      const arr = buckets[ink];
      if (!arr.length) return;
      ctx.fillStyle = color;
      ctx.globalAlpha = alpha;
      ctx.beginPath();
      for (let i = 0; i < arr.length; i += 2) {
        ctx.rect(arr[i] * step + off, arr[i + 1] * step + off, size, size);
      }
      ctx.fill();
    };

    paint(1, accent, 0.26, dotSize, offset);
    paint(4, mint, 0.24, dotSize, offset);
    paint(2, accent, 0.52, dotSize, offset);
    paint(3, accent, 0.12, haloSize, haloOffset);
    paint(3, accent, 0.9, dotSize, offset);
    ctx.globalAlpha = 1;
  }

  function coloArtTick(now: number) {
    coloArt.raf = 0;
    const c = coloArt.canvas;
    if (!c || document.hidden || c.classList.contains("hidden-art")) return;
    if (!coloArt.lastFrame) coloArt.lastFrame = now;
    const elapsed = now - coloArt.lastFrame;
    if (elapsed >= COLO_ART_FRAME_MS) {
      const dt = Math.min(0.08, elapsed / 1000);
      coloArt.lastFrame = now;
      coloArt.yaw += COLO_ART_SPEED * dt;
      coloArtRender();
    }
    coloArt.raf = requestAnimationFrame(coloArtTick);
  }

  function coloArtStart() {
    if (coloArt.raf || coloArt.reduced || document.hidden) return;
    coloArt.lastFrame = performance.now();
    coloArt.raf = requestAnimationFrame(coloArtTick);
  }

  function coloArtStop() {
    if (coloArt.raf) cancelAnimationFrame(coloArt.raf);
    coloArt.raf = 0;
  }

  function updateColosseumArt() {
    const c = coloArt.canvas;
    if (!c) return;
    const inChat = state.view === "chat";
    const hasContent = !!(
      (state.activeSession && state.activeSession.events && state.activeSession.events.length) ||
      state.streamSay ||
      state.streamReasoning ||
      state.liveTools.length
    );
    // The animated model is a new-chat backdrop only; once a conversation
    // starts the composer stays clean and the art is fully hidden.
    const show = inChat && !hasContent;
    const wasVisible = coloArt.visible;
    coloArt.visible = show;
    c.classList.toggle("hidden-art", !show);
    if (show) {
      if (!wasVisible) coloArtResize();
      coloArtStart();
    } else {
      coloArtStop();
    }
  }

  function initColosseumArt() {
    const c = $("colosseum-art");
    if (!c) return;
    coloArt.canvas = c;
    coloArt.ctx = c.getContext("2d", { alpha: true });
    if (!coloArt.ctx) return;
    coloArt.reduced = !!(window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches);
    readColoArtColors();
    if (window.ResizeObserver) {
      new ResizeObserver(() => {
        coloArtResize();
        if (coloArt.reduced) coloArtRender();
      }).observe(c);
    }
    window.addEventListener("resize", () => {
      coloArtResize();
    });
    document.addEventListener("visibilitychange", () => {
      if (document.hidden) coloArtStop();
      else if (!c.classList.contains("hidden-art")) coloArtStart();
    });
    coloArtResize();
    if (coloArt.reduced) coloArtRender();
    updateColosseumArt();
  }
