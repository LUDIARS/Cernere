---
title: 外部アカウントの連携の API
type: interface
service: cernere
domain: authentication
status: implemented
---

# 外部アカウントの連携の API

ログイン済みの利用者が、GitHub、Google、Discord のアカウントを自分のアカウントに結び付け、外すための口を定める。
結び付けた外部アカウントでログインすることはできない。`state` の扱いと理由は
[認証フロー一覧](./auth-flows.md#7-discord-account-link--unlink) にある。共通の拒否は [README](./README.md#共通の拒否) にある。

`<provider>` は `github`、`google`、`discord` のどれか。

実装: `native/src/app/oauth_link.cpp`、`native/src/app/google_oidc.cpp` (外す口は `native/src/app/auth_http.cpp`)

## 画面から始める操作

どちらも `単発` で、使う相手は `browser` (Cernere の画面)。`X-Cernere-Action-Proof` ヘッダには、
操作の直前にパスキーで確かめて得た一回限りの証明を入れる。

### account.link.start

連携を始め、外部サービスの許可の画面の URL を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/link` |
| 認証と認可 | 利用者の access token。パスキーがあれば `oauth.link` の証明も要る |
| 副作用 | あり。連携の記録を Redis に 600 秒残し、`cernere_csrf_state` の cookie (600 秒、`HttpOnly`、`SameSite=Lax`) を付ける |
| 使う相手 | `browser` (Cernere の画面) |
| 回数の上限 | 利用者ごとに 60 秒に 20 回 |

要求は `provider:文字列`、必須。応答 (200) は `authorizationUrl:文字列`。cookie を受け取った同じブラウザで開く。
求める範囲は本人の確認だけで、GitHub は `read:user`、Google は `openid profile`、Discord は `identify`。

| status | 条件 | 復旧 |
|---|---|---|
| 403 | 証明が無い、期限切れ、使用済み、ほかの操作か事業者のもの | もう一度パスキーで確かめる |
| 503 | この事業者の設定が無い | 運用者が設定を入れる |

| 入力 | 期待結果 |
|---|---|
| パスキーの無い利用者の `{"provider":"github"}` | 200 と cookie |
| パスキーのある利用者が、証明なしで | 403 |
| 表に無い `provider` | 400 |

### account.link.remove

連携を外す。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/unlink` |
| 認証と認可 | 利用者の access token と `oauth.unlink` の証明。有効なパスキーを一つ以上持つこと |
| 副作用 | あり。外部の ID を消す。Google では保存済みのトークンも消す。Google と Discord では、確かめ済みのログイン通知の宛先を、最後の知らせを送る準備をしてから外す |
| 使う相手 | `browser` (Cernere の画面) |

要求は `provider:文字列`、必須。応答 (200) は `ok: true`。結び付いていなくても 200 になる。

| status | 条件 | 復旧 |
|---|---|---|
| 403 | 証明が使えない、または有効なパスキーが無い | パスキーを登録し、もう一度確かめる |

| 入力 | 期待結果 |
|---|---|
| 正しい証明と、結び付いた事業者 | 200 |
| ほかの事業者のために得た証明 | 403 |

## 外部サービスからの戻り

### account.link.callback

外部サービスの許可の画面から戻ったブラウザを受け、本人を確かめて結び付け、Cernere の画面へ送り返す。

| 項目 | 内容 |
|---|---|
| 口 | `GET /auth/<provider>/callback` |
| 答え方 | `単発`。外部サービスの応答を待つが、OAuth の決まりでブラウザに転送を返す口なので、形を変えられない |
| 認証と認可 | `state` が cookie と同じで、`account.link.start` の記録が残っていること。始めた後に利用者が失効していないこと |
| 副作用 | あり。連携の記録を使い切り、外部の ID を利用者に書く。事業者のトークンは保存しない |
| 使う相手 | `browser` (GitHub、Google、Discord の画面からの戻り) |
| 最長の待ち | 事業者への要求が 1 回 10 秒までで、最大 2 回。GitHub と Discord は code の交換と本人の情報、Google は code の交換と署名の鍵で、どれも 20 秒 |

要求は query の `code` と `state` で、どちらも文字列、必須。

応答は、失敗も含めてすべて 302 で、JSON は返さない。結果は転送先の query で分かる。

| 結果 | 転送先 (Cernere の画面からの相対) |
|---|---|
| 結び付けた | `?linked=<provider>` |
| 別の利用者に結び付いている (GitHub、Google) | `?authError=<文言>` |
| 別の利用者に結び付いている (Discord) | `?linkError=discord_already_linked` |
| そのほかの失敗 (GitHub、Discord) | `?authError=<文言>` |
| そのほかの失敗 (Google) | `/login/google/callback?error=<文言>` |

失敗の条件は、`state` の不一致、記録の期限切れ (600 秒) か使用済み、`code` が無い、事業者との交換の失敗、利用者の失効。
どれも何も結び付けずに終わる。やり直すときは `account.link.start` から始める。

| 入力 | 期待結果 |
|---|---|
| 始めたブラウザでの戻り | 302、`?linked=<provider>` |
| 別のブラウザ (cookie が無い) | 302、失敗の転送先。事業者へは問い合わせない |
| 同じ戻りをもう一度 | 302、失敗の転送先 |

### account.login.retired

外部アカウントでのログインの、廃止した入口。

| 項目 | 内容 |
|---|---|
| 口 | `GET /auth/github/login`、`GET /auth/google/login` |
| 答え方 | `単発` |
| 認証と認可 | なし |
| 副作用 | なし (認証の記録だけ) |
| 使う相手 | `actio`、`schedula` (画面に残ったリンク) |

常に 302 で、パスキーでのログインを案内する文言を付けて返す。GitHub は `?authError=<文言>`、Google は
`/login/google/callback?error=<文言>`。query は読まない。Discord にはこの口が無く、404 になる。

| 入力 | 期待結果 |
|---|---|
| `GET /auth/google/login` | 302。事業者へは送らない |
| `GET /auth/discord/login` | 404 |
