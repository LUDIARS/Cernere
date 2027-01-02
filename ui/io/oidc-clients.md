# OIDC クライアント (`oidc-clients`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

Cernere のログインを使う、外のサービスです。

開く所: `#oidc-clients`

必須パーツ:

- `oidc-client-list`: どのサービスが Cernere でログインしているかを見ます。
- `oidc-key-state`: 署名の鍵が足りているかを確かめます。

## 読む

### `oidc.list`

Cernere のログインを使う、外のサービス (OIDC クライアント) の一覧。段は `read`。使うパーツ: `oidc-client-list`

今の口: `WS /auth oidc_client.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].clientId` | 文字 | 必ず |
| `[].isActive` | 真偽 | 必ず |
| `[].lastUsedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `[].mcpOnly` | 真偽 | 必ず |
| `[].name` | 文字 | 必ず |
| `[].scopes` | 文字の並び | 必ず |

1 件も無い時: 「登録した物はまだありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。

### `oidc-keys.status`

ログインの証明に署名する鍵の名前。鍵そのものは返さない。段は `read`。使うパーツ: `oidc-key-state`

今の口: `WS /auth oidc_keys.status`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `enabled` | 真偽 | 必ず |
| `keys[].current` | 真偽 | 必ず |
| `keys[].kid` | 文字 | 必ず |

1 件も無い時: 「鍵はありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。

## 移る先

`#hub-admin`、`#oidc-client`、`#oidc-client-new`
