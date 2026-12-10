CREATE SCHEMA IF NOT EXISTS staging;

CREATE TABLE IF NOT EXISTS staging.dataset_run (
    run_id BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    fingerprint TEXT NOT NULL,
    config JSONB NOT NULL,
    observation_count BIGINT NOT NULL CHECK (observation_count >= 0),
    created_at TIMESTAMPTZ NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS staging.native_export (
    run_id BIGINT NOT NULL REFERENCES staging.dataset_run ON DELETE CASCADE,
    source_id SMALLINT NOT NULL CHECK (source_id BETWEEN 1 AND 6),
    filename TEXT NOT NULL,
    mime TEXT NOT NULL,
    body TEXT NOT NULL,
    PRIMARY KEY (run_id, source_id)
);

CREATE TABLE IF NOT EXISTS staging.normalized_observation (
    run_id BIGINT NOT NULL REFERENCES staging.dataset_run ON DELETE CASCADE,
    obs_id NUMERIC(20, 0) NOT NULL,
    source_id SMALLINT NOT NULL CHECK (source_id BETWEEN 1 AND 6),
    ts_ms BIGINT NOT NULL,
    payload JSONB NOT NULL,
    PRIMARY KEY (run_id, obs_id)
);

CREATE INDEX IF NOT EXISTS normalized_observation_source_time
    ON staging.normalized_observation (run_id, source_id, ts_ms);
