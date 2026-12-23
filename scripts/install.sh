#!/bin/sh
# Colosseum (colo) per-user installer for Linux and macOS.
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/pka-human/Colosseum/main/scripts/install.sh | sh
#   curl -fsSL https://raw.githubusercontent.com/pka-human/Colosseum/main/scripts/install.sh | sh -s -- --version v1.5.0
#
# Environment overrides:
#   COLOSSEUM_VERSION      Tag to install (default: latest GitHub release)
#   COLOSSEUM_INSTALL_DIR  Install directory (default: $HOME/.local/lib/colosseum)
#   COLOSSEUM_BIN_DIR      Launcher bin dir  (default: $HOME/.local/bin)
#   COLOSSEUM_NO_PATH      Set to 1 to skip editing shell rc files

set -eu

REPO="pka-human/Colosseum"
VERSION="${COLOSSEUM_VERSION:-}"
INSTALL_DIR="${COLOSSEUM_INSTALL_DIR:-$HOME/.local/lib/colosseum}"
BIN_DIR="${COLOSSEUM_BIN_DIR:-$HOME/.local/bin}"
NO_PATH="${COLOSSEUM_NO_PATH:-0}"

SERVER_ONLY="${COLOSSEUM_SERVER_ONLY:-0}"
DIR_EXPLICIT=0

while [ $# -gt 0 ]; do
  case "$1" in
    --server|--server-only)
      SERVER_ONLY=1
      ;;
    --version|-v)
      shift
      VERSION="${1:-}"
      ;;
    --dir)
      shift
      INSTALL_DIR="${1:-}"
      DIR_EXPLICIT=1
      ;;
    --bin-dir)
      shift
      BIN_DIR="${1:-}"
      ;;
    --no-path)
      NO_PATH=1
      ;;
    --help|-h)
      cat <<'EOF'
Colosseum installer for Linux and macOS (per-user, no sudo required)

Options:
  --server          Install lightweight headless server-only build (colo-server, no WebUI/TUI)
  --version <tag>   Install a specific release tag (e.g. v1.6.4)
  --dir <path>      Install runtime files here (default: ~/.local/lib/colosseum)
  --bin-dir <path>  Place launcher here (default: ~/.local/bin)
  --no-path         Do not modify shell profile files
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

if [ -t 1 ] && [ -z "${NO_COLOR:-}" ] && [ "${TERM:-}" != "dumb" ]; then
  C_ACCENT="$(printf '\033[38;5;223m')"
  C_BOLD="$(printf '\033[1;97m')"
  C_DIM="$(printf '\033[38;5;245m')"
  C_OK="$(printf '\033[38;5;158m')"
  C_ERR="$(printf '\033[1;31m')"
  C_RST="$(printf '\033[0m')"
else
  C_ACCENT=""
  C_BOLD=""
  C_DIM=""
  C_OK=""
  C_ERR=""
  C_RST=""
fi

print_banner() {
  # Pure full-block glyphs (U+2588) avoid opaque black half-block artifacts on transparent terminals.
  printf '\n'
  printf '  %s    █████████%s\n'                                                                "$C_ACCENT" "$C_RST"
  printf '  %s  ██         █%s\n'                                                              "$C_ACCENT" "$C_RST"
  printf '  %s  ██  ██████%s     %sColosseum%s\n'                                              "$C_ACCENT" "$C_RST" "$C_BOLD" "$C_RST"
  printf '  %s  ██  ██    ██%s   %sAI Agent Harness · Linux & macOS Installer%s\n'             "$C_ACCENT" "$C_RST" "$C_DIM"  "$C_RST"
  printf '  %s  ██  ██████%s\n'                                                                "$C_ACCENT" "$C_RST"
  printf '  %s  ██         █%s\n'                                                              "$C_ACCENT" "$C_RST"
  printf '  %s    █████████%s\n'                                                                "$C_ACCENT" "$C_RST"
  printf '\n'
}

