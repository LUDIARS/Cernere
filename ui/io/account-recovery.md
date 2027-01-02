# アカウントの回復 (`account-recovery`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

端末もリカバリー QR も無くした人に、管理者が渡すリンクです。

開く所: `#account-recovery`。Cernere 自身の画面でだけ開ける

受け取る値 (`#account-recovery?名前=値`): `id`

必須パーツ:

- `recovery-link`: 本人だと確かめた人が、また入れるようにします。

## 行う

### `recovery-links.issue`

アカウントの回復リンクの元になる印を出す。15 分間、1 回だけ使える。段は `human`。行う前に確かめる。使うパーツ: `recovery-link`

今の口: `WS /auth account_recovery.issue`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `userId` | 文字 | 必須 | 入力欄「利用者の番号」 |
| `revokeAllExistingPasskeys` | 真偽 | 必須 | `true` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `expiresAt` | ISO 8601 の時刻 | 必ず |
| `grantId` | 文字 | 必ず |
| `token` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `Invalid recovery selection`: 利用者の番号の形が違います。
- `Select either all passkeys or specific passkeys`: 失効させるパスキーの選び方が違います。
- `An active administrator and existing target user are required`: 利用者が見つからないか、管理者の許可がありません。

行う前に、この端末のパスキーで確かめる (`account_recovery.issue` の証明)。 `token` は、この答えでしか見られない。回復リンクは「Cernere のアドレス + `/recover#token=` + `token`」で、今は画面の側で組み立てている。

### `recovery-links.revoke`

出した回復リンクを取り消す。段は `human`。行う前に確かめる。使うパーツ: `recovery-link`

今の口: `WS /auth account_recovery.revoke`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `grantId` | 文字 | 必須 | `{$result.grantId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `Invalid recovery selection`: 利用者の番号の形が違います。
- `Administrator required`: 管理者だけが使えます。

行う前に、この端末のパスキーで確かめる (`account_recovery.revoke` の証明)。

## 移る先

`#hub-admin`、`#reviews`
