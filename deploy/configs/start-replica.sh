#!/usr/bin/env bash
set -euo pipefail
export PGDATA=${PGDATA:-/var/lib/postgresql/data}
mkdir -p "$PGDATA"
chown postgres:postgres "$PGDATA"
if [[ ! -s "$PGDATA/PG_VERSION" ]]; then
  gosu postgres pg_basebackup -h pg-primary -U replicator -D "$PGDATA" -Fp -Xs -P -R
fi
exec /usr/local/bin/docker-entrypoint.sh postgres -c hot_standby=on
