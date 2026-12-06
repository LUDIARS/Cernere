ALTER TABLE oidc_clients ADD COLUMN IF NOT EXISTS token_endpoint_auth_method text NOT NULL DEFAULT 'client_secret_basic';
ALTER TABLE oidc_clients ADD COLUMN IF NOT EXISTS mcp_only boolean NOT NULL DEFAULT false;

CREATE TABLE IF NOT EXISTS mcp_connectors (
  connector_id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  project_key text NOT NULL REFERENCES managed_projects(key) ON DELETE CASCADE,
  resource text NOT NULL,
  client_id text REFERENCES oidc_clients(client_id) ON DELETE CASCADE,
  allowed_permissions text[] NOT NULL,
  require_device_challenge boolean NOT NULL DEFAULT true,
  access_token_ttl_sec integer NOT NULL DEFAULT 1800 CHECK (access_token_ttl_sec BETWEEN 1 AND 1800),
  refresh_token_ttl_sec integer NOT NULL DEFAULT 2592000 CHECK (refresh_token_ttl_sec BETWEEN 1 AND 2592000),
  is_active boolean NOT NULL DEFAULT true,
  UNIQUE NULLS NOT DISTINCT (resource, client_id)
);

CREATE TABLE IF NOT EXISTS mcp_device_keys (
  device_id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  user_id uuid NOT NULL REFERENCES users(id) ON DELETE CASCADE,
  public_key text NOT NULL,
  auth_epoch bigint NOT NULL,
  revoked_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX IF NOT EXISTS idx_mcp_device_keys_user ON mcp_device_keys(user_id);

CREATE TABLE IF NOT EXISTS mcp_grants (
  grant_id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  connector_id uuid NOT NULL REFERENCES mcp_connectors(connector_id) ON DELETE CASCADE,
  client_id text NOT NULL REFERENCES oidc_clients(client_id) ON DELETE CASCADE,
  user_id uuid NOT NULL REFERENCES users(id) ON DELETE CASCADE,
  subject uuid NOT NULL,
  project_key text NOT NULL REFERENCES managed_projects(key) ON DELETE CASCADE,
  resource text NOT NULL,
  permissions text[] NOT NULL,
  auth_epoch bigint NOT NULL,
  device_id uuid,
  require_device_challenge boolean NOT NULL,
  access_token_hash text NOT NULL UNIQUE,
  created_at timestamptz NOT NULL DEFAULT now(),
  expires_at timestamptz NOT NULL,
  revoked_at timestamptz
);
CREATE INDEX IF NOT EXISTS idx_mcp_grants_user ON mcp_grants(user_id);
CREATE INDEX IF NOT EXISTS idx_mcp_grants_connector ON mcp_grants(connector_id);

CREATE TABLE IF NOT EXISTS mcp_refresh_tokens (
  token_hash text PRIMARY KEY,
  grant_id uuid NOT NULL REFERENCES mcp_grants(grant_id) ON DELETE CASCADE,
  expires_at timestamptz NOT NULL,
  used_at timestamptz
);
CREATE INDEX IF NOT EXISTS idx_mcp_refresh_tokens_grant ON mcp_refresh_tokens(grant_id);
