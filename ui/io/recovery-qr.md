# リカバリー QR (`recovery-qr`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

端末を全部なくした時に備えます。

開く所: `#recovery-qr`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `recovery-pending`: 覚えの無い回復に気付いて、止めます。
- `recovery-code-issue`: 端末をなくす前に、取り戻すための QR を作ります。

## 読む

### `recovery-code.status`

リカバリー QR があるか、始まっている回復があるか。段は `read`。使うパーツ: `recovery-code-issue`、`recovery-pending`

今の口: `POST /api/auth/passkey/recovery-code-status`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `hasActiveCode` | 真偽 | 必ず |
| `pendingRecovery` | 組 (空あり) | 必ず |
| `pendingRecovery.createdAt` | ISO 8601 の時刻 | 無い時がある |
| `pendingRecovery.device` | 文字 (空あり) | 無い時がある |
| `pendingRecovery.eligibleAt` | ISO 8601 の時刻 | 無い時がある |
| `pendingRecovery.requestId` | 文字 | 無い時がある |

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Invalid user access token`: ログインの期限が切れました。もう一度ログインしてください。

## 行う

### `recovery-code.cancel`

始まっている回復を取り消す。使われた QR も使えなくなる。段は `human`。行う前に確かめる。使うパーツ: `recovery-pending`

今の口: `POST /api/auth/passkey/recovery-request-cancel`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `requestId` | 文字 | 必須 | `{$reads.code.pendingRecovery.requestId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `requestId is required`: QR を出し直してください。
- `No recovery is pending`: 始まっている回復はありません。

行う前に、この端末のパスキーで確かめる (`recovery_request.cancel` の証明)。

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

## 移る先

`#hub-login`
