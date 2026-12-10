CREATE EXTENSION IF NOT EXISTS postgis;
CREATE EXTENSION IF NOT EXISTS ltree;
CREATE SCHEMA IF NOT EXISTS gis;
CREATE SCHEMA IF NOT EXISTS meta;
CREATE SCHEMA IF NOT EXISTS staging;
CREATE SCHEMA IF NOT EXISTS ground_truth;
CREATE TABLE IF NOT EXISTS gis.node (node_id BIGINT PRIMARY KEY, geom geometry(Point,4326), partition_id SMALLINT, is_boundary BOOLEAN DEFAULT false);
CREATE TABLE IF NOT EXISTS gis.edge (edge_id BIGINT PRIMARY KEY, src BIGINT REFERENCES gis.node, dst BIGINT REFERENCES gis.node, osm_way_id BIGINT, road_class SMALLINT, length_m REAL, maxspeed_kmh REAL, oneway BOOLEAN, name TEXT, geom geometry(LineString,4326), h3_r9 BIGINT, partition_id SMALLINT);
CREATE INDEX IF NOT EXISTS edge_geom_idx ON gis.edge USING GIST (geom);
CREATE TABLE IF NOT EXISTS gis.speed_profile (profile_id SMALLINT, road_class SMALLINT, factor REAL, PRIMARY KEY (profile_id, road_class));
CREATE TABLE IF NOT EXISTS gis.poi (poi_id BIGSERIAL PRIMARY KEY, src TEXT, src_id TEXT, rubric TEXT, name TEXT, geom geometry(Point,4326), nearest_edge BIGINT, UNIQUE (src, src_id));
CREATE TABLE IF NOT EXISTS gis.area (area_id SERIAL PRIMARY KEY, kind TEXT, name TEXT, geom geometry(MultiPolygon,4326));
CREATE TABLE IF NOT EXISTS meta.node (node_id SERIAL PRIMARY KEY, parent_id INT REFERENCES meta.node, kind TEXT CHECK (kind IN ('org','site','device','channel')), name TEXT, path ltree, geom geometry(Geometry,4326), attrs JSONB DEFAULT '{}');
CREATE INDEX IF NOT EXISTS node_path_idx ON meta.node USING GIST (path);
CREATE TABLE IF NOT EXISTS meta.source (source_id SERIAL PRIMARY KEY, code TEXT UNIQUE, source_type TEXT, format TEXT, tz TEXT, poll_period_s INT, node_id INT REFERENCES meta.node);
CREATE TABLE IF NOT EXISTS meta.observer_param (node_id INT REFERENCES meta.node, kind TEXT CHECK (kind IN ('true','passport')), p_detect REAL, sigma_pos_m REAL, sigma_t_s REAL, clock_skew_s REAL, id_error_rate REAL, latency_s REAL, coverage geometry, PRIMARY KEY (node_id,kind));
CREATE TABLE IF NOT EXISTS meta.mapping (mapping_id SERIAL PRIMARY KEY, source_type TEXT, version INT, active BOOLEAN, UNIQUE (source_type,version));
CREATE TABLE IF NOT EXISTS meta.mapping_rule (mapping_id INT REFERENCES meta.mapping, ord INT, target_field TEXT, source_path TEXT, transforms JSONB, PRIMARY KEY (mapping_id,ord));
CREATE TABLE IF NOT EXISTS meta.id_link (a_type SMALLINT, a_id TEXT, b_type SMALLINT, b_id TEXT, weight REAL, origin TEXT, PRIMARY KEY (a_type,a_id,b_type,b_id));
CREATE TABLE IF NOT EXISTS meta.entity_map (id_type SMALLINT, ext_id TEXT, entity_id BIGINT, confidence REAL, PRIMARY KEY (id_type,ext_id));
CREATE TABLE IF NOT EXISTS meta.audit (ts TIMESTAMPTZ DEFAULT now(), user_name TEXT, role TEXT, action TEXT, entity_id BIGINT, reason TEXT, params JSONB);
CREATE TABLE IF NOT EXISTS staging.flight (flight_id BIGSERIAL PRIMARY KEY, flight TEXT, airport TEXT, gate TEXT, boarding_time TIMESTAMPTZ);
CREATE TABLE IF NOT EXISTS staging.boarding (boarding_id BIGSERIAL PRIMARY KEY, flight_id BIGINT REFERENCES staging.flight, doc_hash TEXT, seat TEXT, status TEXT);
CREATE TABLE IF NOT EXISTS ground_truth.trace (agent_id BIGINT, edge_id BIGINT, t_in TIMESTAMPTZ, t_out TIMESTAMPTZ, PRIMARY KEY (agent_id,edge_id,t_in));
CREATE TABLE IF NOT EXISTS ground_truth.edge_count (edge_id BIGINT, bucket TIMESTAMPTZ, people BIGINT, PRIMARY KEY(edge_id,bucket));
CREATE OR REPLACE FUNCTION staging.load_flight(doc JSONB) RETURNS void AS $$
DECLARE fid BIGINT;
BEGIN
  INSERT INTO staging.flight(flight,airport,gate,boarding_time) VALUES (doc->>'flight',doc->>'airport',doc->>'gate',(doc->>'boarding_time')::timestamptz) RETURNING flight_id INTO fid;
  INSERT INTO staging.boarding(flight_id,doc_hash,seat,status) SELECT fid,p.doc_hash,p.seat,p.status FROM jsonb_to_recordset(doc->'passengers') AS p(doc_hash TEXT,seat TEXT,status TEXT);
END $$ LANGUAGE plpgsql;
-- Hierarchy traversal is independent of depth.
CREATE OR REPLACE FUNCTION meta.channels(root_id INT) RETURNS SETOF meta.node AS $$
WITH RECURSIVE sub AS (SELECT * FROM meta.node WHERE node_id=root_id UNION ALL SELECT n.* FROM meta.node n JOIN sub s ON n.parent_id=s.node_id)
SELECT * FROM sub WHERE kind='channel';
$$ LANGUAGE sql STABLE;
-- Public application roles cannot read ground truth or true sensor parameters.
REVOKE ALL ON SCHEMA ground_truth FROM PUBLIC;
REVOKE ALL ON ALL TABLES IN SCHEMA ground_truth FROM PUBLIC;
