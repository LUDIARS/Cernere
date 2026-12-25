-- 時間のかかる操作 (ステートフルプロセスチェーン) の、受付と段の様子。
-- 同じ操作が二度動かないように、終わってから 1 日残す。中身の形は native/src/app/chain_store.cpp。
CREATE TABLE IF NOT EXISTS process_chains (
  service TEXT NOT NULL,
  chain TEXT NOT NULL,
  call TEXT NOT NULL,
  record JSONB NOT NULL,
  updated_at TIMESTAMPTZ NOT NULL DEFAULT now(),
  PRIMARY KEY (service, chain, call)
);
