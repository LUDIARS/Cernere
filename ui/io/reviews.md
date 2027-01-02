# 利用者の審査 (`reviews`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

決めるたびに、この端末のパスキーで確かめます。

開く所: `#reviews`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `review-list`: 申請した人を確かめて、許すか断り、覚えの無い人を止めます。

## 読む

### `access.list`

審査する人の一覧。登録の古い順に 200 人まで。段は `read`。使うパーツ: `review-list`

今の口: `WS /auth user_access.list`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `status` | `requests` `pending` `active` `locked` | 必須 | `{$state.status}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `items[].createdAt` | ISO 8601 の時刻 | 必ず |
| `items[].defaultDecision` | `reject` (空あり) | 必ず |
| `items[].displayName` | 文字 | 必ず |
| `items[].exception` | 真偽 | 必ず |
| `items[].registrationOrigin` | `venue` `discord_vob` `outside_venue` (空あり) | 必ず |
| `items[].request` | 組 (空あり) | 必ず |
| `items[].request.createdAt` | ISO 8601 の時刻 | 無い時がある |
| `items[].request.purpose` | 文字 | 無い時がある |
| `items[].revision` | 整数 | 必ず |
| `items[].status` | `pending` `active` `locked` | 必ず |
| `items[].userId` | 文字 | 必ず |
| `items[].vob.approvalWindowDays` | 整数 | 無い時がある |
| `items[].vob.guildJoinedAt` | ISO 8601 の時刻 (空あり) | 無い時がある |
| `items[].vob.requiresApproval` | 真偽 | 無い時がある |

1 件も無い時: 「当たる人はいません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `status must be requests, pending, active or locked`: 絞り込みの値が違います。
- `An active administrator is required`: 使える状態の管理者だけができます。

200 人を超えた分は、切れた印なしに落ちる。

### `me.get`

ログインしている人の名前、役割、外のアカウントとの連携。段は `read`。使うパーツ: `review-list`

今の口: `GET /api/auth/me`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `id` | 文字 | 必ず |

断り:

- `Unauthorized: No token provided`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Invalid or expired token`: ログインの期限が切れました。もう一度ログインしてください。
- `Unauthorized: User not found`: アカウントが見つかりません。

`email` は欄だけが残り、C++ 版ではいつも空。

## 行う

### `access.decide`

利用を許す、断る、止める、止めたのを解く。段は `human`。行う前に確かめる。使うパーツ: `review-list`

今の口: `WS /auth user_access.decide`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `userId` | 文字 | 必須 | `{userId}` |
| `decision` | `approve` `reject` `lock` `unlock` | 必須 | `approve`、`reject`、`lock`、`unlock` |
| `expectedRevision` | 整数 | 必須 | `{revision}` |
| `reasonCode` | 文字、64 文字まで | 必須 | `verified_out_of_band`、`not_verified`、`admin_lock`、`admin_unlock` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `userId, decision, expectedRevision and reasonCode are required`: 決める内容が足りません。読み直してください。
- `You cannot decide your own access`: 自分の許可は決められません。
- `An active administrator is required`: 使える状態の管理者だけができます。
- `User not found`: 利用者が見つかりません。
- `This account changed since you loaded it; reload and try again`: 開いた後に、この人の状態が変わっています。読み直してから、もう一度決めてください。
- `The last active administrator cannot be locked here`: 最後の管理者は止められません。
- `Cannot approve an account that is active`: この人は、もう許可されています。
- `Cannot approve an account that is locked`: この人は止めてあります。先に、止めたのを解いてください。
- `Cannot reject an account that is active`: この人は、もう許可されています。止める時は「止める」を使ってください。
- `Cannot reject an account that is locked`: この人は、もう止めてあります。
- `Cannot lock an account that is locked`: この人は、もう止めてあります。
- `Cannot unlock an account that is active`: この人は、止めてありません。
- `Cannot unlock an account that is pending`: この人は、まだ許可を待っています。

行う前に、この端末のパスキーで確かめる (`user_access.decide` の証明)。 止めると、その人の端末のログインは全部切れる。画面の口は、決めた後に、その人の開いている接続を切る (今は `ws_user_session.cpp` と `screen_admin.cpp` が切っている)。

## 移る先

`#account-recovery`、`#hub-admin`
