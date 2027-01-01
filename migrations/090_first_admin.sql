-- Absence of the singleton is the normal, permanently unarmed upgrade path.
-- Only a new DB explicitly initialized by the native migration tool gets a row.
-- No users FK: deleting every account must never reopen setup.
CREATE TABLE IF NOT EXISTS first_admin_setup (
    singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
    prepared_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    approval_sha256 text CHECK (approval_sha256 ~ '^[a-f0-9]{64}$'),
    approved_until timestamptz,
    consumed_at timestamptz,
    CHECK ((approval_sha256 IS NULL) = (approved_until IS NULL)),
    CHECK (consumed_at IS NULL OR approval_sha256 IS NULL)
);

-- Installed as a trigger only for explicitly reserved, brand new installations.
-- An older server or other writer must not take the first slot during setup.
CREATE OR REPLACE FUNCTION public.cr_require_first_admin_consumed() RETURNS trigger
LANGUAGE plpgsql SET search_path = pg_catalog, public AS $$
BEGIN
    IF NOT EXISTS (SELECT 1 FROM public.first_admin_setup WHERE singleton AND consumed_at IS NOT NULL) THEN
        RAISE EXCEPTION 'Initial owner registration is incomplete';
    END IF;
    RETURN NEW;
END;
$$;
