# C++ 版への切り替えと戻し方

対象は AWS の本番 (`cernere`、[公開の設定](../../spec/setup/public-exposure.md))。**この文書は準備のためのもので、
切り替えはまだ決まっていない。** 切り替える日と §5 の決めごとは K.M. が決める。それまで `excubitor.catalog.yaml` は変えない
(本番の deploy は main を取り込むので、catalog を変えると切り替えになる)。

## 1. 変わるもの・変わらないもの

| | 切り替え後 |
|---|---|
| サーバ (`cernere`、8086) | `node --run start:server` → C++ 版のコンテナ (`cernere-container.sh serve`) |
| 画面 (`cernere-frontend`、5173)、cloudflared | そのまま (Node で配る) |
| Postgres / Redis | 同じものを同じ接続先で使う。データの移行は無い |
| 鍵と設定 | 同じ名前・同じ値を Excubitor から渡す (§4) |
| ログイン中の利用者、発行済みの token、パスキー | そのまま使える。つながっていた WebSocket は 1 度切れ、利用側がつなぎ直す |
| 記録 | 同じ `server/logs/` に続けて書く |

コンテナはホストのネットワークを使い、呼び出した利用者の権限で動く。書けるのは記録のフォルダだけ
(`--read-only`・`--cap-drop ALL`・`no-new-privileges`)。秘密の値はコマンドの引数に出さない。

## 2. 切り替え

### 前の日まで

1. **コンテナを作る。** 本番の機械は小さい (メモリ 1.8 GB) ので、そこでは作らない。
   ```sh
   git switch --detach <切り替えるコミット>
   docker build -f native/Dockerfile -t cernere-native --build-arg CERNERE_REVISION=$(git rev-parse HEAD) .
   ```
   本番の CPU の種類 (x86_64 / arm64) と同じ機械で作る。
2. **本番の機械へ届ける** (届け方は §5-2)。ファイルで送るなら次のとおり。
   ```sh
   docker save cernere-native | gzip > cernere-native.tar.gz && sha256sum cernere-native.tar.gz
   # 本番の機械で、同じ sha256 になることを確かめてから
   docker load < cernere-native.tar.gz && docker image inspect -f '{{.Id}}' cernere-native
   ```
   以後は名前ではなく、最後に出た ID を `CERNERE_IMAGE` に使う。
3. **本番の設定で点検する。** 動いている Node 版はそのままで、何も書かず、待ち受けもしない。
   Excubitor が `cernere` に渡すのと同じ環境変数で流す。
   ```sh
   CERNERE_IMAGE=<ID> sh native/deploy/cernere-container.sh check
   ```
   - `error` が 1 つでもあれば切り替えない。
   - `migrations` は `none pending` になること。残っていれば、先に Node 版の deploy で適用する。
   - `off` と出た機能は、Node 版でも使っていないものだけになること。特に `mail` (§4)。
4. **外の実物と 1 回ずつ往復する** (§6)。本番と別の DB・Redis・ポートで C++ 版を起動して行う。
5. **呼び出し元を確かめる。** `server/scripts/` と `scripts/site/*-data.mjs` を呼ぶ手順は、Node 版が残っている間はそのまま使える。
   Node 版を消すときに `cernere-admin` へ向け替える (`cernere-container.sh admin <引数>`)。

### 当日

1. いま動いているコミット ID を控え、`server/dist` を残す。DB を取っておく (`pg_dump -Fc`、[手順](../../spec/setup/workload-deploy.md))。
2. もう一度 `check` を流す。
3. `excubitor.catalog.yaml` の `cernere` を次のように変えて deploy する。`CERNERE_IMAGE` は AWS の拠点上書きに入れる。
   ```diff
   -    command: node --run start:server
   +    command: sh native/deploy/cernere-container.sh serve
   ```
   `scripts/site/setup.mjs` は Node 版のビルドを続けたままにする (戻すときに使う)。
4. 確かめる。1 つでもだめなら §3 で戻す。
   - `http://127.0.0.1:8086/health` と `https://cr.ai-run-do.com/`
   - パスキーでのログイン、管理画面の一覧、GitHub / Google / Discord でのログインか連携
   - Cernere を使うサービス 1 つ以上のログインと、そのサービスの接続 (`/ws/project`)
   - Excubitor の記録に `error` / `fatal` が続いていないこと
5. 1 週間ほど様子を見る。この間は Node 版のビルドと当日の DB の控えを消さない。

## 3. 戻し方

catalog の `command` を `node --run start:server` に戻して deploy する。それだけで、同じ DB と Redis のまま Node 版に戻る。

- C++ 版が出したログインと token、書いたデータは Node 版でそのまま使える。DB の形はどちらの版も変えない。
- DB の控えから戻すのは、データが壊れていたときだけ。戻すと控えの後の書き込みが消えるので、人が決める。
- 途中だった手続き (ログインの確認、承認待ちなど、最長 10 分) は、やり直しになることがある。

## 4. 設定

コンテナへ渡す名前の一覧は `cernere-container.sh` の `NAMES` (`check-env-names.sh` が実装との漏れを CI で確かめる)。
意味と既定値は[設定の一覧](../../spec/setup/config-reference.md)のとおりで、**値はどれも Node 版と同じものを渡す**。

