# ログイン通知 (`login-alerts`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#login-alerts`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `alert-target`: 覚えの無いログインに、すぐ気付けるようにします。

## 読む

### `alerts.list`

ログイン通知の宛先。段は `read`。使うパーツ: `alert-target`

今の口: `WS /auth login_alert.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `linked.discord` | 真偽 | 必ず |
| `targets` | 並び | 必ず |
| `targets[].channel` | `discord` | 必ず |
| `targets[].degraded` | 真偽 | 必ず |
| `targets[].verified` | 真偽 | 必ず |

1 件も無い時: 「通知していません。」

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `User not found`: 利用者が見つかりません。

Google (メール) の宛先は、C++ 版では持たない。

## 行う

### `alerts.verify`

届いた番号を照らして、通知を始める。段は `human`。行う前に確かめる。使うパーツ: `alert-target`

今の口: `WS /auth login_alert.verify`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、6 文字まで | 必須 | 入力欄「届いた 6 桁の番号」 |
| `channel` | `discord` | 必須 | `{channel}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `channel and code are required`: 届いた番号を入れてください。
- `Enter the 6-digit code`: 届いた 6 桁の番号を入れてください。
- `The code has expired; send a new one`: 番号の期限が切れました。送り直してください。
- `The code does not match`: 番号が違います。
- `User not found`: 利用者が見つかりません。

### `alerts.start`

宛先を足し、確かめの番号を Discord の DM で送る。段は `human`。行う前に確かめる。使うパーツ: `alert-target`

今の口: `WS /auth login_alert.start`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `channel` | `discord` | 必須 | `{channel}`、`discord` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `channel must be discord`: 使える宛先は Discord だけです。
- `User not found`: 利用者が見つかりません。
- `Link your Discord account first`: 先に、Discord と連携してください。
- `This notification target is already active`: この宛先には、もう通知しています。
- `Notification target changed; start again`: 送っている間に連携が変わりました。初めからやり直してください。
- `The confirmation message could not be delivered`: 確かめの番号を送れませんでした。時間を置いて、やり直してください。
- `Discord notifications are not configured`: この Cernere では、Discord への通知を設定していません。
- `Discord rate limited`: Discord が混み合っています。時間を置いて、やり直してください。
- `Discord cannot deliver a DM to this user`: Discord が、この人への DM を受け付けませんでした。DM を受け取る設定か確かめてください。
- `Discord did not open a DM channel`: Discord の DM を開けませんでした。時間を置いて、やり直してください。

行う前に、この端末のパスキーで確かめる (`login_alert.manage` の証明)。

### `alerts.remove`

この宛先への通知をやめる。段は `human`。行う前に確かめる。使うパーツ: `alert-target`

今の口: `WS /auth login_alert.remove`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `channel` | `discord` | 必須 | `{channel}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `channel must be discord`: 使える宛先は Discord だけです。
- `User not found`: 利用者が見つかりません。

行う前に、この端末のパスキーで確かめる (`login_alert.manage` の証明)。

## 移る先

`#hub-login`、`#linked-accounts`
