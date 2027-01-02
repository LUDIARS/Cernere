-- Disposable PG only. No migration number or production installer entry.
CREATE TABLE cr_delegation (
    id uuid PRIMARY KEY,
    owner_id uuid NOT NULL,
    consent text NOT NULL,
    connection_id uuid NOT NULL,
    epoch bigint NOT NULL DEFAULT 0 CHECK (epoch >= 0),
    binding text,
    operator_digest text,
    ticket_digest text UNIQUE,
    ticket_until timestamptz,
    revoked_at timestamptz,
    CHECK ((ticket_digest IS NULL) = (ticket_until IS NULL))
);
CREATE TABLE cr_operation_proof (
    ref uuid PRIMARY KEY,
    grant_id uuid NOT NULL REFERENCES cr_delegation(id),
    request_id uuid NOT NULL UNIQUE,
    signed_request text NOT NULL,
    consumed_at timestamptz
);