say() { printf '%s==>%s %s\n' "$C_ACCENT" "$C_RST" "$*"; }
err() { printf '%sError:%s %s\n' "$C_ERR" "$C_RST" "$*" >&2; exit 1; }

print_banner

need_cmd() {
  command -v "$1" >/dev/null 2>&1 || err "Required command not found: $1"
}

fetch_text() {
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL -H "User-Agent: Colosseum-Installer" "$1"
  elif command -v wget >/dev/null 2>&1; then
    wget -qO- --header="User-Agent: Colosseum-Installer" "$1"
  else
    err "Neither curl nor wget is installed."
  fi
}

download_file() {
  url="$1"
  dst="$2"
  if command -v curl >/dev/null 2>&1; then
    curl -fSL --progress-bar -H "User-Agent: Colosseum-Installer" -o "$dst" "$url"
  elif command -v wget >/dev/null 2>&1; then
    wget -q --show-progress --header="User-Agent: Colosseum-Installer" -O "$dst" "$url" \
      || wget -q --header="User-Agent: Colosseum-Installer" -O "$dst" "$url"
  else
    err "Neither curl nor wget is installed."
  fi
}

need_cmd uname
need_cmd tar
need_cmd mktemp

OS_RAW="$(uname -s)"
case "$OS_RAW" in
  Linux)  OS="linux" ;;
  Darwin) OS="macos" ;;
  *)      err "Unsupported operating system: $OS_RAW (this script supports Linux and macOS)." ;;
esac

ARCH_RAW="$(uname -m)"
case "$ARCH_RAW" in
  x86_64|amd64)   ARCH="x64" ;;
  arm64|aarch64)  ARCH="arm64" ;;
  *)              err "Unsupported CPU architecture: $ARCH_RAW" ;;
esac

TARGET="${OS}-${ARCH}"
if [ "$TARGET" = "macos-x64" ]; then
  say "Note: Intel macOS builds are no longer published for new releases."
  say "Use --version v1.6.10 (or older), or build from source."
fi

if [ -z "$VERSION" ]; then
  say "Resolving latest Colosseum release..."
  VERSION="$(fetch_text "https://api.github.com/repos/${REPO}/releases/latest" 2>/dev/null \
    | sed -n 's/.*"tag_name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' | head -n 1 || true)"
  if [ -z "$VERSION" ] && command -v curl >/dev/null 2>&1; then
    # Fallback via HTTP redirect header (avoids GitHub API rate limits)
    VERSION="$(curl -fsSI "https://github.com/${REPO}/releases/latest" 2>/dev/null \
      | sed -n 's/^[Ll]ocation:.*\/tag\/\([^[:space:]\r]*\).*/\1/p' | head -n 1 || true)"
  fi
  [ -n "$VERSION" ] || err "Could not determine latest release tag from GitHub."
fi

case "$VERSION" in
  v*) TAG="$VERSION" ;;
  *)  TAG="v$VERSION" ;;
esac

if [ "$SERVER_ONLY" = "1" ]; then
  BIN_NAME="colo-server"
  ARCHIVE_PREFIX="colosseum-server"
  if [ "$DIR_EXPLICIT" = "0" ] && [ -z "${COLOSSEUM_INSTALL_DIR:-}" ]; then
    INSTALL_DIR="${COLOSSEUM_SERVER_INSTALL_DIR:-$HOME/.local/lib/colosseum-server}"
  fi
else
  BIN_NAME="colo"
  ARCHIVE_PREFIX="colosseum"
fi

ARCHIVE="${ARCHIVE_PREFIX}-${TAG}-${TARGET}.tar.gz"
BASE_URL="https://github.com/${REPO}/releases/download/${TAG}"
ARCHIVE_URL="${BASE_URL}/${ARCHIVE}"
SUMS_URL="${BASE_URL}/SHA256SUMS.txt"