| 区分 | 名前 | 無いとき |
|---|---|---|
| 必須 | `DATABASE_URL` `REDIS_URL` `JWT_SECRET` `CERNERE_ENV` `LISTEN_HOST` `LISTEN_PORT` | 起動しない、または意図しない接続先・ポートになる |
| 公開の URL | `FRONTEND_URL` `CERNERE_PUBLIC_URL` `WEBAUTHN_*` `CERNERE_TRUSTED_PROXIES` | パスキーと案内の URL が合わない |
| 鍵 | `CERNERE_SECRET_KEY` `CERNERE_PASETO_*` `CERNERE_OIDC_*` `CERNERE_AUTH_SESSION_KEY*` `CERNERE_RECOVERY_CODE_KEY*` | その機能が止まる。違う値だと、保存済みの値を読めない |
| 外部 | `GITHUB_*` `GOOGLE_*` `DISCORD_*` `CERNERE_DISCORD_ALERT_BOT_TOKEN` `CERNERE_GLAB_*` | その連携だけ使えない |
| メール | `AWS_SES_ENABLED` `AWS_SES_FROM_EMAIL` `AWS_REGION` と資格情報 | メールでの確認が使えない |
| workload | `CERNERE_TLS_CERT_FILE` `CERNERE_TLS_KEY_FILE` `CERNERE_WORKLOAD_TLS_PORT` | 3 つとも無ければ待ち受けない。一部だけなら起動しない |
| 切り替えで足す | `CERNERE_IMAGE` | 起動しない |

Node 版との違い:

- `CERNERE_SMTP_*` と `CERNERE_MAIL_FROM` は読まない。メールは SES だけ。
- `CERNERE_IDENTITY_VERIFICATION_DISABLED` と `CERNERE_DEV_LOG` は効かない。
- サーバの起動の前に、同じコンテナの `cernere-migrate` が migration を流す (`serve` が続けて行う)。

## 5. K.M. が決めること

| | 決めること | 案 |
|---|---|---|
| 1 | 切り替える日 | §6 が済んでから、利用の少ない時間に |
| 2 | コンテナの届け方 | ファイルで送る。公開の置き場 (ghcr.io など) は手間が減るが、外から取れる場所に登録することになる |
| 3 | パスキーの一括出力 (`GET /api/auth/passkey/export`) で、会場 (Ostiarius) に渡す利用者の範囲 | 会場 (`facilityId`) に所属する利用者だけ。**切り替えの前に決めて開ける** (下) |
| 4 | OIDC / PASETO の署名鍵を配る人・替える人と、替える間隔 | 今の置き場 (Excubitor の Vault と、暗号化した DB の行) のまま、担当だけ決める |
| 5 | SES の資格情報の渡し方 | EC2 のロール。無ければ `AWS_ACCESS_KEY_ID` / `AWS_SECRET_ACCESS_KEY` を Vault から |
| 6 | Node 版を消す時期 | 様子見の後に別の変更で。それまでは両方を保守する |

3 について: Ostiarius は起動時と 15 分ごとに、範囲を指定せずにこの口を呼び、会場でのパスキーの確認に使う。C++ 版は今は閉じているので、
このまま切り替えると、会場には前に取り込んだ分だけが残り、切り替え後に登録したパスキーは届かない。
会場ごとに絞る案は、名簿 (`GET /api/identity/roster`) と同じ範囲になる。`facilityId` を必須にし、Ostiarius も付けて呼ぶように直す。
所属を登録していない利用者のパスキーは会場に届かなくなるので、それでよいかも合わせて決める。

## 6. まだ確かめていないこと

- 実物の GitHub・Google・Discord でのログインと連携、Discord の Bot と Interactions Endpoint、GLab の GitHub App と webhook、
  Cloudflare Access、SES の到達、Excubitor の Vault。隔離した環境では作り物の相手で確かめてある。
- 本番の機械で、Excubitor を動かす利用者が docker を使えること (使えなければ権限を足す必要がある)。
- Excubitor がこの起動のしかたで、停止・再起動・自動の再試行を正しく行うこと。
- 本番の証明書を使った workload の待受と、つながる側との往復。
- 本番と同じ数の利用者での負荷。

## 7. 通し稽古

使い捨ての Postgres 17 / Redis 7 と作り物の利用者で、Node 版 → C++ 版 → Node 版 → C++ 版と入れ替える。CI でも毎回動かす。

```sh
CERNERE_IMAGE=cernere-native node native/deploy/rehearsal.mjs --node <Node 版と画面をビルド済みの checkout>
```

入れ替えるたびに、画面の配信を通して次を確かめる: 前の版のログイン・更新用 token・サービスの token・WebSocket・書いたデータが続くこと、
新しいパスキーのログイン、公開している鍵が変わらないこと、DB の形が変わらないこと。ほかに、点検が何も書かないこと、
起動役が強制終了されても次の起動で立ち直ること、設定が足りなければ起動しないこと、秘密が記録に出ないことも見る。

| 2026-12-24 の結果 (クラウドの作業環境) | |
|---|---|
| 要求が失敗した時間 | Node → C++ で 0.4〜0.6 秒、C++ → Node で 1.2〜1.5 秒 |
| 使うメモリ | Node 版 約 277 MiB、C++ 版 約 4 MiB (起動直後、利用者 1 人) |
| コンテナの大きさ | 147 MB |

Node 版は起動の直後に、つながったばかりの WebSocket を閉じることがある。C++ 版では起きなかった。
利用側のつなぎ直しで続くので、稽古でも Node 版のときだけ同じようにつなぎ直す。C++ 版が切ったら稽古は失敗にする。
戻した直後 (§3) にも起きうる。
