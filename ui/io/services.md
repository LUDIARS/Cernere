# サービスの登録 (`services`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

Cernere につながるサービスです。管理者だけが使えます。

開く所: `#services`

必須パーツ:

- `service-list`: どのサービスがつながっているかを見て、直すサービスを選びます。

## 読む

### `services.list`

登録したサービスの全部。止めた物も出る。段は `read`。使うパーツ: `service-list`

今の口: `WS /auth managed_project.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].connectionCount` | 整数 | 必ず |
| `[].description` | 文字 | 必ず |
| `[].isActive` | 真偽 | 必ず |
| `[].key` | 文字 | 必ず |
| `[].lastConnectedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `[].name` | 文字 | 必ず |

1 件も無い時: 「当たるサービスはありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

## 移る先

`#hub-admin`、`#service`、`#service-new`
