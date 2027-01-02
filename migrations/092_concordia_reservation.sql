-- A single statement keeps the reservation and collision check atomic in the migration runner.
DO $migration$
BEGIN
    LOCK TABLE managed_projects IN SHARE ROW EXCLUSIVE MODE;

    CREATE OR REPLACE FUNCTION cr_concordia_reserved_key(project_key text) RETURNS boolean
    LANGUAGE sql IMMUTABLE STRICT AS $$
        SELECT project_key COLLATE "C" ~ '^concordia-[0-9a-f]{10}$';
    $$;

    -- Preserve existing rows. Generic projects in the reserved namespace need an explicit resolution.
        IF EXISTS (
            SELECT 1 FROM managed_projects
            WHERE cr_concordia_reserved_key(key)
              AND key IS DISTINCT FROM 'concordia-' || left(encode(digest(schema_definition->>'connected_host', 'sha256'), 'hex'), 10)
        ) THEN
            RAISE EXCEPTION 'Existing project conflicts with the Concordia reservation';
        END IF;

    CREATE TABLE IF NOT EXISTS concordia_registration_reservation (
        singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
        project_key text NOT NULL CHECK (cr_concordia_reserved_key(project_key)),
        issuer text NOT NULL,
        owner_id uuid NOT NULL,
        tenant text NOT NULL,
        host text NOT NULL,
        CHECK (project_key = 'concordia-' || left(encode(digest(host, 'sha256'), 'hex'), 10))
    );

    CREATE OR REPLACE FUNCTION cr_guard_concordia_registration() RETURNS trigger
    LANGUAGE plpgsql AS $$
    BEGIN
        IF TG_OP = 'UPDATE' THEN
            IF cr_concordia_reserved_key(OLD.key)
               AND (NEW.schema_definition->>'connected_host') IS DISTINCT FROM (OLD.schema_definition->>'connected_host') THEN
                RAISE EXCEPTION 'Concordia connected hosts cannot be changed' USING ERRCODE = '23514';
            END IF;
            IF NEW.key = OLD.key AND (NOT NEW.is_active OR OLD.is_active) THEN
                RETURN NEW;
            END IF;
            IF NEW.key <> OLD.key AND cr_concordia_reserved_key(OLD.key) THEN
                RAISE EXCEPTION 'Concordia project keys cannot be renamed' USING ERRCODE = '23514';
            END IF;
        END IF;
        IF cr_concordia_reserved_key(NEW.key) AND NOT EXISTS (
            SELECT 1 FROM concordia_registration_reservation r
            WHERE r.project_key = NEW.key
              AND r.host = NEW.schema_definition->>'connected_host'
              AND r.tenant = NEW.schema_definition->>'operator_tenant'
            FOR SHARE
        ) THEN
            RAISE EXCEPTION 'Concordia registration requires a matching reservation' USING ERRCODE = '23514';
        END IF;
        RETURN NEW;
    END;
    $$;

    CREATE OR REPLACE TRIGGER cr_guard_concordia_registration
    BEFORE INSERT OR UPDATE OF key, is_active, schema_definition ON managed_projects
    FOR EACH ROW EXECUTE FUNCTION cr_guard_concordia_registration();
END;
$migration$;
