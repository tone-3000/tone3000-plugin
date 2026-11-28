#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ! -x build/plugin/TONE3000_artefacts/Release/Standalone/TONE3000 ]]; then
    printf '%s\n' 'Build TONE3000_Standalone first; see README.md.' >&2
    exit 1
fi
exec nix-shell shell.nix --run 'exec build/plugin/TONE3000_artefacts/Release/Standalone/TONE3000'
