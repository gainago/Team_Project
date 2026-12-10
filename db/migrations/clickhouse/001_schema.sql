CREATE DATABASE IF NOT EXISTS trassa ON CLUSTER trassa;
CREATE TABLE IF NOT EXISTS trassa.obs_local ON CLUSTER trassa (
  obs_id UInt64, entity_id UInt64, source_id UInt32, ts DateTime64(3,'UTC'),
  lat Float64, lon Float64, accuracy_m Float32, geom_kind Enum8('point'=0,'zone'=1),
  edge_id UInt64, edge_weight Float32, h3_r9 UInt64, h3_r7 UInt64, confidence Float32
) ENGINE=ReplicatedReplacingMergeTree('/clickhouse/tables/{shard}/obs','{replica}')
PARTITION BY toYYYYMMDD(ts) ORDER BY (h3_r9,edge_id,ts,obs_id)
TTL toDateTime(ts)+INTERVAL 90 DAY;
CREATE TABLE IF NOT EXISTS trassa.obs ON CLUSTER trassa AS trassa.obs_local ENGINE=Distributed(trassa,trassa,obs_local,cityHash64(h3_r7));
CREATE TABLE IF NOT EXISTS trassa.edge_5m_local ON CLUSTER trassa (
  edge_id UInt64,h3_r7 UInt64,bucket DateTime,source_id UInt32,
  uniq_entities AggregateFunction(uniqCombined,UInt64),hits SimpleAggregateFunction(sum,UInt64)
) ENGINE=ReplicatedAggregatingMergeTree('/clickhouse/tables/{shard}/edge5m','{replica}')
PARTITION BY toYYYYMM(bucket) ORDER BY (h3_r7,edge_id,bucket,source_id)
TTL bucket+INTERVAL 1 YEAR;
CREATE TABLE IF NOT EXISTS trassa.edge_5m ON CLUSTER trassa AS trassa.edge_5m_local ENGINE=Distributed(trassa,trassa,edge_5m_local,cityHash64(h3_r7));
-- ReplacingMergeTree does not deduplicate rows before an incremental materialized
-- view. Refresh this view from FINAL to avoid duplicate hits on replay.
CREATE MATERIALIZED VIEW IF NOT EXISTS trassa.edge_5m_mv ON CLUSTER trassa
REFRESH EVERY 1 MINUTE TO trassa.edge_5m_local AS
SELECT edge_id,h3_r7,toStartOfFiveMinutes(ts) AS bucket,source_id,
uniqCombinedState(entity_id) AS uniq_entities,count() AS hits
FROM trassa.obs_local FINAL WHERE edge_weight>=0.5
GROUP BY edge_id,h3_r7,bucket,source_id;
