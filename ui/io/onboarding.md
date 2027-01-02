# はじめの設定 (`onboarding`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

新しく始めた人が、初めに決める物です。上から順に済ませます。

開く所: `#onboarding`。Cernere 自身の画面でだけ開ける

受け取る値 (`#onboarding?名前=値`): `from`、`pairing`

必須パーツ:

- `profile-name`: つながるサービスに出る名前を決めます。
- `recovery-code-issue`: 端末をなくしても、アカウントを取り戻せるようにします。
- `pairing-start`: ほかの端末からも入れるようにします。
- `alert-target`: 覚えの無いログインに気付けるようにします。

## 読む

### `me.get`

ログインしている人の名前、役割、外のアカウントとの連携。段は `read`。使うパーツ: `profile-name`

今の口: `GET /api/auth/me`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `name` | 文字 | 必ず |

断り:

- `Unauthorized: No token provided`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Invalid or expired token`: ログインの期限が切れました。もう一度ログインしてください。
- `Unauthorized: User not found`: アカウントが見つかりません。

`email` は欄だけが残り、C++ 版ではいつも空。

### `signup.for-return`

戻り先のサービスが、初めに聞く項目。段は `read`。使うパーツ: `signup-form`

今の口: `WS /auth signup_fields.for_return`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `returnTo` | 文字、4096 文字まで | 必須 | `{$props.from}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `fields` | 並び | 無い時がある |
| `fields[].column` | 文字 | 無い時がある |
| `fields[].filled` | 真偽 | 無い時がある |
| `fields[].help` | 文字 (空あり) | 無い時がある |
| `fields[].input` | `text` `textarea` `select` `tabs` `boolean` `number` | 無い時がある |
| `fields[].label` | 文字 | 無い時がある |
| `fields[].options` | 並び (空あり) | 無い時がある |
| `fields[].options[].label` | 文字 | 無い時がある |
| `fields[].options[].value` | 文字 | 無い時がある |
| `fields[].placeholder` | 文字 (空あり) | 無い時がある |
| `fields[].required` | 真偽 | 無い時がある |
| `fields[].sharedWith` | 文字の並び (空あり) | 無い時がある |
| `fields[].value` | 形の決まらない値 | 無い時がある |
| `fields[].visibleTo` | 文字の並び (空あり) | 無い時がある |
| `fields[].visibleWhen` | 組 | 無い時がある |
| `projectKey` | 文字 | 無い時がある |
| `serviceName` | 文字 | 無い時がある |

1 件も無い時: 「入れる物はありません。」

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `returnTo is required`: 戻り先が分かりません。

戻り先のサービスが分からない時は `null` を返す。

### `recovery-code.status`

リカバリー QR があるか、始まっている回復があるか。段は `read`。使うパーツ: `recovery-code-issue`

今の口: `POST /api/auth/passkey/recovery-code-status`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `hasActiveCode` | 真偽 | 必ず |

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Invalid user access token`: ログインの期限が切れました。もう一度ログインしてください。

### `pairing.status`

追加する端末が、どこまで進んだか。段は `read`。使うパーツ: `pairing-approve`

今の口: `POST /api/auth/passkey/device-pairing-status`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `pairingId` | 文字 | 必須 | `{$props.id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `candidateLabel` | 文字 | 無い時がある |
| `state` | `waiting` `candidate` `approved` `rejected` `expired` | 必ず |

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `pairingId is required`: QR を出し直してください。
- `Pairing not found`: この QR は見つかりません。出し直してください。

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

### `profile.set-name`

表示名を変える。段は `write`。使うパーツ: `profile-name`

今の口: `WS /auth profile.set_display_name`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `displayName` | 文字、80 文字まで | 必須 | 入力欄「表示名」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `displayName must be 1-80 characters`: 表示名は 1 から 80 文字にしてください。

### `signup.set-field`

サービスで使う情報を 1 つだけ保存する。段は `write`。使うパーツ: `signup-field`

**Cernere (C++) に、まだ口が無い。** 今の口 (`signup_fields.save`、`consent.decide`) は、項目の名前がサービスごとに違う組で受ける。宣言の form は、名前の決まった欄しか作れない。 想定する口: `WS /auth signup_fields.set_field`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `value` | 文字 (空あり)、2000 文字まで | 必須 | 入力欄「{$props.field.label}」、入力欄「{$props.field.label} (数字)」 |
| `projectKey` | 文字、128 文字まで | 必須 | `{$props.service}` |
| `column` | 文字、128 文字まで | 必須 | `{$props.field.column}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `This service does not ask for sign-up fields`: このサービスは、入力を求めていません。
- `signup_field_invalid`: 入れた値が、この項目に合いません。

真偽は `true` `false`、数は数字の文字で受ける。`null` は消す。必須を空にしたら断る。

### `recovery-code.issue`

リカバリー QR を作る。前の QR と、始まっている回復は使えなくなる。段は `human`。行う前に確かめる。使うパーツ: `recovery-code-issue`

今の口: `POST /api/auth/passkey/recovery-code-issue`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `code` | 文字 | 必ず |
| `issuedAt` | ISO 8601 の時刻 | 必ず |

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `A recovery code already exists; reissue it from your profile`: リカバリー QR は、もう作ってあります。読み直してから、作り直してください。
- `Recovery code is invalid or can no longer be used`: リカバリー QR を作れません。管理者のアカウントでは使えません。

行う前に、この端末のパスキーで確かめる (`recovery_code.issue` の証明)。 作ってすぐの人 (`canIssueWithoutProof`) には証明を求めない。`code` は、この答えでしか見られない。管理者のアカウントは作れない。

### `pairing.create`

別の端末にパスキーを作るための QR の中身を出す。180 秒で使えなくなる。段は `human`。行う前に確かめる。使うパーツ: `pairing-start`

今の口: `POST /api/auth/passkey/device-link`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `pairingId` | 文字 | 必ず |
| `url` | 文字 | 必ず |

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `User not found`: 利用者が見つかりません。

`url` には 1 回だけの印が入っている。この答えでしか見られない。

### `pairing.approve`

追加する端末に出た 4 桁の番号を照らして、その端末のパスキーを使えるようにする。段は `human`。行う前に確かめる。使うパーツ: `pairing-approve`

今の口: `POST /api/auth/passkey/device-pairing-approve`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `matchCode` | 文字、4 文字まで | 必須 | 入力欄「追加する端末に出ている 4 桁の番号」 |
| `pairingId` | 文字 | 必須 | `{$props.id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `pairingId and the 4-digit number shown on the other device are required`: 追加する端末に出ている 4 桁の番号を入れてください。
- `No device is waiting for approval`: 承認を待っている端末がありません。
- `The number did not match too many times; start again`: 番号が続けて違ったので、止めました。QR を出し直してください。
- `The number does not match the one on the other device`: 番号が違います。追加する端末に出ている 4 桁を確かめてください。

行う前に、この端末のパスキーで確かめる (`passkey.pairing_approve` の証明)。 証明の相手は `approvalResource` の値。

### `pairing.reject`

端末の追加をやめる。やり直せる。段は `write`。使うパーツ: `pairing-approve`

今の口: `POST /api/auth/passkey/device-pairing-reject`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `pairingId` | 文字 | 必須 | `{$props.id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `pairingId is required`: QR を出し直してください。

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

`#access`、`#my-data`
