#!/bin/sh
set -eu
project_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
exec python3 "$project_dir/tools/arm_viewer_launcher.py" "$project_dir/build/qt/phaseone-viewer" "$@"
