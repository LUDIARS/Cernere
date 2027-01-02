# 最近の出来事 (`security-events`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

覚えの無い事があれば、端末をログアウトさせ、覚えの無いパスキーを消してください。

開く所: `#security-events`

受け取る値 (`#security-events?名前=値`): `before`

必須パーツ:

- `event-list`: アカウントに起きた事を、時刻の順に確かめます。

## 読む

### `events.list`

アカウントに起きた事。新しい順に 50 件ずつ。段は `read`。使うパーツ: `event-list`

今の口: `WS /auth security_event.list`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `only` | `login` | 任意 | `{$props.only}` |
| `before` | 文字 | 任意 | `{$props.before}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `events[].createdAt` | ISO 8601 の時刻 | 必ず |
| `events[].detail.device` | 文字 | 無い時がある |
| `events[].id` | 文字 | 必ず |
| `events[].ip` | 文字 (空あり) | 必ず |
| `events[].kind` | 文字 | 必ず |
| `events[].severity` | `normal` `high` `critical` | 必ず |
| `more` | 真偽 | 必ず |

1 件も無い時: 「記録はありません。」

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `only must be login`: 絞り込みの値が違います。
- `before must be an event id`: 続きの場所が正しくありません。初めから読み直してください。

## 移る先

`#devices`、`#hub-login`、`#security-events`
