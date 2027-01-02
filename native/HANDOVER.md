# Cernere C++ 移植 — 引き継ぎ書 (段階 3 から)

作成: 2026-12-15。引き継ぎ先: Astra。

この文書は「どこまで済んでいて、次に何をどの順でやるか、どこで転びやすいか」をまとめたもの。
調査の全体・受け口の一覧・安全の対応表・Node 版との違いの正本は [`PORTING.md`](PORTING.md)。
食い違ったら PORTING.md を正とし、こちらを直す。

## 1. 今の状態

- 段階 0〜2 は完了し、`main` にマージ済み (#162、squash `dce9070`)。
- 関連してマージ済み:
  - #163: migration の変更 (利用先の migration を飛ばす `CERNERE_MIGRATIONS_SKIP=glab`、061 → 087 の改名)
  - LUDIARS/AIFormat#3: RULE_TECH_STACK にサーバの C++ を追加
  - LUDIARS/AIFormat#4: RULE.md §2 の migration のエラーコードの表を実装に合わせる
- 作業中のもの・未 push のものは無い。
- テスト: 計 18 本 (外部に繋がない 14 本 + 実際の Redis / Postgres を使う 4 本)。
  通常のビルドと `-DCR_SANITIZE=address,undefined` の両方で全部通り、警告 0。
- Node 版 (`server/`) には手を入れていない (#163 の migration ランナーの変更を除く)。

## 2. 決まっていること (人間の決定。覆さない)

| 項目 | 決定 |
|---|---|
| 規約 | サーバの C++ を規約に足した (AIFormat#3)。C++23 (`LUDIARS_CXX_STANDARD=23`)、Lapilli native、Lorica |
| 対象 OS | Linux だけ。bcrypt は OS の libxcrypt を使う (Windows ではビルドできなくてよい) |
| Lorica | Lapilli が追随するまで `cab4f12` に固定 |
| UI | 移植しない (`frontend/`・`packages/*`・`site/` は対象外) |
| Portus / Lorica | サービスごとに必要に応じて使う。Gn は不要 |
| WebAuthn の attestation | `none` と `packed` (自己署名) だけを受ける。それ以外の形式は登録時に 400 |
| SES の資格情報 | Portus の連鎖に揃える: env → 共有の資格情報ファイル (`AWS_PROFILE`) → EC2 IMDS v2。それ以外の経路は持たない |
| relay の範囲 | Node 版を踏襲 (連携から外れた founder も、id が連携の番号に残る間は元のメンバーへ届く) |
| 利用先の migration | 飛ばせるようにした (`CERNERE_MIGRATIONS_SKIP=glab` で 075〜079)。既存の migration は書き換えない |

CLAUDE.md の migration の規則 (DROP TABLE / DROP COLUMN / ALTER COLUMN TYPE の禁止、番号の再利用の禁止) も守る。

## 3. 段階 3 の範囲

PORTING.md §5 の段階 3 の行が正本。段階 2 から次のものを移してある (今は fail closed: 501 / 404 / 起動拒否):

- `/ws/project` の残りのコマンド (user data・identity claim・list_user_data・profile・get_user_permissions・
  managed_relay・update_schema・`auth.*`)。consent の拒否 / 連携の subject / schema migrator / composite-ws / passkey が土台
- composite の MFA (`/api/auth/composite/mfa-*`)。mfa-verify が返すのは `/auth/composite-ws` の ticket なので composite-ws と一緒に
- 端末セッション (`CERNERE_DEVICE_SESSIONS_ENABLED` は起動拒否、`deviceId` つきトークンは `assert_current` で常に拒否)
- サービス向けの `/api/auth/exchange` と `/api/auth/service/*` (consent の ticket・signup fields・composite grant・action proof が土台)
- MFA の残り: メールの送信 (SES / SMTP)、onsite/start、action proof (パスキー) での manage/begin
- もともとの段階 3: WebAuthn (CBOR・COSE・passkey 全経路・action proof)・OIDC プロバイダ (RS256・JWKS・MCP OAuth)・
  federation・consent・identity / face・onsite / venue・composite-ws・OAuth 連携・管理モジュール

### おすすめの順番

土台から積むと、上の層を移すときに 501 の穴を埋めていくだけになる。

1. **WebAuthn の核と action proof**: CBOR / COSE_Key / authData の解析、`none` / `packed` の検証、
   passkey の login / register、action proof の発行と消費。破壊的操作の多くがこれ待ち
   (`user.delete_account`・`user_access.decide`・`device_session.revoke`・`project_definition.delete`・
   `org_project.disable`・MFA の proof での manage/begin)
2. **consent と federation の subject**: 拒否の読み出し (`consent/denials.ts`)・gate・宣言。subject の解決は
   `app/federation` の `resolve_service_subject` が既にあるので、`primaryUserIdForSubject` など足りない分だけ足す。`/ws/project` の残りのコマンドの大半がこれだけで移せる
3. **`/ws/project` の残りのコマンド**: user data (`project/service.ts`・`data-sharing.ts`)、identity claim、
   list_user_data、profile、permissions、oauth token (secret-box は済)、voluptas_survey、managed_relay。
   update_schema は schema migrator (DDL) が要るので最後に
4. **composite-ws と composite の MFA**、端末セッション (passkey の端末登録と一緒に)
5. **メールの送信**: Portus の取り込みを再検討 (§5-3)。`ServerDeps::mail` に差し込めば MFA のメールは動く
6. **exchange と `/api/auth/service/*`**、OIDC プロバイダ、onsite / venue、identity / face、OAuth 連携、管理モジュール

各段階で、対応する vitest のテストを ctest に移す (PORTING.md §5.2 の表に行を足す)。

## 4. コードの地図

| 場所 | 中身 |
|---|---|
| `src/core/` | 外部に繋がない部品: jwt・paseto (+鍵)・bcrypt・secret_box・client_ip・guest_slots・sql_split・ws_protocol・env・time |
| `src/io/` | Redis (RESP2)・libpq のプール (`pg`)・migration ランナー |
| `src/app/config` | 環境変数 (名前は Node 版と同じ)。誤りは起動時の `ConfigError` |
| `src/app/ws_server` | Beast の HTTP + WS (`/auth`・`/ws/project`)、HTTP の振り分け。`WsChannel` が 2 本の WS の共通基底 |
| `src/app/session_store` / `user_session` | Redis のセッション (Node 版と同じ JSON)・`assert_current` (失効と DB 障害を分ける) |
| `src/app/dispatch` + `commands_*` | `/auth` の `module_request`。未移植は 501、知らないものは Node 版と同じ 400 |
| `src/app/project_dispatch` / `project_registry` | `/ws/project` のコマンドと接続の登録簿 |
| `src/app/auth_http` / `auth_code` | `POST /api/auth/*`・exchange/self・code/exchange・PKCE・composite の origin |
| `src/app/mfa` | MFA (券・TOTP・メールの code・管理・REST の経路)。メールは `MailSender` で外から |
| `src/app/federation` | 連携の subject の解決 (`resolve_service_subject`)・承認状態 (`get_access_status` / `require_service_access`)・`load_service_identity` |
| `tests/` | `core_*` / `app_*` は外部に繋がない。`live_*` は実際の Redis / Postgres とソケット越し |

## 5. 転びやすいところ

1. **live テストは環境変数が無いと黙って飛ぶ**。必ず付ける:
   ```sh
   export CR_TEST_REDIS_URL=redis://127.0.0.1:6379/15
   export CR_TEST_DATABASE_URL=postgres://cernere@127.0.0.1:55432/cernere_test
   export CR_MIGRATIONS_DIR=$PWD/migrations                      # バイナリを直接動かすとき
   export LSAN_OPTIONS=suppressions=$PWD/native/tests/lsan.supp   # ASan のバイナリを直接動かすとき
   ```
   DB 名は `cernere_test` でなければならない (テスト用アカウント削除の有効条件)。live テストはスキーマを作り直す。
2. **≥500 の文言は本番で伏せる** (`classify_error`。Node 版と同じ)。テストで 503 の文言を期待すると、
   開発モードでない構成では `Internal server error` になる。
3. **`WsServer::stop` は待ち行列を流し切る**。閉じた acceptor の handler が残ると handler → Impl → io_context の
   循環で ASan が漏れを報告する。stop を触るときは ASan で live_ws を何度か回す (`ctest -R live --repeat until-fail:4`)。
4. **Node と同じ Redis を見ても互いに読める形**を保つ (セッション・authCode・MFA の券・composite grant)。
   並行稼働 (PORTING.md §6) の前提なので、鍵と JSON の形を変えない。新しく移すものも Node の鍵と形をそのまま使う。
5. **Node の値と一致することをテストで固定**する (golden)。Node で値を作ってテストに貼るのが確実
   (記憶の RFC の例は間違えたことがある)。
6. **入力の型は厳格に** (Node 版の zod と同じ。型を見ずに進めて 500 になっていた所は 400 にした)。
   Node 版との意図した違いは PORTING.md §4 に必ず書く。
7. **migration は起動時に当てない** (`cernere-migrate` を先に流す。並行稼働中の二重適用を避ける)。
8. live の WS テストは 1 つの World を共有するので、利用者を足すと検索の件数などを期待するテストに響く
   (メールのドメインを分けるなどで避ける)。ゲスト枠はテストで 2 本。
9. ビルドの依存は Lapilli 経由で固定の版を取る。ローカルの checkout は `-DLAPILLI_SOURCE_DIR=`。
   Boost / nlohmann_json は `FETCHCONTENT_SOURCE_DIR_*` で差し替えられる (PORTING.md §8)。

## 6. 判断して進めたこと (人間に報告済み)

- 段階 2 から §3 の部品を段階 3 へ移した (土台が段階 3 にあるため)。
- Portus はまだ取り込んでいない。1 つの大きなライブラリで augur の runtime を持ち、Lorica の `find_package` と衝突する。
  メールを移すときに再検討する。取り込まないなら、SES の SigV4 と資格情報の連鎖 (§2 の決定) を自前で持つことになる。
- ゲストへのエラーは業務エラーの文言だけ返し、DB などの例外の文言は伏せる (Node 版はそのまま返していた)。

## 7. 人間の判断が要りそうなこと

- Portus を取り込むか、SES / SMTP を Cernere の中に持つか (§6)。
- OIDC プロバイダの RS256 鍵の置き場所と入れ替え (Node 版の設定をそのまま読むか)。
- 段階 4 (VOB・GLab・workload の TLS・enterprise・切り替えと Node 版の撤去) をいつ始めるか。