TMPDIR_WORK="$(mktemp -d "${TMPDIR:-/tmp}/colosseum-install.XXXXXX")"
cleanup() { rm -rf "$TMPDIR_WORK"; }
trap cleanup EXIT INT TERM

say "Downloading ${ARCHIVE_PREFIX} ${TAG} (${TARGET})..."
download_file "$ARCHIVE_URL" "${TMPDIR_WORK}/${ARCHIVE}"

# Verify SHA-256 checksum if SHA256SUMS.txt is published with the release
if fetch_text "$SUMS_URL" > "${TMPDIR_WORK}/SHA256SUMS.txt" 2>/dev/null; then
  EXPECTED="$(awk -v f="$ARCHIVE" '$2 == f || $2 == ("*" f) { print $1; exit }' "${TMPDIR_WORK}/SHA256SUMS.txt")"
  if [ -n "$EXPECTED" ]; then
    ACTUAL=""
    if command -v sha256sum >/dev/null 2>&1; then
      ACTUAL="$(sha256sum "${TMPDIR_WORK}/${ARCHIVE}" | awk '{print $1}')"
    elif command -v shasum >/dev/null 2>&1; then
      ACTUAL="$(shasum -a 256 "${TMPDIR_WORK}/${ARCHIVE}" | awk '{print $1}')"
    fi
    if [ -n "$ACTUAL" ]; then
      if [ "$ACTUAL" != "$EXPECTED" ]; then
        err "SHA-256 checksum mismatch for ${ARCHIVE} (expected ${EXPECTED}, got ${ACTUAL})."
      fi
      say "SHA-256 checksum verified."
    fi
  fi
fi

say "Extracting archive..."
STAGE="${TMPDIR_WORK}/extract"
mkdir -p "$STAGE"
tar -xzf "${TMPDIR_WORK}/${ARCHIVE}" -C "$STAGE"

SRC_ROOT="${STAGE}/${ARCHIVE_PREFIX}-${TAG}-${TARGET}"
if [ ! -f "${SRC_ROOT}/${BIN_NAME}" ]; then
  # Fallback: locate binary inside extracted tree
  FOUND_BIN="$(find "$STAGE" -maxdepth 3 -type f -name "$BIN_NAME" | head -n 1 || true)"
  [ -n "$FOUND_BIN" ] || err "Downloaded archive did not contain the '${BIN_NAME}' binary."
  SRC_ROOT="$(dirname "$FOUND_BIN")"
fi

chmod +x "${SRC_ROOT}/${BIN_NAME}"

if [ "$OS" = "macos" ] && command -v xattr >/dev/null 2>&1; then
  xattr -dr com.apple.quarantine "$SRC_ROOT" 2>/dev/null || true
fi

# Atomic swap into INSTALL_DIR so an existing installation is cleanly updated.
mkdir -p "$(dirname "$INSTALL_DIR")"
NEW_DIR="${INSTALL_DIR}.new.$$"
OLD_DIR="${INSTALL_DIR}.old.$$"
rm -rf "$NEW_DIR" "$OLD_DIR"
cp -R "$SRC_ROOT" "$NEW_DIR"
chmod +x "${NEW_DIR}/${BIN_NAME}"

# Save a local copy of the uninstaller inside INSTALL_DIR for convenience
if fetch_text "https://raw.githubusercontent.com/${REPO}/main/scripts/uninstall.sh" > "${NEW_DIR}/uninstall.sh" 2>/dev/null; then
  chmod +x "${NEW_DIR}/uninstall.sh"
fi

if [ -e "$INSTALL_DIR" ]; then
  mv "$INSTALL_DIR" "$OLD_DIR"
fi
mv "$NEW_DIR" "$INSTALL_DIR"
rm -rf "$OLD_DIR"

