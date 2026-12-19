# Colosseum Web UI

Single-page UI embedded into the `colo` binary at build time.

- `index.html`, `styles.css`, `mark.svg` are served as-is.
- `src/app.ts` is the source of `app.js`.
- `app.js` is **generated** and committed: CMake embeds it, so production builds never need Node.

## Editing

```sh
cd web
npm install
npm run build   # type-check with tsc, then emit app.js with esbuild
```

`npm run check` type-checks without writing `app.js`.
