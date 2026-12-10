CREATE KEYSPACE IF NOT EXISTS trassa WITH replication = {'class':'NetworkTopologyStrategy','datacenter1':3};
CREATE TABLE IF NOT EXISTS trassa.obs_by_entity (
  entity_id bigint, day date, ts timestamp, obs_id bigint,
  source_id int, lat double, lon double, accuracy_m float,
  geom_kind tinyint, zone_id int, confidence float,
  edge_candidates list<bigint>, meta text,
  PRIMARY KEY ((entity_id,day),ts,obs_id)
) WITH CLUSTERING ORDER BY (ts ASC,obs_id ASC) AND default_time_to_live=7776000;
CREATE TABLE IF NOT EXISTS trassa.id_lookup (id_type tinyint, ext_id text, entity_id bigint, PRIMARY KEY ((id_type,ext_id)));
