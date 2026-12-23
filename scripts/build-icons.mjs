#!/usr/bin/env node
// Rebuild packaging/windows/colosseum.ico from web/mark.svg using headless Chrome/Edge.
// Usage: node scripts/build-icons.mjs
// Produces a multi-resolution PNG-compressed ICO (16, 24, 32, 48, 64, 128, 256 px) with alpha.

import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "..");
const markSvgPath = path.join(repoRoot, "web", "mark.svg");
const outIcoPath = path.join(repoRoot, "packaging", "windows", "colosseum.ico");
const sizes = [16, 24, 32, 48, 64, 128, 256];

function findBrowser() {
  const candidates = [
    process.env.CHROME,
    process.env.EDGE,
    "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
    "C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe",
    "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
    "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe",
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
    "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
    "/usr/bin/google-chrome",
    "/usr/bin/chromium",
    "/usr/bin/chromium-browser",
    "/usr/bin/microsoft-edge",
  ].filter(Boolean);
  for (const p of candidates) {
    if (fs.existsSync(p)) return p;
  }
  throw new Error("No Chrome/Chromium/Edge binary found. Set CHROME=/path/to/chrome.");
}

function buildIco(pngBuffers) {
  const count = pngBuffers.length;
  const headerSize = 6 + count * 16;
  const header = Buffer.alloc(headerSize);
  header.writeUInt16LE(0, 0); // reserved
  header.writeUInt16LE(1, 2); // type: 1 = icon
  header.writeUInt16LE(count, 4);

  let offset = headerSize;
  for (let i = 0; i < count; i++) {
    const { size, data } = pngBuffers[i];
    const entry = 6 + i * 16;
    header.writeUInt8(size >= 256 ? 0 : size, entry + 0);
    header.writeUInt8(size >= 256 ? 0 : size, entry + 1);
    header.writeUInt8(0, entry + 2); // color palette
    header.writeUInt8(0, entry + 3); // reserved
    header.writeUInt16LE(1, entry + 4); // planes
    header.writeUInt16LE(32, entry + 6); // bpp
    header.writeUInt32LE(data.length, entry + 8);
    header.writeUInt32LE(offset, entry + 12);
    offset += data.length;
  }
  return Buffer.concat([header, ...pngBuffers.map((p) => p.data)]);
}

const browser = findBrowser();
let svg = fs.readFileSync(markSvgPath, "utf8");
// Use a neutral solid outer rim so Windows icons look crisp on both light Explorer and dark Taskbar.
svg = svg.replace(/<style>[\s\S]*?<\/style>/, "");
svg = svg.replace(
  /<rect class="rim"([^/]*)\/>/,
  (_, attrs) => `<rect${attrs.replace(/\sstroke="[^"]*"/, "")} stroke="#4A4A4A"/>`
);

const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "colosseum-icons-"));
const frames = [];
try {
  for (const size of sizes) {
    const sizedSvg = svg
      .replace(/width="500"/, `width="${size}"`)
      .replace(/height="500"/, `height="${size}"`);
    const html = `<!doctype html><html><head><style>html,body{margin:0;padding:0;background:transparent;overflow:hidden;width:${size}px;height:${size}px;}svg{display:block;width:${size}px;height:${size}px;}</style></head><body>${sizedSvg}</body></html>`;
    const htmlPath = path.join(tmpDir, `icon-${size}.html`);
    const pngPath = path.join(tmpDir, `icon-${size}.png`);
    fs.writeFileSync(htmlPath, html, "utf8");

    execFileSync(
      browser,
      [
        "--headless=new",
        "--disable-gpu",
        "--hide-scrollbars",
        "--force-device-scale-factor=1",
        "--default-background-color=00000000",
        `--window-size=${size},${size}`,
        `--screenshot=${pngPath}`,
        `file:///${htmlPath.replace(/\\/g, "/")}`,
      ],
      { stdio: "pipe" }
    );
    const data = fs.readFileSync(pngPath);
    if (data.length < 100 || data[0] !== 0x89 || data[1] !== 0x50) {
      throw new Error(`Invalid PNG generated for ${size}px`);
    }
    frames.push({ size, data });
  }
  const ico = buildIco(frames);
  fs.mkdirSync(path.dirname(outIcoPath), { recursive: true });
  fs.writeFileSync(outIcoPath, ico);
  console.log(
    `Wrote ${path.relative(repoRoot, outIcoPath)} (${ico.length} bytes, sizes: ${sizes.join(", ")})`
  );
} finally {
  fs.rmSync(tmpDir, { recursive: true, force: true });
}
