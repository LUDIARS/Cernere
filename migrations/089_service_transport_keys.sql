-- サービス間の接続で相手を確かめるための公開鍵。秘密鍵は受け取らない。
-- 使えるのは、失効しておらず期限の内のものだけ。入れ替えの間だけ、1 つのサービスに 2 つまで持つ (native/src/app/service_keys.cpp)。
CREATE TABLE IF NOT EXISTS service_transport_keys (
  id UUID PRIMARY KEY,
  project_key TEXT NOT NULL REFERENCES managed_projects(key),
  -- 公開鍵 (SubjectPublicKeyInfo) の SHA-256。失効した鍵も、もう一度は登録できない。
  fingerprint TEXT NOT NULL UNIQUE CHECK (fingerprint ~ '^[0-9a-f]{64}$'),
  public_key_pem TEXT NOT NULL,
  created_by UUID,
  created_at TIMESTAMPTZ NOT NULL DEFAULT now(),
  expires_at TIMESTAMPTZ NOT NULL,
  revoked_at TIMESTAMPTZ
);
CREATE INDEX IF NOT EXISTS idx_service_transport_keys_project ON service_transport_keys (project_key) WHERE revoked_at IS NULL;
