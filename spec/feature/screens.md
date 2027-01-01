---
title: 画面の配信
type: feature
service: cernere
domain: web-frontend
status: implemented
---

# 画面の配信

Cernere の画面は、C++ のサーバ自身が組み立てて配る。Node も、画面だけの別のプロセスも要らない。

実装: `native/src/app/browser*`、`native/src/app/screen*`、`native/web/`

## 1. 口

`CERNERE_WEB_PORT` を設定すると、`127.0.0.1` のそのポートで、画面と、公開してよい API と WebSocket を開く。公開はトンネルや中継から行う。
設定しなければ開かない。設定は[設定の一覧](../setup/config-reference.md)にある。

| 要求 | 答え |
|---|---|
| `GET /login` など | 外側の HTML。人のデータは入らない |
| `POST /screen/<アドレス>` | その画面の中身の HTML。ログインと役割は、API と同じ所で確かめる |
| `GET /assets/<版>/…` | 実行ファイルに入れた CSS と script。版は中身から決まるので、画面とサーバの版はずれない |
| `/api/*`、`/auth`、`/ws/project`、`/.well-known/*`、`/oidc/*` の決まった名前 | もう一方の口と同じ API |
| `/api/health`、`/health` | 404。同じ機械の管理だけが使う |

ほかのサービスの画面の中に出せるのは、ログイン、登録、確認の画面だけ。相手は登録したサービスの `composite_origins` に限り、一覧を読めない間は 503 にする。

## 2. 外側の HTML

ログインの前に開く画面は、決まった HTML と、動きを付ける script でできている。動きが付くまでは押せない。

| アドレス | 画面 |
|---|---|
| `/login`、`/composite/login`、`/composite/callback` | Cernere とサービスへのログイン |
| `/start` | 新しく始める。V.O.B の Discord のリンク (`?vob=`) もここ |
| `/recover`、`/recover/qr` | 回復リンクと、リカバリー QR |
| `/device-register` | 追加する端末で、QR を読んだあと |

ログインの置き場所は前の版と同じ (`cernere_session_kind`、`accessToken`、`refreshToken`、`user`、端末の HttpOnly cookie) なので、ログインしている人はそのまま使える。
サービスごとの端末の登録 (IndexedDB) も同じ物を読む。

## 3. 画面の中身

ログインのあとの画面は、ブラウザが bearer token を付けて `POST /screen/<アドレス>` で中身を取り、その場で置き換える。フォームの操作も同じアドレスへ送る (`do` が操作の名前)。

| 応答 | 意味 |
|---|---|
| 200 の HTML | 中身。操作の結果の文も入る |
| 4xx の HTML | 断られた。理由を画面の上に出し、入れた値は残す |
| 200 の JSON | 別の画面へ移る (`go`)、サービスへ結果を渡す (`outcome`)、ログアウトした (`signedOut`)、開き直す (`reload`) |
| 401 | ログインが要る。ログインのあと、元のアドレスに戻る |
| 428 | もう一度パスキーで確かめる。`action` と `resource` の証明を付けて、同じ要求を送り直す |

中身を作る側は DB を直接読まない。`/auth` の操作と HTTP の認証 API を同じプロセスの中で呼ぶので、許可待ち、回数の上限、権限、証明、監査は API と同じになる。

## 4. 画面の一覧

| 見える人 | アドレス | 画面 |
|---|---|---|
| 許可された人 | `/` | 自分のデータ (名前、プロフィール、サービスが登録したデータ) |
| 許可された人 | `/data-optout` | サービスの権限と、データの停止 |
| 許可された人 | `/organizations` | 組織 (一覧、メンバー、役割)。GLab の組織では[在籍と GitHub](glab-membership-github.md) も |
| ログインした人 | `/devices`、`/onboarding`、`/profile`、`/access` | 端末とログイン、はじめの設定、名前とプロフィール、利用の申請 |
| ログインした人 | `/login-history` | ログイン履歴。自分がログインした時刻、端末、接続元の IP アドレスを、新しい順に 50 件ずつ |
| 管理者 | `/admin/services` | サービスの登録と、トークンの発行、作り直し、停止 |
| 管理者 | `/admin/access` | 利用者の審査と、回復リンク |
| 管理者 | `/connect` | [サービスの自動接続](../interface/service-connect.md)。サービスから来たときだけ開く |
| サービスから来た人 | `/consent`、`/oidc/consent` | 権限の確認 |
| 設定で決めた本人 | `/settings/concordia-approval` | [Concordia の初回設定](../../native/deploy/CONCORDIA_BIND.md) |

古いアドレスは今の画面へ移す: `/security` と `/passkeys/register` は `/devices`、`/account-recovery` は `/admin/access`、`/continue` と `/login/google/callback` は `/login`。

### 移していない画面

開くと「この画面はありません」と出る。サーバの側の API と保存したデータは、そのまま残っている。

| 前の画面 | 今の代わり |
|---|---|
| 会場のチェックイン (`/checkin`)、受付端末の管理 (`/onsite-kiosks`)、会場の Wi-Fi でのログイン、登録のときの会場の確認 | 無い。会場で登録しても、管理者の許可を待つ |
| アカウントの連携 (`/federate/*`、`/settings/federation`)、外のアカウントの連携 | 無い。済んだ連携は有効なまま |
| 追加の認証とログイン通知の設定、最近の出来事 | 作り直しを待つ。今の設定は有効なまま。ログインだけは `/login-history` で見られる |
| 企業の接続 (`/enterprise`)、workload (`/admin/workloads`)、Discord Bot の設定 (`/admin/discord-bot`)、OIDC のクライアント (`/oidc-clients`)、本社のテスト用アカウントの削除 | `cernere-admin` か、`/auth` の操作 |

## 5. 試験

- `app_browser_tests`・`live_browser_tests`: 口、埋め込んだファイル、ログインと役割と証明の要る所。
- `native/tests/journeys.sh`: ブラウザと仮想のパスキーで、ログインから管理者の操作、Concordia の二段の認可までを、公開のときと同じ https のアドレスで通す。
- `native/deploy/check-screens.sh`: 作ったコンテナだけで画面が配れること。
