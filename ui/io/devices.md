# パスキーと端末 (`devices`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#devices`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `passkey-list`: どのパスキーで入れるかを確かめ、覚えの無い物を消します。
- `device-list`: なくした端末や、覚えの無い端末をログアウトさせます。

## 読む

### `passkeys.list`

自分のパスキー。新しい順。段は `read`。使うパーツ: `passkey-list`

今の口: `POST /api/auth/passkey/list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `items[].backedUp` | 真偽 | 必ず |
| `items[].createdAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `items[].deviceType` | `singleDevice` `multiDevice` | 必ず |
| `items[].id` | 文字 | 必ず |
| `items[].lastUsedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `items[].nickname` | 文字 (空あり) | 必ず |

1 件も無い時: 「パスキーはまだありません。」

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。

### `devices.list`

ログインを保っている端末。段は `read`。使うパーツ: `device-list`

今の口: `WS /auth device_session.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `currentDeviceId` | 文字 | 無い時がある |
| `devices[].clientKind` | 文字 | 必ず |
| `devices[].createdAt` | ISO 8601 の時刻 | 必ず |
| `devices[].deviceId` | 文字 | 必ず |
| `devices[].expiresAt` | ISO 8601 の時刻 | 必ず |
| `devices[].lastUsedAt` | ISO 8601 の時刻 | 必ず |
| `enabled` | 真偽 | 必ず |

1 件も無い時: 「ログインを保っている端末はありません。」

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

`currentDeviceId` は、開いている WebSocket から調べる。画面の口から呼ぶ時は、今の C++ の画面と同じに、ログインの印 (`deviceId`) から入れる。

### `mfa.status`

追加の認証を登録しているか。段は `read`。使うパーツ: `mfa-state`

今の口: `GET /api/auth/mfa/status`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `totpAvailable` | 真偽 | 必ず |
| `totpEnabled` | 真偽 | 必ず |

断り:

- `User authentication required`: ログインが要ります。
- `User no longer exists`: アカウントが見つかりません。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。

登録は秘密の鍵と QR を見せるので、宣言に入れない。

## 行う

### `passkeys.delete`

パスキーを消す。そのパスキーで入った端末のログインも切れる。段は `human`。行う前に確かめる。使うパーツ: `passkey-list`

今の口: `POST /api/auth/passkey/delete`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字 | 必須 | `{id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `id is required`: 選ばれていません。読み直してください。
- `Passkey not found`: このパスキーは、もうありません。
- `The final passkey cannot be deleted`: 最後の 1 つのパスキーは消せません。

行う前に、この端末のパスキーで確かめる (`passkey.delete` の証明)。

### `devices.revoke`

端末のログインを切る。パスキーは消えない。段は `human`。行う前に確かめる。使うパーツ: `device-list`

今の口: `WS /auth device_session.revoke`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `deviceId` | 文字 | 必須 | `{deviceId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `deviceId is required`: 端末が選ばれていません。
- `Invalid device selection`: 端末が正しく選ばれていません。読み直してください。

行う前に、この端末のパスキーで確かめる (`device_session.revoke` の証明)。

### `devices.revoke-all`

この端末を含む全部の端末のログインを切る。段は `human`。行う前に確かめる。使うパーツ: `device-list`

今の口: `WS /auth device_session.revoke_all`

渡す物は無い。

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。

行う前に、この端末のパスキーで確かめる (`device_session.revoke_all` の証明)。

## 移る先

`#device-add`、`#hub-login`、`#login-history`、`/devices`
