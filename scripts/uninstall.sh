#!/bin/sh
# Colosseum (colo) per-user uninstaller for Linux and macOS.
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/pka-human/Colosseum/main/scripts/uninstall.sh | sh
#   curl -fsSL https://raw.githubusercontent.com/pka-human/Colosseum/main/scripts/uninstall.sh | sh -s -- --purge

set -eu

INSTALL_DIR="${COLOSSEUM_INSTALL_DIR:-$HOME/.local/lib/colosseum}"
SERVER_INSTALL_DIR="${COLOSSEUM_SERVER_INSTALL_DIR:-$HOME/.local/lib/colosseum-server}"
BIN_DIR="${COLOSSEUM_BIN_DIR:-$HOME/.local/bin}"
PURGE=0
SERVER_ONLY=0

while [ $# -gt 0 ]; do
  case "$1" in
    --server|--server-only)
      SERVER_ONLY=1
      ;;
    --dir)
      shift
      INSTALL_DIR="${1:-}"
      ;;
    --bin-dir)
      shift
      BIN_DIR="${1:-}"
      ;;
    --purge|--remove-data)
      PURGE=1
      ;;
    --help|-h)
      cat <<'EOF'
Colosseum uninstaller for Linux and macOS

Options:
  --server           Uninstall only the lightweight server-only build (colo-server)
  --dir <path>       Install directory to remove (default: ~/.local/lib/colosseum)
  --bin-dir <path>   Bin directory containing launcher (default: ~/.local/bin)
  --purge            Also remove saved settings, providers, sessions, packs & themes
EOF
      exit 0
      ;;
    *)
      printf 'Unknown option: %s\n' "$1" >&2
      exit 2
      ;;
  esac
  shift
done

say() { printf '==> %s\n' "$*"; }

if [ "$SERVER_ONLY" != "1" ]; then
  LAUNCHER="${BIN_DIR}/colo"
  if [ -L "$LAUNCHER" ] || [ -f "$LAUNCHER" ]; then
    rm -f "$LAUNCHER"
    say "Removed launcher ${LAUNCHER}"
  fi
  if [ -d "$INSTALL_DIR" ]; then
    rm -rf "$INSTALL_DIR"
    say "Removed runtime directory ${INSTALL_DIR}"
  fi
fi

SRV_LAUNCHER="${BIN_DIR}/colo-server"
if [ -L "$SRV_LAUNCHER" ] || [ -f "$SRV_LAUNCHER" ]; then
  rm -f "$SRV_LAUNCHER"
  say "Removed launcher ${SRV_LAUNCHER}"
fi
if [ -d "$SERVER_INSTALL_DIR" ]; then
  rm -rf "$SERVER_INSTALL_DIR"
  say "Removed runtime directory ${SERVER_INSTALL_DIR}"
fi

clean_rc() {
  rc="$1"
  [ -f "$rc" ] || return 0
  if grep -F "# Colosseum" "$rc" >/dev/null 2>&1; then
    tmp="${rc}.colo-uninstall.$$"
    grep -vF "# Colosseum" "$rc" > "$tmp" || true
    mv "$tmp" "$rc"
    say "Cleaned PATH entry from ${rc}"
  fi
}

clean_rc "$HOME/.zshrc"
clean_rc "$HOME/.bashrc"
clean_rc "$HOME/.bash_profile"
clean_rc "$HOME/.profile"
clean_rc "${XDG_CONFIG_HOME:-$HOME/.config}/fish/config.fish"

if [ "$PURGE" = "1" ]; then
  for d in \
    "${XDG_CONFIG_HOME:-$HOME/.config}/colosseum" \
    "${XDG_STATE_HOME:-$HOME/.local/state}/colosseum" \
    "${XDG_DATA_HOME:-$HOME/.local/share}/colosseum" \
    "${XDG_CACHE_HOME:-$HOME/.cache}/colosseum" \
    "$HOME/Library/Application Support/colosseum" \
    "$HOME/Library/Preferences/colosseum" \
    "$HOME/Library/Caches/colosseum"
  do
    if [ -d "$d" ]; then
      rm -rf "$d"
      say "Purged data directory ${d}"
    fi
  done
else
  say "Settings and sessions preserved (pass --purge to remove them too)."
fi

say "Colosseum uninstalled."
