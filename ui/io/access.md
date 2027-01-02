# 利用の許可 (`access`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#access`、メニューにある。Cernere 自身の画面でだけ開ける

必須パーツ:

- `access-request`: Cernere とつながるサービスを使う許可を、管理者に頼みます。

## 読む

### `access.status`

自分の利用の許可と、最後の申請。段は `read`。使うパーツ: `access-request`

今の口: `WS /auth user_access.status`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `request.createdAt` | ISO 8601 の時刻 | 無い時がある |
| `request.purpose` | 文字 | 無い時がある |
| `request.state` | `open` `approved` `rejected` `withdrawn` | 無い時がある |
| `status` | `pending` `active` `locked` | 必ず |

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

## 行う

### `access.withdraw`

出した申請を取り下げる。また申請できる。段は `write`。使うパーツ: `access-request`

今の口: `WS /auth user_access.withdraw`

渡す物は無い。

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

### `access.apply`

利用を申請する。管理者に届く。段は `human`。行う前に確かめる。使うパーツ: `access-request`

今の口: `WS /auth user_access.apply`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `purpose` | 文字、500 文字まで | 必須 | 入力欄「使いたいサービスと目的」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `purpose is required`: 使いたいサービスと目的を書いてください。
- `Describe how you will use Cernere (1-500 characters)`: 使いたいサービスと目的を、500 文字までで書いてください。
- `Only accounts waiting for approval can apply`: 申請できるのは、許可を待っている人だけです。
- `A request is already waiting for review`: もう申請しています。管理者の確かめを待ってください。

## 移る先

`#hub-login`、`#my-data`
