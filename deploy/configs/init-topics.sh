#!/usr/bin/env bash
set -euo pipefail
for item in raw.cell:6 raw.files:3 obs.unified:12 obs.enriched:12 obs.rejected:3 id.links:6; do
  topic=${item%:*}
  partitions=${item#*:}
  /opt/kafka/bin/kafka-topics.sh --bootstrap-server kafka-1:9092 --create --if-not-exists --topic "$topic" --partitions "$partitions" --replication-factor 3 --config min.insync.replicas=2
  if [[ "$topic" = id.links ]]; then
    /opt/kafka/bin/kafka-configs.sh --bootstrap-server kafka-1:9092 --entity-type topics --entity-name "$topic" --alter --add-config cleanup.policy=compact
  fi
done
