# 自分のデータ (`my-data`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

Cernere に登録されている、自分の名前とデータです。

開く所: `#my-data`、メニューにある。Cernere 自身の画面でだけ開ける

必須パーツ:

- `profile-name`: つながるサービスに出る名前を決めます。
- `profile-form`: 自分の紹介を直します。
- `profile-public`: ほかの人に見せる項目を決めます。
- `my-service-list`: どのサービスに自分のデータがあるかを確かめます。
- `face-list`: どの施設に顔認証を許しているかを見て、取り消します。

## 読む

### `me.get`

ログインしている人の名前、役割、外のアカウントとの連携。段は `read`。使うパーツ: `account-basic`、`profile-name`

今の口: `GET /api/auth/me`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `name` | 文字 | 必ず |
| `role` | 文字 | 必ず |

断り:

- `Unauthorized: No token provided`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Invalid or expired token`: ログインの期限が切れました。もう一度ログインしてください。
- `Unauthorized: User not found`: アカウントが見つかりません。

`email` は欄だけが残り、C++ 版ではいつも空。

### `profile.get`

自分のプロフィール。段は `read`。使うパーツ: `profile-form`、`profile-public`

今の口: `WS /auth profile.get`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `bio` | 文字 | 必ず |
| `expertise` | 文字の並び | 必ず |
| `hobbies` | 文字の並び | 必ず |
| `privacy.bio` | 真偽 | 無い時がある |
| `privacy.expertise` | 真偽 | 無い時がある |
| `privacy.hobbies` | 真偽 | 無い時がある |
| `privacy.roleTitle` | 真偽 | 無い時がある |
| `roleTitle` | 文字 | 必ず |

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

### `data.services`

自分のデータの欄を持つサービスと、入っている項目の数。段は `read`。使うパーツ: `my-service-list`

今の口: `WS /auth managed_project.overview`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].description` | 文字 | 必ず |
| `[].filledColumns` | 整数 | 必ず |
| `[].inUse` | 真偽 | 必ず |
| `[].key` | 文字 | 必ず |
| `[].name` | 文字 | 必ず |
| `[].totalColumns` | 整数 | 必ず |

1 件も無い時: 「データを登録しているサービスはまだありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `This account is locked.`: このアカウントは止められています。運用している人に連絡してください。
- `This account left its federation while the federation still uses its number. Rejoin or close the federation.`: 連携から抜けたアカウントの番号を、連携がまだ使っています。もう一度連携するか、連携を終えてください。

### `faces.list`

顔認証に同意した施設。段は `read`。使うパーツ: `face-list`

今の口: `GET /api/identity/face-consent/status`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `items[].at` | ISO 8601 の時刻 | 必ず |
| `items[].facilityId` | 文字 | 必ず |
| `items[].reconsentRequired` | 真偽 | 必ず |

1 件も無い時: 「顔認証の同意はありません。」

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Invalid face consent request`: 施設が正しく選ばれていません。読み直してください。

施設の名前は返らない。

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

### `profile.update`

役割、自己紹介、得意分野、趣味を直す。渡した項目だけが変わる。段は `write`。使うパーツ: `profile-form`

今の口: `WS /auth profile.update`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `roleTitle` | 文字 | 任意 | 入力欄「役割」 |
| `bio` | 文字 | 任意 | 入力欄「自己紹介」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `roleTitle and bio must be strings`: 役割か自己紹介の形が違います。
- `expertise and hobbies must be arrays of strings`: 得意分野と趣味の形が違います。

### `profile.set-words`

得意分野と趣味を、区切った文字で保存する。段は `write`。使うパーツ: `profile-form`

**Cernere (C++) に、まだ口が無い。** 宣言の入力欄が送れるのは文字だけである。今の口は組か並びで受け、画面の側で作り直している (`profile.update` の `expertise` と `hobbies`)。 想定する口: `WS /auth profile.update_words`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `expertise` | 文字 (空あり)、1000 文字まで | 必須 | 入力欄「得意分野」 |
| `hobbies` | 文字 (空あり)、1000 文字まで | 必須 | 入力欄「趣味」 |

答えの中身は使わない。行えたかどうかだけを見る。

「,」か「、」で区切り、前後の空白を落とす。空なら全部消す。

### `profile.set-public`

プロフィールの項目ごとに、ほかの人に見せるかを決める。4 つ全部を渡す。段は `write`。使うパーツ: `profile-public`

今の口: `WS /auth profile.update_privacy`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `privacy` | 組 | 必須 | `{"roleTitle":false,"bio":"{$reads.profile.privacy.bio}","expertise":"{$reads.profile.privacy.expertise}","hobbies":"{$reads.profile.privacy.hobbies}"}`、`{"roleTitle":true,"bio":"{$reads.profile.privacy.bio}","expertise":"{$reads.profile.privacy.expertise}","hobbies":"{$reads.profile.privacy.hobbies}"}`、`{"roleTitle":"{$reads.profile.privacy.roleTitle}","bio":false,"expertise":"{$reads.profile.privacy.expertise}","hobbies":"{$reads.profile.privacy.hobbies}"}`、`{"roleTitle":"{$reads.profile.privacy.roleTitle}","bio":true,"expertise":"{$reads.profile.privacy.expertise}","hobbies":"{$reads.profile.privacy.hobbies}"}`、`{"roleTitle":"{$reads.profile.privacy.roleTitle}","bio":"{$reads.profile.privacy.bio}","expertise":false,"hobbies":"{$reads.profile.privacy.hobbies}"}`、`{"roleTitle":"{$reads.profile.privacy.roleTitle}","bio":"{$reads.profile.privacy.bio}","expertise":true,"hobbies":"{$reads.profile.privacy.hobbies}"}`、`{"roleTitle":"{$reads.profile.privacy.roleTitle}","bio":"{$reads.profile.privacy.bio}","expertise":"{$reads.profile.privacy.expertise}","hobbies":false}`、`{"roleTitle":"{$reads.profile.privacy.roleTitle}","bio":"{$reads.profile.privacy.bio}","expertise":"{$reads.profile.privacy.expertise}","hobbies":true}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `privacy object is required`: 見せる項目の形が違います。

渡した組で丸ごと置き換わる。

### `faces.revoke`

施設での顔認証の同意を取り消す。施設の端末にある顔のデータも消える。段は `human`。行う前に確かめる。使うパーツ: `face-list`

今の口: `DELETE /api/identity/face-consent?facilityId=`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `facilityId` | 文字 | 必須 | `{facilityId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Invalid face consent request`: 施設が正しく選ばれていません。読み直してください。

## 移る先

`#account-delete`、`#data-stop`、`#my-service`
