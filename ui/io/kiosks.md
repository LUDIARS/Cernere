# 会場の受付の機械 (`kiosks`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

会場に来た事を確かめる機械です。

開く所: `#kiosks`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `kiosk-list`: どの機械を信じているかを見て、なくした機械を止めます。

## 読む

### `kiosks.list`

会場の受付の機械の一覧。段は `read`。使うパーツ: `kiosk-list`

今の口: `GET /api/admin/onsite-kiosks`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `kiosks[].createdAt` | ISO 8601 の時刻 | 必ず |
| `kiosks[].label` | 文字 (空あり) | 必ず |
| `kiosks[].lanId` | 文字 | 必ず |
| `kiosks[].lanUrl` | 文字 | 必ず |
| `kiosks[].placeId` | 文字 | 必ず |
| `kiosks[].revokedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `kiosks[].status` | `active` `revoked` | 必ず |
| `kiosks[].updatedAt` | ISO 8601 の時刻 | 必ず |

1 件も無い時: 「登録した機械はありません。」

断り:

- `Missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Admin role is required`: 管理者だけが使えます。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。

## 行う

### `kiosks.revoke`

受付の機械を使えなくする。同じ名前では登録し直せない。段は `human`。行う前に確かめる。使うパーツ: `kiosk-list`

今の口: `POST /api/admin/onsite-kiosks/:id/revoke`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | `{lanId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Admin role is required`: 管理者だけが使えます。
- `Invalid lanId`: 受付の機械の名前の形が違います。
- `Onsite kiosk not found`: この受付の機械は見つかりません。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。

## 移る先

`#hub-admin`、`/onsite-kiosks`
