#!/usr/bin/env bash
# Initialize git submodules from the repository root, even when the caller’s
# working directory is elsewhere. Concurrent callers serialize on a lock file
# under .git so install and build scripts cannot race the same checkout.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$root"

case "${ENABLE_WARP:-ON}" in
  OFF) exit 0 ;;
  ON) ;;
  *) echo "error: ENABLE_WARP must be ON or OFF" >&2; exit 1 ;;
esac

lock_file="$(git rev-parse --git-path submodule-update.lock)"
exec 9>"${lock_file}"
if ! flock -w 120 9; then
  echo "error: timed out waiting for submodule update lock (${lock_file})" >&2
  exit 1
fi

git submodule update --init --recursive
