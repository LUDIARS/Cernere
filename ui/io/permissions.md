# サービスの権限 (`permissions`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

初めてログインした時に確かめた、サービスへ渡す物です。

開く所: `#permissions`、メニューにある

必須パーツ:

- `permission-list`: どのサービスに渡しているかを見て、直すサービスを選びます。

## 読む

### `permissions.list`

権限を確かめたサービスの一覧。段は `read`。使うパーツ: `permission-list`

今の口: `WS /auth consent.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].decidedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `[].revokedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `[].satisfied` | 真偽 | 必ず |
| `[].serviceName` | 文字 | 必ず |
| `[].subjectKey` | 文字 | 必ず |
| `[].subjectKind` | `project` `oidc_client` | 必ず |

1 件も無い時: 「権限を確かめたサービスはまだありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

## 移る先

`#data-stop`、`#permission`、`#permissions`
