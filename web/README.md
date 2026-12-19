# Colosseum Web UI

Single-page UI embedded into the `colo` binary at build time.

- `index.html`, `styles.css`, `mark.svg` are served as-is.
- `src/*.ts` are the source parts of the client, numbered in load order.
- `app.js` is **generated** and committed: CMake embeds it, so production builds never need Node.

## Editing

```sh
cd web
npm install
npm run build   # type-check with tsc, then emit app.js with esbuild
```

`npm run check` type-checks without writing `app.js`.

The parts are plain scripts that share one scope (no imports): the build
concatenates them in file-name order inside one IIFE. Keep the numeric prefix
when adding a file so it lands in the right place.
