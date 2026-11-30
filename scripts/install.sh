#!/bin/sh
# builds cpc and symlinks it onto PATH. run from the project folder. the symlink
# points at ./cpc, so lib/ is found next to the real binary and a rebuild updates
# the installed one.
# usage: sh scripts/install.sh                 (-> /usr/local/bin/cpc, sudo if needed)
#        BIN_DIR=~/.local/bin sh scripts/install.sh
set -e
[ -f main.cpp ] && [ -d lib ] || { echo "run from the project folder: sh scripts/install.sh"; exit 1; }
ROOT="$(pwd)"
BIN_DIR="${BIN_DIR:-/usr/local/bin}"
sh scripts/compile.sh > /dev/null
SUDO=""
mkdir -p "$BIN_DIR" 2> /dev/null || SUDO=sudo
[ -w "$BIN_DIR" ] || SUDO=sudo
$SUDO mkdir -p "$BIN_DIR"
$SUDO ln -sf "$ROOT/cpc" "$BIN_DIR/cpc"
echo "installed $BIN_DIR/cpc -> $ROOT/cpc"
case ":$PATH:" in *":$BIN_DIR:"*) ;; *) echo "note: $BIN_DIR is not on PATH" ;; esac