# Install launcher shim in BIN_DIR so $ORIGIN (Linux) and @executable_path/lib (macOS) always resolve cleanly.
mkdir -p "$BIN_DIR"
LAUNCHER="${BIN_DIR}/${BIN_NAME}"
cat > "$LAUNCHER" <<EOF
#!/bin/sh
# Colosseum launcher
exec "${INSTALL_DIR}/${BIN_NAME}" "\$@"
EOF
chmod +x "$LAUNCHER"

# Add BIN_DIR to user shell PATH if needed
add_path_line() {
  rc="$1"
  line="$2"
  [ -n "$rc" ] || return 0
  if [ -f "$rc" ] && grep -F "# Colosseum" "$rc" >/dev/null 2>&1; then
    return 0
  fi
  mkdir -p "$(dirname "$rc")"
  printf '\n%s # Colosseum\n' "$line" >> "$rc"
  say "Added ${BIN_DIR} to PATH in ${rc}"
}

PATH_UPDATED=0
if [ "$NO_PATH" != "1" ]; then
  case ":${PATH}:" in
    *":${BIN_DIR}:"*) ;;
    *)
      SHELL_NAME="$(basename "${SHELL:-sh}")"
      case "$SHELL_NAME" in
        zsh)
          add_path_line "$HOME/.zshrc" "export PATH=\"${BIN_DIR}:\$PATH\""
          PATH_UPDATED=1
          ;;
        bash)
          if [ "$OS" = "macos" ] && [ -f "$HOME/.bash_profile" ]; then
            add_path_line "$HOME/.bash_profile" "export PATH=\"${BIN_DIR}:\$PATH\""
          else
            add_path_line "$HOME/.bashrc" "export PATH=\"${BIN_DIR}:\$PATH\""
          fi
          PATH_UPDATED=1
          ;;
        fish)
          add_path_line "${XDG_CONFIG_HOME:-$HOME/.config}/fish/config.fish" "fish_add_path \"${BIN_DIR}\""
          PATH_UPDATED=1
          ;;
        *)
          add_path_line "$HOME/.profile" "export PATH=\"${BIN_DIR}:\$PATH\""
          PATH_UPDATED=1
          ;;
      esac
      ;;
  esac
fi

if ! VER_OUT="$("${INSTALL_DIR}/${BIN_NAME}" --version 2>&1)"; then
  err "Installed binary failed to start: ${VER_OUT}"
fi
printf '\n'
printf '%s✓ Installed%s %s%s%s\n' "$C_OK" "$C_RST" "$C_BOLD" "$VER_OUT" "$C_RST"
printf '  %sRuntime:%s  %s\n' "$C_DIM" "$C_RST" "$INSTALL_DIR"
printf '  %sCommand:%s  %s\n' "$C_DIM" "$C_RST" "$LAUNCHER"
if [ "$PATH_UPDATED" = "1" ]; then
  printf '\nRestart your shell or run:\n  %sexport PATH="%s:$PATH"%s\n' "$C_BOLD" "$BIN_DIR" "$C_RST"
fi
printf '\n%sRun:%s\n' "$C_DIM" "$C_RST"
if [ "$SERVER_ONLY" = "1" ]; then
  printf '  %scolo-server --host 0.0.0.0 --port 4096 --access-key secret%s\n' "$C_BOLD" "$C_RST"
  printf '  %scolo-server --persona <name> --port 8080 --no-auth%s\n' "$C_BOLD" "$C_RST"
  printf '  %scolo-server update%s\n' "$C_BOLD" "$C_RST"
else
  printf '  %scolo%s            %s# Native terminal TUI%s\n' "$C_BOLD" "$C_RST" "$C_DIM" "$C_RST"
  printf '  %scolo web%s        %s# Local Web UI (http://127.0.0.1:4096)%s\n' "$C_BOLD" "$C_RST" "$C_DIM" "$C_RST"
  printf '  %scolo update%s     %s# Check and install updates%s\n' "$C_BOLD" "$C_RST" "$C_DIM" "$C_RST"
fi
