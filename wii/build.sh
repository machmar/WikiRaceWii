#!/bin/sh
# Builds boot.dol. Run it inside devkitPro's environment; workflows.md says how.
set -e
export DEVKITPRO=/opt/devkitpro DEVKITPPC=/opt/devkitpro/devkitPPC
export PATH="$DEVKITPRO/tools/bin:$PATH"
cd "$(dirname "$0")"
make "$@"
