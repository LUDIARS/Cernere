---
title: 運用のコマンド
type: interface
service: cernere
domain: platform-ops
status: implemented
---

# 運用のコマンド

サーバーの上の運用者が使う三つのコマンド、`cernere-admin`、`cernere-migrate`、`cernere-server` を定める。
画面やほかのサービスからは呼べない。実行できる人は、そのサーバーに入れて、DB の接続の値を持つ人に限られる。

- 秘密の受け取りと Vault への保存の細部は [vault-secrets.md](../setup/vault-secrets.md)
- 拠点の移行のファイルの形、道具の設定、手での戻し方は [site-data-transfer.md](../setup/site-data-transfer.md)
- 起動に要る設定と、飛ばす migration の書き方は [server-bootstrap.md](../setup/server-bootstrap.md)

## 共通の決まり

実装: `native/src/app/admin_main.cpp`、`operator_tools.cpp`、`logging.cpp`

次は `cernere-admin` の全部に共通する。`cernere-migrate` と `cernere-server` の違いは、それぞれの節に書く。

| 項目 | 内容 |
|---|---|
| 認証と認可 | コマンド自身は人を確かめない。`DATABASE_URL` (と `REDIS_URL`) で接続できること |
| 使う相手 | `cli`。`native/deploy/cernere-container.sh admin` からも同じ引数で呼べる |
| 終了コード | 成功は 0、失敗はすべて 1 |
| 標準出力 | 成功の結果の文だけ |
| 標準エラー | 失敗の理由と、引数の誤りのときの使い方 |
| 記録 | 成功と失敗の文を、`VESTIGIUM_LOGS_DIR` (無ければ `./logs`) の下の `cernere/<日付>.jsonl` にも残す。14 日で消える。使い方の誤りは残さない |

