#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
build_dir="${TRASSA_BUILD_DIR:-build}"
if [[ ! -x "$build_dir/trassa" ]]; then
  printf 'Сначала выполните сборку по README или docker compose -f deploy/docker-compose.yml up --build\n' >&2
  exit 1
fi
exec "$build_dir/trassa" --root "$PWD" --port "${TRASSA_PORT:-8080}"
