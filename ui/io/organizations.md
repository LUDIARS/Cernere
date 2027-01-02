# 組織 (`organizations`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#organizations`、メニューにある。Cernere 自身の画面でだけ開ける

必須パーツ:

- `organization-list`: 自分が入っている組織と、自分の役割を見ます。
- `organization-create`: 足りない組織を作ります。

## 読む

### `organizations.list`

自分が入っている組織と、自分の役割。段は `read`。使うパーツ: `organization-list`

今の口: `WS /auth organization.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].description` | 文字 | 必ず |
| `[].id` | 文字 | 必ず |
| `[].myRole` | `owner` `admin` `maintainer` `leader` `member` | 必ず |
| `[].name` | 文字 | 必ず |
| `[].slug` | 文字 | 必ず |

1 件も無い時: 「入っている組織はまだありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

## 行う

### `organizations.create`

組織を作る。作った人がオーナーになる。段は `human`。行う前に確かめる。使うパーツ: `organization-create`

今の口: `WS /auth organization.create`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `name` | 文字 | 必須 | 入力欄「名前」 |
| `slug` | 文字 | 必須 | 入力欄「短い名前」 |
| `description` | 文字 | 任意 | 入力欄「説明」 |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `id` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `name is required`: 名前を入れてください。
- `slug is required`: 短い名前を入れてください。
- `Organization slug already exists`: 同じ短い名前の組織が、もうあります。

## 移る先

`#glab`、`#organization`
