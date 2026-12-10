CREATE TABLE IF NOT EXISTS passes (pass_id BIGSERIAL PRIMARY KEY, cam_code TEXT, plate TEXT, ts_local TIMESTAMP, direction SMALLINT, speed_kmh REAL);
