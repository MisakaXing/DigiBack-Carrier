#!/bin/sh
set -eu
project_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
export PHASEONE_CLI="${PHASEONE_CLI:-$project_dir/target/release/phaseone}"
viewer_binary="${PHASEONE_VIEWER:-$project_dir/build/qt/phaseone-viewer}"
if [ ! -x "$PHASEONE_CLI" ] || [ ! -x "$viewer_binary" ]; then
    printf '%s\n' 'Set PHASEONE_CLI and PHASEONE_VIEWER to the installed executables.' >&2
    exit 1
fi
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-eglfs}"
export QT_QPA_EGLFS_INTEGRATION="${QT_QPA_EGLFS_INTEGRATION:-eglfs_kms}"
exec "$viewer_binary" "$@"
