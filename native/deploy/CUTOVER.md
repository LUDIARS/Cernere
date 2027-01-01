# C++ 版への切り替えと戻し方

対象は AWS の本番 (`cernere`、[公開の設定](../../spec/setup/public-exposure.md))。**この文書は準備のためのもので、
切り替えはまだ決まっていない。** 切り替える日と §5 の決めごとは K.M. が決める。それまで `excubitor.catalog.yaml` は変えない
(本番の deploy は main を取り込むので、catalog を変えると切り替えになる)。

## 1. 変わるもの・変わらないもの

| | 切り替え後 |
|---|---|
| サーバ (`cernere`、8086) | `node --run start:server` → C++ 版のコンテナ (`cernere-container.sh serve`) |
| 画面 (5173) | `cernere-frontend` (Node) → 同じ C++ 版のコンテナ。使う画面だけに減る ([無くなる画面](../../spec/feature/screens.md#移していない画面)) |
| cloudflared | そのまま。行き先の `127.0.0.1:5173` も同じ |
| Postgres / Redis | 同じものを同じ接続先で使う。データの移行は無い |
| 鍵と設定 | 同じ名前・同じ値を Excubitor から渡す (§4) |
| ログイン中の利用者、発行済みの token、パスキー | そのまま使える。つながっていた WebSocket は 1 度切れ、利用側がつなぎ直す |
| 記録 | 同じ `server/logs/` に続けて書く |

コンテナはホストのネットワークを使い、呼び出した利用者の権限で動く。書けるのは記録のフォルダだけ
(`--read-only`・`--cap-drop ALL`・`no-new-privileges`)。秘密の値はコマンドの引数に出さない。
サービス間の接続を開くときだけ、同じ機械のサービスとつなぐ口のフォルダも書ける (§4)。

## 2. 切り替え

### 前の日まで

1. **コンテナを GitHub の CI から取る。** `native` の workflow が main で動くたびに、通し稽古に通ったものだけを
   `cernere-native-linux-x64` として残す (90 日、約 40 MB)。本番の機械は小さい (メモリ 1.8 GB) ので、そこでは作らない。
   取り出しには GitHub へのサインインが要る。**本番の機械ではサインインせず、手元の PC で取って送る。**
   ```sh
   # 手元の PC で (gh にサインイン済み)。切り替えるコミットは main の先頭
   gh run list --repo LUDIARS/Cernere --workflow native.yml --branch main --status success --limit 5
   gh run download <実行の番号> --repo LUDIARS/Cernere --name cernere-native-linux-x64 --dir cernere-image
   gh run view <実行の番号> --repo LUDIARS/Cernere --json headSha,headBranch,conclusion
   ```
   `cernere-image/MANIFEST` の `revision` が `headSha` と、`sha256` がその実行の「Save, verify and load the container」の記録と同じことを見る。
   `native/` も `migrations/` も変わらないコミットでは workflow が動かない。その時は、最後に動いたコミットのものを使ってよい。
   **期限が切れていたら** main でもう一度作る。中の OS の部品が新しくなり別の image になるので、`check` からやり直す。
   ```sh
   gh workflow run native.yml --repo LUDIARS/Cernere --ref main
   ```
2. **本番の機械へ送り、確かめて読み込む。** 送る先は `${ARS_ROOT}/Cernere` の外の、利用者だけが読めるフォルダにする (例は Tailscale)。
   ```sh
   tailscale file cp cernere-image/* <本番の機械>:          # 手元の PC で
   mkdir -m 700 -p ~/cernere-image && sudo tailscale file get ~/cernere-image   # 本番の機械で
   sh native/deploy/load-image.sh ~/cernere-image <その実行の headSha>
   ```
   壊れている・コミットが違う・CPU の種類が違うときは、読み込まずに止まる。最後に出た `CERNERE_IMAGE=sha256:…` を控え、
   以後は名前ではなくこの ID を使う (名前は次の読み込みで付け替わる)。前に使った image は、戻すときのために消さない。
   本番が arm64 なら、いまの x64 の image は使えない。CI の `container` を `ubuntu-24.04-arm` でも動かすように足す。
3. **本番の設定で点検する。** 動いている Node 版はそのままで、DB にも Redis にも書かず、要求も受けない。
   Excubitor が `cernere` に渡すのと同じ環境変数で流す。
   ```sh
   CERNERE_IMAGE=<ID> sh native/deploy/cernere-container.sh check
   ```
   - `error` が 1 つでもあれば切り替えない。
   - `migrations` は `none pending` になること。残っていれば、先に Node 版の deploy で適用する。
   - `off` と出た機能は、Node 版でも使っていないものだけになること (§4)。
4. **外の実物と 1 回ずつ往復する** (§6)。いつ行うかは §5 で決める。切り替えの前に行うなら、本番と別の DB・Redis・ポートで C++ 版を起動する。
5. **Ostiarius は待たない。** Cernere の切り替えは Ostiarius に依存しない (§5)。`facilityId` を付けずにパスキーを受け取る古い Ostiarius は、新しい版が入るまで 400 を受けて前の控えで動き続ける。
   会場のログインは続くが、切り替え後に登録したパスキーは会場に届かない。
6. **Cloudflare Access から直接入っている利用者がいないか確かめる。** C++ 版のログインはパスキーだけで、Access が確かめた
   メールだけで入る入口 (`auth.edge_assertion`) は無い。本番の DB を読むだけで、値は書き換えない。
   ```sql
   -- その入口を登録しているサービス
   SELECT project_key, provisioning, is_active FROM edge_idp_bindings ORDER BY project_key;
   -- その入口で入った人数、うち使えるパスキーが無い人数、最後に入った日
   SELECT count(DISTINCT e.user_id) AS users,
          count(DISTINCT e.user_id) FILTER (WHERE NOT EXISTS (
            SELECT 1 FROM passkeys p WHERE p.user_id = e.user_id AND p.revoked_at IS NULL)) AS without_passkey,
          max(e.last_seen_at) AS last_seen
     FROM edge_identities e;
   ```
   - どちらも 0 なら、することは無い。
   - 有効なサービスがあれば、そのサービスのログインを先にパスキー (Corpus なら `CORPUS_AUTH_MODE=composite`) へ替える。
     替えないまま切り替えると、そのサービスには 410 が返り、誰も入れない。
   - パスキーが無い人がいれば、切り替えの前に登録を案内する。ふつうに新しく登録すると別のアカウントになるので、
     管理者が管理画面の「アカウントの復旧」 (`account_recovery.issue`) の案内を本人に渡し、同じアカウントにパスキーを付けてもらう。
   - 企業認証 (`enterprise_connections`、Concordia の画面など) は対象外。先に Cernere へパスキーでログインする作りで、C++ 版にも残る。
7. **呼び出し元を確かめる。** `server/scripts/` と `scripts/site/*-data.mjs` を呼ぶ手順は、Node 版が残っている間はそのまま使える。
   Node 版を消すときに `cernere-admin` へ向け替える (`cernere-container.sh admin <引数>`)。

### 当日

1. いま動いているコミット ID を控え、`server/dist` を残す。DB を取っておく (`pg_dump -Fc`、[手順](../../spec/setup/workload-deploy.md))。
2. もう一度 `check` を流す。
3. `excubitor.catalog.yaml` の `cernere` を次のように変えて deploy する。`CERNERE_IMAGE` は AWS の拠点上書きに入れる。
   ```diff
   -    command: node --run start:server
   +    command: sh native/deploy/cernere-container.sh serve
          env:
   +      CERNERE_WEB_PORT: "5173"
   ```
   画面の口が同じ 5173 なので、先に `cernere-frontend` を止める (止めないと、`cernere` は口を開けずに起動しない)。
   画面だけを後から替えるなら、この日は `CERNERE_WEB_PORT` を足さず、`cernere-frontend` を動かしたままにする。
   `scripts/site/setup.mjs` は Node 版のビルドを続けたままにする (戻すときに使う)。
4. 確かめる。1 つでもだめなら §3 で戻す。
   - `http://127.0.0.1:8086/health` と `https://cr.ai-run-do.com/`
   - パスキーでのログイン、管理画面の一覧、GitHub / Google / Discord でのログインか連携
   - Cernere を使うサービス 1 つ以上のログインと、そのサービスの接続 (`/ws/project`)
   - Excubitor の記録に `error` / `fatal` が続いていないこと
5. 1 週間ほど様子を見る。この間は Node 版のビルドと当日の DB の控えを消さない。

## 3. 戻し方

catalog の `command` を `node --run start:server` に戻し、`CERNERE_WEB_PORT` を消して deploy し、`cernere-frontend` を起動する。それだけで、同じ DB と Redis のまま Node 版に戻る。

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
| workload | `CERNERE_TLS_CERT_FILE` `CERNERE_TLS_KEY_FILE` `CERNERE_WORKLOAD_TLS_PORT` | 3 つとも無ければ待ち受けない。一部だけなら起動しない |
| サービス間の接続 | `CERNERE_SERVICE_LINK_KEY` `CERNERE_SERVICE_LINK_PORT` `CERNERE_SERVICE_LINK_HOST` | 受け口を開かない。Node 版には無い |
| 画面とブラウザ向けの口 | `CERNERE_WEB_PORT` `CERNERE_OWNER_RECEIVER` | 口を開かない (画面は今までどおり Node 版の配信が出す)。画面は実行ファイルに入っているので、ほかに置くファイルは無い。[画面の一覧と、無くなる画面](../../spec/feature/screens.md) |
| サービスの自動接続 | `CERNERE_CONNECT_DOMAIN` | `FRONTEND_URL` の 1 つ上のドメインの下のサービスを、管理者のログインでつなぐ。[約束](../../spec/interface/service-connect.md) |
| [Concordia 初回設定の本人認可](CONCORDIA_BIND.md) | `CERNERE_EX_SETTINGS_OWNER_ID` `CERNERE_EX_SETTINGS_ORG_ID` `CERNERE_EX_SETTINGS_PIN` | 全て無ければ無効。一部だけなら起動拒否 |
| 切り替えで足す | `CERNERE_IMAGE` | 起動しない |

サービス間の接続 ([service-link.md](../../spec/interface/service-link.md#待受)) を開くとき:

- 切り替えとは別の日にする。鍵を足す前に、足した設定で `check` を流し、`ok    service link: opens on …` が出ることを見る。
- 同じ機械のサービスとつなぐ口は、`XDG_RUNTIME_DIR` があればその下の `celeritas`、無ければ `/tmp/celeritas-<uid>` に出来る。
  つなぐサービスは、Cernere を起動する利用者と同じ利用者で、同じ `XDG_RUNTIME_DIR` で動かす。違うと、互いに見つけられない。
  揃えられないサービスは、`CERNERE_SERVICE_LINK_PORT` の口へつなぐ。
- `XDG_RUNTIME_DIR` のフォルダは、その利用者のログインが全部終わると消えることがある。常駐させる利用者では、消えないようにしておく
  (`loginctl enable-linger`) か、Cernere とつなぐサービスの両方で `XDG_RUNTIME_DIR` を外す。

Node 版との違い:

- メールは送らない。`AWS_*`・`CERNERE_SMTP_*`・`CERNERE_MAIL_FROM` は読まないので、残っていても害は無い。
  ログイン通知の宛先を Google (メール) にしている利用者には、画面の通知だけが届く。Discord の宛先はそのまま使える。
  画面 (`frontend/`) は変えていないので、設定にメールの MFA と Google への通知の欄が残る。押せないか、未連携と出る。
- ほかのサービスに渡す `email` の欄は、欄を残していつも空 (`null`) にする。
- ログインはパスキーだけ。Cloudflare Access のメールだけのログインと、パスワードの続きだった MFA のログインは 410 を返す (§2 の 6)。
- `CERNERE_IDENTITY_VERIFICATION_DISABLED` と `CERNERE_DEV_LOG` は効かない。
- サーバの起動の前に、同じコンテナの `cernere-migrate` が migration を流す (`serve` が続けて行う)。
- `DATABASE_URL` は PostgreSQL へ直につなぐ。transaction ごとに接続を替える中継は挟まない。
  [チェーンの記録](../../spec/feature/process-chain.md#記録を持つプロセス)のために、接続をプールとは別に 1 本使う。
- C++ 版を入れ替えるときは、前のプロセスを止めてから新しいほうを始める。データベースだけを再起動したら、Cernere も再起動する
  (それまで、チェーンの要求だけが 503 になる)。

## 5. K.M. が決めること

| いつ | 決めること | 案 |
|---|---|---|
| 前の日までの確認が済んだ後 | 切り替える日 | 利用の少ない時間に |
| 同上 | 外の実物との往復 (§6) をいつ試すか | 切り替えた直後に本番で 1 回ずつ。ログインはパスキーだけなので、外のサービスとの往復がだめでも入れなくはならず、§3 で戻せる。前に試すなら、別の DB・Redis・ポートと、GitHub などへの試し用の戻り先の URL の登録が要る |
| 切り替えの後でもよい | OIDC / PASETO の署名鍵を配る人・替える人と、替える間隔 | 切り替えでは今の値をそのまま使う。担当だけ決める |
| 切り替えて 1 週間ほど後 | Node 版を消す時期 | 別の変更で。それまでは両方を保守する |

決まったこと: コンテナは GitHub の CI から取る (2026-12-24、§2)。

決まったこと: メールアドレスは使わない。C++ 版からメールの処理を外し、ほかのサービスに渡す欄は常に空にした (2026-12-24、[PORTING.md](../PORTING.md) §4)。

決まったこと: パスキー以外のログインはしない (2026-12-24、同 §4)。

決まったこと: パスキーの一括出力 (`GET /api/auth/passkey/export`) で会場 (Ostiarius) に渡すのは、その会場の所属者の分だけ
(2026-12-24)。Node 版は変えない。

決まったこと: Cernere は Ostiarius に依存しない。Ostiarius の更新を待たずに切り替えてよい (2026-12-30)。

## 6. 確かめたことと、まだ確かめていないこと

通し稽古 (§7) のほかに、2026-12-30 にクラウドの作業環境で、使い捨ての DB と作り物の利用者で確かめた。
起動と停止は 2026-12-24 に作ったコンテナと main の `cernere-container.sh` で、負荷は main `1e26214` のサーバをじかに動かして見た。

| 確かめたこと | 結果 |
|---|---|
| Excubitor (main `81e54ee`) の起動の部品で、コンテナを起動・停止する | 起動でき、止めると 0.1 秒ほどでコンテナも消える |
| サーバだけが強制終了された | 1.4 秒で自動で立ち直る |
| 起動役だけが強制終了された | コンテナは動き続け、Excubitor の再起動が入れ替えて、管理下に戻る |
| 実物の GitHub と Google へ、無効な資格でつなぐ (コンテナの中からも) | 暗号化の接続が通り、断りの応答と Google の公開鍵を読める |
| 1000 人が続けてログインし、画面を同時に開いて 3 回ずつ読む | 失敗なし。C++ 版は 33 MiB、Node 版は 347 MiB。読む時間の中央値は 42 ms と 84 ms |

まだ確かめていないこと:

- `gh run download` で CI からコンテナを取ること (保存されたことと、保存前の照合は CI で確かめてある)。
- 本物の資格での往復。使っているものだけでよい: GitHub・Google・Discord の連携、Discord の Bot と Interactions Endpoint、
  GLab の GitHub App と webhook。作り物の相手では確かめてある。Discord は、作業環境から実物へつなげなかった。
- 本番の機械の CPU の種類 (`uname -m`)、空き容量 (読み込みに 400 MB ほど)、docker を使えること。`load-image.sh` と `check` で分かる。
- 本番の Excubitor の Vault から渡る設定で起動すること。`check` で分かる。
- 本番の証明書を使った workload の待受と、つながる側との往復 (使っているときだけ)。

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
