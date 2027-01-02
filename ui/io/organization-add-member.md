# 組織に人を入れる (`organization-add-member`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

リーダー以上の人が使えます。自分より上の役割は付けられません。

開く所: `#organization-add-member`。Cernere 自身の画面でだけ開ける

受け取る値 (`#organization-add-member?名前=値`): `id`、`query`

必須パーツ:

- `member-search`: 入れたい人を、名前かログイン ID で探します。
- `member-candidates`: 見つかった人を、役割を決めて入れます。

## 読む

### `users.search`

名前かログイン ID の一部で人を探す。10 人まで。段は `read`。使うパーツ: `member-candidates`

今の口: `WS /auth user.search`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `query` | 文字 | 必須 | `{$props.query}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].displayName` | 文字 | 必ず |
| `[].id` | 文字 | 必ず |
| `[].login` | 文字 | 必ず |

1 件も無い時: 「当たる人はいません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `query is required`: 探す文字を入れてください。
- `Query must be at least 2 characters`: 2 文字以上で探してください。

## 行う

### `members.add`

人を組織に入れる。段は `human`。行う前に確かめる。使うパーツ: `member-candidates`

今の口: `WS /auth member.add`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `role` | `owner` `admin` `maintainer` `leader` `member` | 任意 | 入力欄「役割」 |
| `organizationId` | 文字 | 必須 | `{$props.id}` |
| `userId` | 文字 | 必須 | `{id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `organizationId is required`: 組織が選ばれていません。
- `userId is required`: 人が選ばれていません。
- `Insufficient organization permissions`: この組織の人や役割を動かす権限がありません。
- `Cannot assign a role above your own`: 自分より上の役割は付けられません。

もう入っている人を入れると、訳の分からない断り (`Command failed`) になる。

## 移る先

`#organization`