- 段のある操作は、[`--json`](#段の様子を受け取る) でも動かせる。
- 引数は `--名前 値` か `--名前=値`。知らない名前、値の無い名前、重ねた名前は、何もせずに使い方を出して 1 で終わる。
- **秘密を画面に出すのは `admin.oidc-client.register` だけ。** その文は記録のファイルに残さない。見るだけの `admin.service-link.list` も残さない。
- 想定していない失敗は `Script operation failed; values are not displayed` とだけ出す。DB の障害もこれになる。

### 段の様子を受け取る

ほかのプログラムが起動するときは、コマンドの名前の後に `--json` だけを付ける。標準入力の最初の一行で項目と `ctx` を渡すと、
標準出力に [AIFormat の子プロセスの形](https://github.com/LUDIARS/AIFormat/blob/main/protocol/chain-carriage.md#子プロセス)で、
段の様子が一行ずつ返る。共通の動きは [process-chain.md](../feature/process-chain.md#子プロセス) に書く。

| 操作 | 起動 | 項目 (どれも文字列) |
|---|---|---|
| [admin.project.register](#adminprojectregister) | `cernere-admin register-project --json` | `file`、`service`、`vaultProject`、`envPrefix` |
| [admin.project-secret.rotate](#adminproject-secretrotate) | `cernere-admin rotate-project-secret --json` | `project`、`service`、`vaultProject`、`envPrefix` |
| [admin.site-data.export](#adminsite-dataexport) | `cernere-admin export-data --json` | `output` |
| [admin.site-data.import](#adminsite-dataimport) | `cernere-admin import-data --json` | `input`、`sha256` |
| [database.migrate](#databasemigrate) | `cernere-migrate --json` | `directory` (任意) |

- 必須と値域は、同じ名前の引数と同じ。引数の誤りは、段を始める前に `CHAIN_INVALID_ARGUMENT` で断る。
- 人が読む文は、標準エラーと記録のファイルに出す。秘密は、どの行にも入れない。
- `durable` はどれも `false`。途中で終わったときは、起動した側が `interrupted` として扱う。
- 段の失敗の理由は、下の表の名前になる。想定していない失敗は `internal`、DB の失敗は `database-failed`。

### 足りない設定の受け取り

`DATABASE_URL` か `REDIS_URL` が無ければ、同じ機械の Excubitor に一度だけ頼む (上限 10 秒)。先に設定してあれば頼まない。
失敗は `script-env: <種類> [足りない名前]` で、DB には触れない。

| 種類 | 条件 | 復旧 |
|---|---|---|
| `no_endpoint`、`no_token` | Excubitor の場所か、資格のファイルが無い | `EXCUBITOR_URL` か `EXCUBITOR_PORT`、資格の場所を設定する |
| `unreachable`、`http_error`、`fetch_failed`、`invalid_response` | 届かない、または答えが崩れている | Excubitor の状態を見て、やり直す |
| `unauthorized`、`keys_not_bound`、`no_mapping`、`missing_env` | 資格が違う、または値が `cernere` に結び付いていない | Excubitor の側で結び付ける |

### 途中で止めたとき

Ctrl+C か終了の合図 (SIGINT、SIGTERM) を受けると、`[site-data] interrupted` を標準エラーに出して 1 で終わる。
どのサブコマンドでも同じ文になる。

- 拠点の移行 (書き出しと取り込み) は、作りかけのファイルと DB を片付け、退避した DB を戻してから終わる。もう一度合図を受けると、片付けを待たずに終わる。
- ほかはすぐに終わる。DB の取引の途中なら DB は元に戻る。Vault に書いた値は残る。何が残るかは各節に書く。

## 単発のコマンド

DB の読み書きだけで終わる。足りない設定を受け取るときだけ、最長で 10 秒余計にかかる。
実装: `native/src/app/operator_tools.cpp`、`project_schema.cpp`、`oidc_clients.cpp`、`service_keys.cpp`

### admin.admin-role.grant

利用者を管理者にする。まだ管理者がいない環境でも使える。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin grant-admin <userId>` |
| 副作用 | あり。役割を `admin`、利用許可を有効にする。その人の発行済みの token は全部使えなくなる (一つの取引) |

`userId` は UUID で必須。成功の文は `granted admin to <userId> (active passkeys: N)`。もう管理者なら何も変えずに
`<userId> is already admin (active passkeys: N)`。パスキーが 2 本未満なら、もう一本登録するよう促す `warning:` の行が続く。

| 失敗 | 条件 | 復旧 |
|---|---|---|
| `The user id must be a UUID` | 形の誤り | 直す |
| `User <userId> not found` | 利用者がいない | 先に一度ログインしてもらう |

受け入れケース:

- 一般の利用者 → 0。その人の前の token は使えない
- 同じ人にもう一度 → 0。`is already admin`。token はそのまま
- `userId` なし → 使い方を出して 1

### admin.data-sharing.grant

ある project の利用者データを、別の project に見せる宣言を付ける。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin grant-data-sharing` |
| 副作用 | あり。定義と履歴を書き、Redis にある利用者データの写しを消す |

| 引数 | 必須 | 値域 |
|---|---|---|
| `--project`、`--grant-to` | 必須 | 見せる側と、見る側の project |
| `--access` | 任意 | `read` (既定) か `readwrite` |
| `--modules`、`--columns` | 任意 | 何度でも書ける。省くと全部 |
| `--description` | 任意 | 説明 |

**同じ相手への前の宣言は、足されずに置き換わる。** 前の `--modules` や `--columns` も、要るものは全部書き直す。
成功の文は `data_sharing updated: <project> -> <相手> (<access>; modules: …; columns: …)`。

`project "<key>" not found` は、見せる側が無いとき。

受け入れケース:

- `--columns a` の後に `--columns b` → `b` だけが見える
- `--access write` → 使い方を出して 1

### admin.oidc-client.register

Cernere でログインさせる外のサービスを登録する。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin register-oidc-client` |
| 副作用 | あり。client を一つ作る。同じ引数で二回実行すると、二つできる |

| 引数 | 必須 | 値域 |
|---|---|---|
| `--name` | 必須 | 表示名 |
| `--redirect` | 必須 | 何度でも書ける。`https` の URL。手元の機械だけ `http` も可 |
| `--scopes` | 任意 | 空白で区切る。`openid`、`email`、`profile`。既定は三つとも |

成功すると、`client_id`、**`client_secret`**、登録した URL と scope を標準出力に出す。
秘密はここで一回しか見られない。DB にあるのはハッシュだけなので、失くしたら管理画面で作り直す。
端末の履歴や、出力を集める道具に残らないように実行する。

| 失敗 | 条件 | 復旧 |
|---|---|---|
| `redirect_uri must use https (got …)`、`invalid redirect_uri: …`、`redirect_uri must not contain a fragment: …` | URL の誤り | URL を直す |
| `unsupported scope: …` | 知らない scope | scope を直す |

受け入れケース:

- `--redirect` を二つ → 0。二つとも登録される。記録のファイルに `client_secret` は無い
- `--redirect http://app.example/cb` → 1。client は作られない

### admin.service-key.register

[サービス間の接続](service-link.md#登録と失効)に使う、サービスの公開鍵を登録する。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin register-service-key` |
| 副作用 | あり。公開鍵を一つ登録する。Cernere が次に登録を読んだとき (1 秒以内) から使える |

| 引数 | 必須 | 値域 |
|---|---|---|
| `--project` | 必須 | 有効な登録の `key` |
| `--public-key-file` | 必須 | Ed25519 の公開鍵 (`BEGIN PUBLIC KEY`) のファイル。4096 バイトまで。秘密鍵は受けない |

成功の文は `service key registered: <project> (id: …; fingerprint: …; expires: …)`。期限は 400 日後。
`fingerprint` を、鍵を作った PC の側で出した指紋と見比べる。合わなければ、`id` を使ってすぐに失効させる。
コンテナで動かすときは、ファイルのあるフォルダを `CERNERE_ADMIN_DIR` に書く。

| 失敗 | 条件 | 復旧 |
|---|---|---|
| `The public key file cannot be read` | ファイルが読めない | 場所と権限を直す |
| `An Ed25519 public key (PEM) is required` | 公開鍵として読めない | 公開鍵だけのファイルを渡す |
| `Project not found` | 登録が無い、止められている | `key` を確かめる |
| `The key is already registered` | 同じ鍵がある (失効したものも含む) | 新しい鍵を作る |
| `Revoke an old key first` | 使える鍵が 2 つある | 古い鍵を失効させる |

受け入れケース:

- 公開鍵 → 0。サービスはその鍵で接続できる
- 秘密鍵のファイル → 1。登録されず、中身は画面にも記録にも出ない

### admin.service-key.revoke

サービスの公開鍵を失効させる。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin revoke-service-key --id <鍵の番号>` |
| 副作用 | あり。元に戻せない。その鍵で張ってある接続も切れる |

`id` は登録のときの番号で、[一覧](#adminservice-linklist)でも見られる。成功の文は `service key revoked: <project> (id: …)`。
もう失効していても同じ文で 0。無ければ `Key not found` で 1。

受け入れケース:

- 使っている鍵 → 0。1 秒以内に、そのサービスの接続が切れる

### admin.service-link.allow

一方のサービスが、もう一方を呼んでよいかを決める。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin allow-service-link` |
| 副作用 | あり。[つないでよい組](service-link.md#service-linkpairallow)を変える |

| 引数 | 必須 | 値域 |
|---|---|---|
| `--from`、`--to` | 必須 | 呼ぶ側と、呼ばれる側の `key` |
| `--allowed` | 必須 | `true` か `false` |

逆向きは変えない。両方から呼ぶときは、向きごとに二回実行する。成功の文は `service link allowed: <from> -> <to>`、
`false` なら `service link refused: <from> -> <to>`。どちらかの登録が無ければ `Project not found`、
同じ `key` なら `from and to must differ` で 1。

受け入れケース:

- `--allowed true` → 0。張ってある接続のまま、その向きだけ呼べるようになる

### admin.service-link.list

登録した鍵と、つないでよい組を見る。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin list-service-links` |
| 副作用 | なし。記録のファイルにも残さない |

`keys:` の後に鍵を一行ずつ (`usable`、`expired`、`revoked` のどれか、`key`、`id`、`fingerprint`、期限)、
`pairs:` の後に組を一行ずつ (`<from> -> <to>`。前からある双方向の組は `<->`) 出す。公開鍵そのものは出さない。

受け入れケース:

- 鍵も組も無い → 0。`keys:` と `pairs:` だけ

## project の資格を作るコマンド

Cernere の DB と Excubitor の Vault の両方に、同じ資格を書く。Vault の応答を待つので、段の様子を返せるようにしてある。
実装: `native/src/app/operator_tools.cpp`、`project_schema.cpp`

共通の決まり:

- DB の取引を開いたまま Vault へ書き、Vault が全部成功してから DB を確定する。Vault が失敗すれば DB は元のまま。
- **Vault に書けた後で DB の確定が失敗すると、Vault だけが新しくなる。** 途中で止めたときも同じ。もう一度
  `admin.project-secret.rotate` を実行すれば揃う。
- 成功の文は `Project credentials saved to Excubitor Vault and Cernere DB`。**秘密は画面にも記録にも出さない。**

| 引数 | 必須 | 内容 |
|---|---|---|
| `--service` | 必須 | Vault の値を結び付けるサービスのコード |
| `--vault-project` | 任意 | プロジェクトの Vault の番号。省くと共有の Vault |
| `--env-prefix` | 任意 | 保存する名前の先頭。英大文字、数字、`_` |

| 失敗 | 条件 | 復旧 |
|---|---|---|
| `Set EXCUBITOR_URL or EXCUBITOR_PORT to the loopback Excubitor management endpoint` | 場所が無い、または同じ機械でない | 設定する |
| `Invalid Vault credential prefix` | `--env-prefix` の形 | 直す |
| `Vault credential save failed; Cernere DB was not updated` | Vault のどれかの要求が失敗 | Vault の状態を見て、やり直す |

### admin.project.register

新しいサービスを Cernere に登録する。止めてある project なら、有効に戻す。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin register-project --file <定義の JSON>`。チェーン ([`--json`](#段の様子を受け取る)) |
| 副作用 | あり。project とデータの表を作り、Vault に資格を書く |
| `waitMs` / `timeoutMs` | 1000 / 120000。設定の受け取りと Vault の 4 回で最長 50 秒。残りは DB の分 |
| `durable` / `cancel` | `false` / `none`。Vault へ書き始めた後は、元に戻す手段が無い |

`--file` は必須で、`project.key` のある JSON の object。止めてある project を登録すると、資格と Vault には触れず、
**定義をファイルの中身で丸ごと置き換えて**、`Project reactivated; existing credentials and Vault bindings unchanged` を出す。

| 失敗 | 条件 | 復旧 |
|---|---|---|
| `The definition file cannot be read`、`The definition file must be a JSON object with project.key` | ファイルの誤り | 直す |
| `Project '<key>' already exists` | 有効な project がある | 資格だけなら `admin.project-secret.rotate` |
| `Invalid definition: …` | 定義の誤り | 直す |

```text
project-register
├─ settings                       足りない設定を受け取る
├─ define       after settings    定義を確かめ、表と資格を用意する (まだ確定しない)
├─ save-vault   after define      Vault に書く
│  ├─ read-bindings                          今の結び付けを読む
│  ├─ write-bindings   after read-bindings   足りない名前を足す
│  ├─ write-id         after write-bindings  ID を書く
│  └─ write-secret     after write-id        秘密を書く
└─ commit       after save-vault  DB を確定する
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限の時間 |
|---|---|---|---|---|---|---|
| `settings` | - | 必須 | なし。値は秘密 | `script-env` の種類 (`unreachable` は再試行可) | `excubitor` | 10 秒 |
| `define` | `settings` | 必須 | `key:文字列, reactivated:真偽` | `already-exists`、`definition-invalid` (再試行不可) | 自分 | DB の一文ごとに 30 秒 |
| `save-vault` | `define` | 必須 | なし | `child-failed` | 自分 | 子の合計 40 秒 |
| `read-bindings` | - | 必須 | なし | `vault-refused` (再試行可)。残るものは無い | `excubitor` | 10 秒 |
| `write-bindings` | `read-bindings` | 必須 | `changed:真偽` | `vault-refused`。結果が不明なら `effect` は `unknown` | `excubitor` | 10 秒 |
| `write-id` | `write-bindings` | 必須 | なし | 同じ | `excubitor` | 10 秒 |
| `write-secret` | `write-id` | 必須 | なし。値は秘密 | 同じ | `excubitor` | 10 秒 |
| `commit` | `save-vault` | 必須 | `clientId:文字列` | `commit-failed`。Vault は新しいまま | 自分 | 30 秒 |

- 深さは 3、単位は最大 9 (根を含む)。有効に戻すだけのときは `save-vault` の子を作らない。
- `save-vault` の途中の失敗では、書けた分が Vault に残る。書き込みの答えが来なければ、根の `effect` は `unknown` になる。
- 根の `data`: `key:文字列, reactivated:真偽`。
- **今は、Vault を待つ間ずっと `managed_projects` の書き込みを止めている。** その間、ほかの project の登録と定義の更新が待たされる。

受け入れケース:

- 新しい `key` → 0。画面に秘密は出ない
- Vault が 500 を返す → 1。project は作られていない
- 有効な `key` → 1。`already exists`。Vault は変わらない

### admin.project-secret.rotate

project の秘密を作り直す。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin rotate-project-secret --project <key>`。チェーン (`--json`) |
| 副作用 | あり。前の秘密では token を取れなくなり、Vault の値も変わる。資格の世代が上がり、前の秘密で受け取った project token と `/ws/project` の接続も使えなくなる |
| `waitMs` / `timeoutMs` | `admin.project.register` と同じ |
| `durable` / `cancel` | `false` / `none` |

`--project` は必須。無ければ `Project not found`。
根の段の名前は `project-secret-rotate`。ほかは `admin.project.register` と同じ木で、`define` が「秘密を作り、行を書き換える」に変わる。

作り直した後は、そのサービスを入れ直して新しい秘密を使わせる。

受け入れケース:

- ある project → 0。前の秘密での `auth.project.login` は 401。前に受け取った token での操作も通らない
- 無い project → 1。Vault は変わらない

### project の資格の切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | `--json` を付けなければ、全部終わるまで待って、一行だけ出す |
| 今の相手 | `cli` |
| `--json` で変わること | どこまで書けたかが、単位ごとに見える。失敗のときに Vault だけ新しいかどうかも分かる |
| 並べて動かす間 | 引数、終了コード、成功の文は変えない |

## 拠点の移行

DB の全部を一つのファイルに書き出し、別の拠点で取り込む。子プロセス (`pg_dump`、`pg_restore`) と、全部の表の数え上げを待つので、
段の様子を返せるようにしてある。Linux だけで動く。実装: `native/src/app/site_data.cpp`

共通の決まり:

- 失敗は `site-data: <種類> (<詳細>)` の形で、詳細は無いこともある。
- 接続先の DB は `DATABASE_URL` で決まる。DB の名前は小文字の英字か `_` で始まる名前に限る。
- **ファイルには利用者の情報が全部入る。** 本人だけが読める権限で作る。運んだ後は消す。

どちらにもある失敗:

| 種類 | 条件 | 復旧 |
|---|---|---|
| `invalid_arguments` | 絶対パスでない、`--sha256` の形 | 直す |
| `invalid_config` | 接続先か、道具の設定の誤り | 設定を直す |
| `file_failed` | ファイルの読み書きの失敗 (容量など) | 場所を空けてやり直す |
| `tool_failed` | 道具が動かない、または失敗。標準エラーに道具の最後の 2 KiB を出す (パスワードは伏せる) | 出た文を見る |
| `tool_timeout` | 道具が期限に間に合わない | 下の「時間の上限」を見る |

### 時間の上限

| 対象 | 今の上限 |
|---|---|
| `pg_dump`、`pg_restore` | コマンドの開始から 13 分。過ぎたら止める |
| DB への一文 (表一つの数え上げなど) | 13 分。接続は 15 秒 |
| ファイルの検査 (sha256) と写し | **無い** |
| 全体 | **無い**。Excubitor から呼ぶときは、Excubitor が 15 分で止める |

数え上げは表ごとの一文なので、表の数だけ重なりうる。**前の段が長引いて 13 分を過ぎると、道具は動かずに `tool_timeout` になる。**

### admin.site-data.export

今の DB の全部を、一つのファイルに書き出す。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin export-data --output <絶対パス>`。チェーン (`--json`) |
| 副作用 | あり。ファイルを一つ作る。DB は変えない |
| `waitMs` / `timeoutMs` | 1000 / 900000。Excubitor の 15 分に合わせた。この期限を守るのは `--json` のときだけ |
| `durable` / `cancel` | `false` / `cooperative`。止めたら作りかけのファイルを消す |

成功の文は `[site-data-export] exported N tables (B dump bytes)`。**ファイル全体の sha256 は出ない**ので、取り込みに渡す値は自分で計算する。

| 種類 | 条件 | 復旧 |
|---|---|---|
| `output_exists` | 出力か、作業のファイル `<出力>.pgdump.partial` がもうある。前の中断の残りのこともある | 中身を確かめて消すか、別の名前にする |
| `database_changed` | 書き出しの間に行の数が変わった | サービスを止めてからやり直す |

```text
site-data-export
├─ check-output                      出力先に何も無いことを確かめる
├─ count-before   after check-output 表ごとに行を数える
├─ dump           after count-before pg_dump を動かす
├─ count-after    after dump         もう一度数えて比べる
└─ write-bundle   after count-after  見出しを付けて、出力に書く
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限の時間 |
|---|---|---|---|---|---|---|
| `check-output` | - | 必須 | なし | `output-exists` (再試行不可) | 自分 | 無い (一瞬で終わる) |
| `count-before` | `check-output` | 必須 | `tables:整数` | `database-failed` (再試行可) | 自分 | 表一つに 13 分。全体は無い |
| `dump` | `count-before` | 必須 | なし | `tool-failed`、`tool-timeout` | 子プロセス `pg_dump` | 開始から 13 分 |
| `count-after` | `dump` | 必須 | なし | `database-changed` (サービスを止めれば再試行可) | 自分 | 表一つに 13 分。全体は無い |
| `write-bundle` | `count-after` | 必須 | `bytes:整数, sha256:文字列` | `file-failed` | 自分 | 無い |

- 深さは 2、単位は 6 (根を含む)。並列に進むものは無い。表ごとの数え上げは単位にしない。
- どの単位が失敗しても、作りかけのファイルを消すので `effect` は `none`。合図か取り消しで止めたときも消す。
- 根の `data`: `tables:整数, bytes:整数, sha256:文字列`。`sha256` は、取り込みの `sha256` にそのまま渡せる。
- 途中の結果は、進み具合を見せるためだけに使う。

片付ける前に終わらせたとき (合図を 2 回、強制終了) に残るもの: `<出力>.pgdump.partial`、または書きかけの `<出力>`。次に同じ名前で実行すると `output_exists` になる。

受け入れケース:

- 同じ出力へ二回 → 二回目は `output_exists`。一回目のファイルはそのまま
- 書き出しの間に行が増える → `database_changed`。ファイルは残らない
- `pg_dump` が 3 で終わる → `tool_failed (pg_dump exit 3)`。ファイルは残らない

### admin.site-data.import

書き出したファイルで、DB を置き換える。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-admin import-data --input <絶対パス> --sha256 <64 桁の小文字の 16 進>`。チェーン (`--json`) |
| 副作用 | あり。**今の DB の名前を変えて残し**、同じ名前の新しい DB に復元する。Redis (ログインの状態) は運ばない |
| `waitMs` / `timeoutMs` | 1000 / 900000。根拠は `admin.site-data.export` と同じ。元に戻す時間も中に含める |
| `durable` / `cancel` | `false` / `cooperative`。置き換えの途中なら、元の DB に戻してから止まる |

成功の文は `[site-data-import] imported N tables`。前の DB があれば `; previous database kept as <DB 名>_backup_<UTC の日時>` が付く。
残した DB は自動では消えない。サービスを止めてから実行する。
接続が残っていると、名前を変えられずに `Script operation failed; values are not displayed` で終わる (DB は元のまま)。

| 種類 | 条件 | DB | 復旧 |
|---|---|---|---|
| `input_invalid` | ふつうのファイルでない (リンクも不可) | 触れていない | ファイルを確かめる |
| `sha256_mismatch`、`dump_sha256_mismatch` | 運ぶ間に壊れた、または違うファイル | 触れていない | 運び直す |
| `bundle_invalid`、`service_mismatch`、`format_unsupported` | Cernere の形でない、または版が違う | 触れていない | 書き出し直す |
| `restore_failed` | 残す名前がもう使われている | 触れていない | 一秒置いてやり直す |
| `row_count_mismatch` | 復元の後の行の数が、見出しと違う | 元に戻る | 書き出し直す |
| `tool_failed`、`tool_timeout` | `pg_restore` の失敗 | 元に戻る | 出た文を見る |
| `rollback_failed` | 元に戻すのに失敗。残した DB の名前が出る | **途中のまま** | 名前を手で戻す |

```text
site-data-import
├─ verify-input                      ファイルと見出しと中身を確かめる
└─ replace        after verify-input DB を置き換える。失敗したら元に戻す
   ├─ set-aside                      今の DB の名前を変えて残す
   ├─ restore     after set-aside    新しい DB を作り、pg_restore を動かす
   └─ count       after restore      行を数えて、見出しと比べる
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限の時間 |
|---|---|---|---|---|---|---|
| `verify-input` | - | 必須 | `tables:整数, bytes:整数` | `input-invalid`、`checksum-mismatch`、`bundle-invalid` (再試行不可)。残るものは無い | 自分 | 無い |
| `replace` | `verify-input` | 必須 | `backup:文字列か null` | `child-failed`。戻せば `effect` は `none`、戻せなければ `partial` | 自分 | 子の合計。無い |
| `set-aside` | - | 必須 | `backup:文字列か null` | `database-busy` (接続が残っている。再試行可) | 自分 | 一文に 13 分 |
| `restore` | `set-aside` | 必須 | なし | `tool-failed`、`tool-timeout` | 子プロセス `pg_restore` | 開始から 13 分 |
| `count` | `restore` | 必須 | `tables:整数` | `row-count-mismatch` (再試行不可) | 自分 | 表一つに 13 分。全体は無い |

- 深さは 3、単位は 6 (根を含む)。並列に進むものは無い。
- 根の `data`: `tables:整数, backup:文字列か null`。`replace` の下の単位の `effect` は `none` とし、残ったものは `replace` に書く。
- 元に戻す作業は `replace` が受け持ち、終わってから `replace` を終端にする。別の単位にすると、前の失敗で `skipped` になるため。

片付ける前に終わらせたとき (合図を 2 回、強制終了) に残るもの: 中身の途中の新しい DB と、`<DB 名>_backup_<日時>`。**このときは自動では戻らない。** 残った名前を確かめて、
新しい方を消し、残した方の名前を戻す。

受け入れケース:

- 前の DB がある → 0。前の DB が `_backup_` の名前で残る
- 一文字違う `--sha256` → `sha256_mismatch`。DB はそのまま
- 壊れた中身で見出しだけ正しい → `tool_failed (pg_restore exit 1)`。DB は元に戻る

### 拠点の移行の切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | `--json` を付けなければ、全部終わるまで待って、一行だけ出す |
| 今の相手 | `cli`。Excubitor の書き出しと取り込みは、まだこのコマンドを呼んでいない |
| `--json` で変わること | 今どの段かが見える。全体の期限が付く |
| 並べて動かす間 | 引数、終了コード、成功の文、ファイルの形は変えない |

## DB の更新

### database.migrate

まだ当てていない migration を、名前の順に当てる。サーバーは起動のときに当てないので、先に実行する。
実装: `native/src/app/migrate_main.cpp`、`native/src/io/migrate.cpp`

| 項目 | 内容 |
|---|---|
| 口 | `cernere-migrate [migration のフォルダ]`。チェーン (`--json`) |
| 認証と認可 | `DATABASE_URL` で表を作れること |
| 副作用 | あり。DB の形と、当てた記録 (`_migrations`) を変える |
| 使う相手 | `cli`、`native/deploy/cernere-container.sh` の `serve` と `migrate` |
| `waitMs` / `timeoutMs` | 1000 / 3600000。この期限を守るのは `--json` のときだけ。ほかは一文に 10 分だけで、全体の上限は無い |
| `durable` / `cancel` | `false` / `cooperative`。文と文の間でだけ止まる |

| 渡すもの | 必須 | 内容 |
|---|---|---|
| フォルダ | 任意 | 省くと、`../migrations`、`/app/migrations`、`./migrations` の順に探す |
| `DATABASE_URL` | 本番では必須 | 無いと、手元の開発用の接続先を使う。Excubitor には頼まない |
| `CERNERE_MIGRATIONS_SKIP` | 任意 | [飛ばす migration](../setup/server-bootstrap.md#新しい環境の-migration-利用先の-migration-を飛ばす) |

進み具合を `[migrate] …` の行で標準出力に出し、成功なら 0。失敗は標準エラーに `[migrate] fatal: <DB の文>` を出して 1。
記録のファイルには残さない。

- **一つの migration は、一つの取引ではない。** 途中の文で失敗すると、前の文は残り、そのファイルは当てたことにならない。次は最初の文からやり直す。
- 「もうある」という種類の失敗は、その文を飛ばして進む (`Skipped (<番号>)` の行が出る)。やり直しで止まらないため。
- 同時に二つ動かすのを防ぐ仕組みは無い。一つずつ動かす。
- **フォルダが無くても 0 で終わる** (`Migrations directory not found` と `Skipping migrations`)。場所の誤りは、この行を見て気付く。

```text
migrate
├─ prepare                   記録の表を用意し、改名の分を移す
└─ apply     after prepare   当てていないものを順に当てる
   └─ migration × 当てる数 (上限 200、順に一つずつ)
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限の時間 |
|---|---|---|---|---|---|---|
| `prepare` | - | 必須 | `pending:整数, renamed:整数` | `database-failed` (再試行可)、`manifest-invalid` (再試行不可) | 自分 | 一文に 10 分 |
| `apply` | `prepare` | 必須 | `applied:整数, skipped:整数` | `child-failed` | 自分 | 子の合計。無い |
| `migration`。`key` は migration の名前 | 一つ前の `migration` | 必須 | `skippedStatements:整数` | `statement-failed` (原因を直せば再試行可)。`effect` は `partial` | 自分 | 一文に 10 分。全体は無い |

- 根の `data`: `applied:整数, skipped:整数, remaining:整数`。`remaining` が 0 でなければ、もう一度実行する。
- `CERNERE_MIGRATIONS_SKIP` の誤りは、段を始める前に断る。
- 深さは 3、単位は最大 203。今の migration は全部で 78 なので、空の DB でも 81 で収まる。200 を超えたら、残りは次の実行に分ける。

受け入れケース:

- 全部当たっている → 0。`All N migrations already applied`
- 二つ目の文が失敗するファイル → 1。一つ目の文は残り、ファイルは記録されない
- `CERNERE_MIGRATIONS_SKIP` に知らない名前 → 1。どれも当てない

| 切り替え | 内容 |
|---|---|
| 今の口 | `--json` を付けなければ、当てるたびに一行出し、終わるまで待つ |
| 今の相手 | `cli` と、起動の sh。sh は終了コードだけを見る |
| `--json` で変わること | どの migration の何が失敗したかを、行の文を読まずに分けられる |
| 並べて動かす間 | 終了コードと `[migrate]` の行は残す |

## サーバー

実装: `native/src/app/server_main.cpp`、`preflight.cpp`

設定は環境変数だけで受ける。Excubitor から設定を受け取る仕組みは無く、足りなければ始まらない。

### server.run

サーバーを前面で動かし続ける。答えを返して終わるコマンドではないので、チェーンにしない。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-server` (引数なし) |
| 副作用 | あり。待ち受けを始める。期限の切れた本人確認の記録を片付け、必要なら OIDC の鍵を作る。migration は当てない |
| 使う相手 | `cli`、`native/deploy/cernere-container.sh serve` |

| 終了コード | 条件 |
|---|---|
| 0 | SIGINT か SIGTERM で止まった |
| 1 | 設定が足りない、DB か Redis に届かない、待ち受けられない |
| 64 | 知らない引数。`usage: cernere-server [--check]` を標準エラーに出す |

受け入れケース:

- 必須の設定が一つ無い → 1。文には名前だけが出て、値は出ない
- `cernere-server --port 1` → 64。待ち受けない

### server.check

同じ設定で起動できるかを、DB にも Redis にも書かずに調べる。`単発`。

| 項目 | 内容 |
|---|---|
| 口 | `cernere-server --check` |
| 副作用 | なし。利用者やサービスの要求は受けない。[サービス間の接続](service-link.md#待受)の設定があれば、口を別の名前と空いている port で一瞬だけ開けて閉じる。だれもつながせない |
| 使う相手 | `cli`、`native/deploy/cernere-container.sh check` |

調べた項目を一行ずつ `ok`、`warn`、`error` で標準出力に出し、最後に `check passed` か `check failed`。
`error` が一つでもあれば 1、無ければ 0。**`warn` だけなら 0 なので、行も読むこと。**
当てていない migration があるときも `warn` で、0 になる。秘密の値は出さない (待ち受ける場所と番号は出る)。

受け入れケース:

- 全部揃っている → 0。最後の行は `check passed`
- `DATABASE_URL` が無い → 1。`error settings: …` と `check failed`
- サービス間の接続の口を開けない (フォルダに書けない、この機械に無いアドレス) → 1。`error service link: …`。
  決めた port がもう使われているかは見ない (動いている Cernere の隣で流せるようにするため)
