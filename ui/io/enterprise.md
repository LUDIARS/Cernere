# Cloudflare の企業認証 (`enterprise`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

Cernere で本人を確かめ、Cloudflare Access で企業のアプリの入口を守ります。

開く所: `#enterprise`

必須パーツ:

- `enterprise-list`: どのサービスを Cloudflare とつないでいるかを見ます。

## 読む

### `enterprise.list`

Cloudflare とつなぐ設定の全部と、選べる物。段は `read`。使うパーツ: `enterprise-list`

今の口: `WS /auth enterprise.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `connections[].isActive` | 真偽 | 必ず |
| `connections[].projectKey` | 文字 | 必ず |
| `connections[].teamDomain` | 文字 | 必ず |
| `connections[].updatedAt` | ISO 8601 の時刻 | 必ず |

1 件も無い時: 「つないだサービスはまだありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `Enterprise configuration could not be saved or loaded. Reload and check the selected registrations.`: 企業のつなぎ方を読み書きできませんでした。読み直して、選んだ物を確かめてください。

## 移る先

`#enterprise-connection`、`#enterprise-new`、`#hub-admin`、`#oidc-clients`
