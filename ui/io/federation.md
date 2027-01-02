# アカウントの連携 (`federation`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

端末ごとに作ったアカウントを、1 人の利用者として束ねます。どれで入っても、サービスには同じ人として伝わります。

開く所: `#federation`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `federation-member-list`: 束ねたアカウントを見て、主を替え、要らない物を外します。

## 読む

### `federation.get`

連携しているアカウント。段は `read`。使うパーツ: `federation-member-list`

今の口: `POST /api/federation/describe`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `federationId` | 文字 (空あり) | 必ず |
| `members[].displayName` | 文字 (空あり) | 必ず |
| `members[].isPrimary` | 真偽 | 必ず |
| `members[].isSelf` | 真偽 | 必ず |
| `members[].joinedAt` | ISO 8601 の時刻 | 必ず |
| `members[].joinedVia` | `founder` `qr_new_device` `qr_existing_account` | 必ず |
| `members[].passkeyCount` | 整数 | 必ず |
| `members[].userId` | 文字 | 必ず |
| `revision` | 整数 | 必ず |

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。

## 行う

### `federation.set-primary`

主のアカウントを替える。サービスに出る名前と役割が変わる。段は `human`。行う前に確かめる。使うパーツ: `federation-member-list`

今の口: `POST /api/federation/set-primary`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `userId` | 文字 | 必須 | `{userId}` |
| `expectedRevision` | 整数 | 必須 | `{$reads.fed.revision}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `userId and expectedRevision are required`: アカウントが選ばれていません。読み直してください。
- `This account is not federated`: このアカウントは、どこともつないでいません。
- `The federation changed; reload and try again`: 開いた後に、連携が変わっています。読み直してから、もう一度行ってください。
- `The account is not part of this federation`: このアカウントは、もう連携していません。
- `Only the current primary account can choose the primary`: 主を替えられるのは、いまの主のアカウントだけです。
- `That account is already the primary`: もう主になっています。

行う前に、この端末のパスキーで確かめる (`federation.set_primary` の証明)。

### `federation.remove`

アカウントを連携から外す。自分を渡すと、自分が抜ける。段は `human`。行う前に確かめる。使うパーツ: `federation-member-list`

今の口: `POST /api/federation/remove`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `userId` | 文字 | 必須 | `{userId}` |
| `expectedRevision` | 整数 | 必須 | `{$reads.fed.revision}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `userId and expectedRevision are required`: アカウントが選ばれていません。読み直してください。
- `This account is not federated`: このアカウントは、どこともつないでいません。
- `The federation changed; reload and try again`: 開いた後に、連携が変わっています。読み直してから、もう一度行ってください。
- `The account is not part of this federation`: このアカウントは、もう連携していません。
- `Only the primary account can remove another account`: ほかのアカウントを外せるのは、主のアカウントだけです。

行う前に、この端末のパスキーで確かめる (`federation.remove` の証明)。

## 移る先

`#federation-add`、`#hub-login`
