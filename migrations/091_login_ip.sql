-- ログイン履歴に出す、ログインの接続元 IP (本人だけが読む)。
-- detail は画面への知らせにそのまま入るので、そこには入れず、列を分ける。
-- 信頼する中継が伝えた値だけを残す。この列より前のログインと、接続元を確かめられなかったログインは NULL。
ALTER TABLE security_events ADD COLUMN IF NOT EXISTS ip TEXT;
