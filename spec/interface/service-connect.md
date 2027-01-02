---
title: サービスの自動接続
type: interface
service: cernere
domain: service-connect
status: implemented
---

# サービスの自動接続

同じ親ドメインのサービス (今は Concordia だけ) を、管理者がそのサービスを開いて Cernere でログインするだけで登録し、鍵を渡す。
そのあとのログインにも、同じ画面と同じ番号を使う。C++ 版だけ。共通の決まりは [README](./README.md#共通の決まり) にある。

実装: `native/src/app/service_connect.cpp`、`screen_connect.cpp`
試験: `native/tests/app_service_connect_tests.cpp`、`live_service_connect_tests.cpp`。本物の Concordia との通しは、Concordia の `native/tests/e2e/cernere_link.mjs`

## 1. 流れ

```
人のブラウザ          サービス                         Cernere
   │ 画面を開く ────→ │                                  │
   │ ←── /connect へ │ (state と PKCE の challenge)      │
   │ ─────────────────────────────── /connect ────────→ │ 管理者か、つながっているか
   │ ←──────────────────────── 番号 (60 秒、1 回だけ) ── │ 初回だけ「つなぐ」を 1 回押す
   │ 番号を運ぶ ────→ │ ── 番号 + PKCE の元の値 ───────→ │ 登録し、鍵を 1 回だけ返す
   │ ←──── 画面 ──── │ ── operator.login ─────────────→ │ セッションを出す
```

## 2. 画面

`/connect?service=concordia&host=<名前>&state=<サービスの控え>&code_challenge=<PKCE S256>[&client_id=<登録の番号>]`

| 来たとき | 見えるもの |
|---|---|
| ログインしていない | Cernere のログイン。済むと戻ってくる |
| 管理者ではない | 「管理者だけが使えます。」。何も起きない |
| 名前が親ドメインの下に無い・値の形が違う | 理由。サービスへは戻さない |
| まだ登録が無い | つなぐ相手の名前と、「つなぐ」「やめる」 |
| 登録があり、`client_id` が合う | 何も押さずに、そのままログインへ進む |
| 登録があるのに、`client_id` が無いか合わない | 「つなぎ直す」。パスキーで確かめる。前の鍵は使えなくなる |

戻り先は `https://<名前>/auth/cernere/callback` に決まっていて、要求では変えられない。付くのは `code` か `error=denied`、`state`、鍵の受け渡しなら `first=1`。
ほかのサイトの枠の中には出せない。

### 初回に 1 回押してもらう理由

登録すると、そのサービスは Cernere の利用者を確かめられる相手として残る。押さずに進むと、同じドメインの下の別の名前を用意した人が、管理者にアドレスを開かせるだけで登録できてしまう。
相手の名前を見て押すのは、この登録のときの 1 回だけ。

## 3. 守ること

| ID | 守ること |
|---|---|
| CR-CONNECT-INV-01 | 登録と鍵の作り直しは、今この時も有効な管理者の操作からだけ始まる。番号を出すときと使うときの両方で確かめる |
| CR-CONNECT-INV-02 | 番号は 60 秒で 1 回だけ。出したときの名前・使い道・PKCE に合わない試みでも消える。Redis には hash だけを置く |
| CR-CONNECT-INV-03 | 鍵の平文は、サービスのサーバからの要求への応答に 1 回だけ出る。ブラウザ・アドレス・記録には出ない |
| CR-CONNECT-INV-04 | つなげるのは、親ドメインの下の、Cernere 自身ではない名前だけ |
| CR-CONNECT-INV-05 | 同じ名前の登録はいつも 1 つ。生きている登録の鍵を替えるには、パスキーの確かめが要る |
| CR-CONNECT-INV-06 | `cop_` のセッションは使うたびに照らす。管理者でなくなる、止められる、認証の設定が変わる、登録が止まる、のどれでも終わる |

登録の鍵は `concordia-` と、名前の SHA-256 の先頭 10 字。名前は管理者だけが書ける項目 `connected_host` に入る。サービス自身は変えられない。

## 4. 口

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`service-connect.about`](#service-connectabout) | `GET /api/auth/service-connect/about` | なし | なし | `concordia` |
| [`service-connect.redeem`](#service-connectredeem) | `POST /api/auth/service-connect/redeem` | 番号と PKCE の元の値 | あり。登録するか鍵を作り直す | `concordia` |
| [`service-connect.describe`](#画面の操作) | `/auth` の `service_connect.describe` | 管理者 | なし | `browser` |
| [`service-connect.link`](#画面の操作) | `service_connect.link` | 管理者 | あり。番号を出す | `browser` |
| [`service-connect.relink`](#画面の操作) | `service_connect.relink` | 管理者と、パスキーの証明 (`service_connect.relink`、対象は名前) | あり。番号を出す | `browser` |
| [`service-connect.login`](#画面の操作) | `service_connect.login` | 管理者 | あり。番号を出す | `browser` |
| [`operator-session.login`](#operator-sessionlogin) | `/ws/project` の `operator.login` | この仕組みで登録した project。番号と PKCE の元の値 | あり。セッションを Redis に書く | `concordia` |
| [`operator-session.verify`](#operator-sessionverify) | `operator.verify` | token を受け取った project だけ | なし | `concordia` |
| [`operator-session.logout`](#operator-sessionlogout) | `operator.logout` | 同じ | あり。token を消す | なし |

### service-connect.about

つなぐ画面の場所を返す。応答は `connectUrl:文字列`。使えない設定なら 404 `service_connect_off`。

受け入れケース: `FRONTEND_URL` が `https://id.example.com` → `https://id.example.com/connect` ／ `http://localhost:5173` → 404

### service-connect.redeem

鍵を受け取る。要求は `code`、`codeVerifier`、`host` (どれも必須)。応答は `projectKey`、`clientId`、`clientSecret`、`loginCode`。
`loginCode` は、続けて [`operator-session.login`](#operator-sessionlogin) に出す番号 (60 秒)。接続元ごとに 60 秒に 20 回まで。

| 状態 | `code` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `service_connect_code` | 番号が無い・使った・切れた・合わない | 画面からやり直す |
| 401、403 | なし | 番号を出したあとに、管理者でなくなったか、認証の設定が変わった | 同じ |
| 409 | `service_connect_exists` | 先に登録された | 画面からやり直すと「つなぎ直す」になる |
| 409 | `service_connect_taken` | 同じ鍵の登録が、別の使い方で先にある | 管理者が登録を確かめる |

受け入れケース: 同じ番号で 2 回 → 1 回目だけ成功 ／ 2 つの番号を同時に → 登録は 1 つ、片方は 409 ／ 別の名前の `host` → 401 で、登録は無い

### 画面の操作

要求は `service`、`host`、`codeChallenge`、`clientId`。`describe` は `registered` と `linked`、ほかは `code` を返す。番号を出しただけでは、登録も鍵の作り直しも起きない。

### operator-session.login

要求は `code` と `codeVerifier`。応答は `operatorToken` (`cop_` と 43 字) と `session`。project ごとに 60 秒に 60 回まで。

#### 本人照会の追加契約（隔離候補）

| session の項目 | 確認する内容 |
|---|---|
| `issuer`, `userId` | Cr の設定済み HTTPS issuer と本人 UUID。受信側は事前に信頼した発行元に完全一致することを確かめる |
| `projectKey`, `role`, `scope` | 認証済みの宛先、Cr の有効な `admin`、固定の `operator:identity`（本人照会だけ） |
| `tenantKind`, `tenantId`, `membershipRole` | `personal` は本人 UUID と null。`organization` は組織 UUID と現在の所属役割。両者を区別し、組織名や先頭の所属を使わない |
| `authTime`, `authExpiresAt`, `expiresAt` | Unix 秒。元の本人確認時刻、元の access token と該当する WS 期限の早い方、さらに番号発行から最長 12 時間に制限した期限。引換えや照会で延長しない |
| `authEpoch`, `mfaRevision`, `credentialGeneration`, `revocationGeneration` | 本人、追加認証、サービス鍵の世代と、セッションごとの不透明な比較値。最後の値は完全一致で比べる。単独での認証には使えない |

新規の自動登録は `operator_tenant=personal` を明記する。組織として利用するには Cr 管理者が既存の操作証明付き `managed_project.update_schema` で `operator_tenant` に組織 UUID を指定する。
既存の登録でこの指定が欠ける場合も、管理者が明示するまで発行を拒否する。サービス自身の申告で変更できない。再リンクで個人用に戻さない。
元の認証記録、発行元、所属、世代を確認できないときは再認証が必要。古い番号と旧形式のセッションも拒否する。登録、所属、本人と連携元の行版も比較する。役割を元に戻したり、脱退後に同じ役割で再加入したりしても旧資格は復活しない。行版は短命の比較専用。プロフィール変更など認可以外の更新でも再認証を求めることがある。

#### 再リンクと失効の順序

- 番号を Redis の GETDEL で先に消費する。競合や中断でも戻さない。再試行には新しい番号が必要。
- 本人・所属・登録・接続資格を PostgreSQL の REPEATABLE READ で照合する。判定の基準は最初の読取りのスナップショット。該当行を共有ロックし、ロック待ちの間に変更が確定した場合は拒否する。セッション照会は最後に Redis の同じ記録が残っていることも確認する。
- 再リンクは登録行を更新ロックし、元の世代との一致、鍵更新、更新後の世代と期限の確認を単一トランザクションで行う。新しいログイン番号は Redis に有効期限付きで準備し、DB コミット後にだけ渡す。確定前に失敗したら鍵更新をロールバックし、準備済みの番号を破棄する。既存接続を閉じるのも確定後に限る。
- 確定後の通信断や COMMIT 応答喪失では結果が不明になり得る。Cc は旧鍵での状態を確認し、不明時は処理を止める。再接続に新しい鍵が必要なら、本人が改めて正規の再リンクを行う。

受信側は認証した Cr へ `operator.verify` を送り、上記の全項目を照合する。応答の欠落、期限切れ、不一致、失効、Cr 不通時は停止する。
この情報だけで所有者権限や書込みを付与しない。Celeritas 側の接続・相手鍵・操作・契約版との照合、書込み直前の再確認、新しい接続での再発行は別途結合試験が必要。

### operator-session.verify

要求は `operatorToken`。応答は `session` の中身。使うたびに、登録と本人の今の状態を照らす。

| `message` | 条件 |
|---|---|
| `Operator session expired or revoked` | 期限切れ、取り消し済み、形が違う、別の project |
| `Operator authorization changed` | 元の認証、発行元、登録、所属、役割、世代の不足または変更 |
| `System admin required` | 管理者でなくなったか、利用を止められた |
| `Operator login is only available to a connected service` | 自動接続で登録したサービスではない |

### operator-session.logout

要求は `operatorToken`。応答は `revoked:true`。

## 5. 設定

ふつうは何も足さない。`FRONTEND_URL` の 1 つ上のドメイン (`https://id.example.com` なら `example.com`) の下の名前をつなげる。
違うドメインにするときだけ `CERNERE_CONNECT_DOMAIN` を書く ([設定の一覧](../setup/config-reference.md))。
画面を出すので、`CERNERE_WEB_PORT` の口が公開されていること。DB の移行は無い。

止めるときは、`/admin/services` でその登録を止める。サービスは入れなくなり、次に管理者がつなぐと、同じ登録が新しい鍵で戻る。
