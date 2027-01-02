# 組織 1 つ (`organization`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#organization`。Cernere 自身の画面でだけ開ける

受け取る値 (`#organization?名前=値`): `id`

必須パーツ:

- `organization-head`: どの組織を見ているかを確かめます。
- `member-list`: だれが、どの役割で入っているかを見て、直します。
- `organization-edit`: 名前を直すか、組織を消します。

## 読む

### `organizations.get`

1 つの組織。段は `read`。使うパーツ: `organization-edit`、`organization-head`

今の口: `WS /auth organization.get`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `organizationId` | 文字 | 必須 | `{$props.id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `createdAt` | ISO 8601 の時刻 | 必ず |
| `description` | 文字 | 必ず |
| `name` | 文字 | 必ず |
| `slug` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `organizationId is required`: 組織が選ばれていません。
- `Organization not found`: この組織は見つかりません。

自分に何ができるか (人を動かせるか、設定を直せるか) は返らない。

### `members.list`

組織の人。段は `read`。使うパーツ: `member-list`

今の口: `WS /auth member.list`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `organizationId` | 文字 | 必須 | `{$props.id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].displayName` | 文字 (空あり) | 必ず |
| `[].joinedAt` | ISO 8601 の時刻 | 必ず |
| `[].login` | 文字 (空あり) | 必ず |
| `[].role` | `owner` `admin` `maintainer` `leader` `member` | 必ず |
| `[].userId` | 文字 | 必ず |

1 件も無い時: 「この組織には、だれもいません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `organizationId is required`: 組織が選ばれていません。
- `Organization not found`: この組織は見つかりません。

### `organizations.presence`

組織の人が、いまつないでいるか。段は `read`。使うパーツ: `member-list`

今の口: `WS /auth organization.presence`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `organizationId` | 文字 | 必須 | `{$props.id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].online` | 真偽 | 必ず |
| `[].userId` | 文字 | 必ず |

1 件も無い時: 「いまはつないでいません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `organizationId is required`: 組織が選ばれていません。
- `Organization not found`: この組織は見つかりません。
- `Organization presence is not available in this server build`: この Cernere では、つないでいるかを調べられません。

### `me.get`

ログインしている人の名前、役割、外のアカウントとの連携。段は `read`。使うパーツ: `member-list`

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

### `members.set-role`

組織の中の役割を変える。段は `human`。行う前に確かめる。使うパーツ: `member-list`

今の口: `WS /auth member.update_role`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `role` | `owner` `admin` `maintainer` `leader` `member` | 必須 | 入力欄「役割」 |
| `organizationId` | 文字 | 必須 | `{$props.id}` |
| `userId` | 文字 | 必須 | `{userId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `organizationId is required`: 組織が選ばれていません。
- `userId is required`: 人が選ばれていません。
- `role is required`: 役割を選んでください。
- `Member not found`: この人は、もう組織にいません。
- `Insufficient organization permissions`: この組織の人や役割を動かす権限がありません。
- `Cannot assign a role above your own`: 自分より上の役割は付けられません。
- `Cannot change a member ranked above you`: 自分より上の役割の人は変えられません。

行う前に、この端末のパスキーで確かめる (`member.update_role` の証明)。

### `members.remove`

人を組織から外す。自分を渡すと、自分が抜ける。段は `human`。行う前に確かめる。使うパーツ: `member-list`

今の口: `WS /auth member.remove`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `organizationId` | 文字 | 必須 | `{$props.id}` |
| `userId` | 文字 | 必須 | `{userId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `organizationId is required`: 組織が選ばれていません。
- `userId is required`: 人が選ばれていません。
- `Member not found`: この人は、もう組織にいません。
- `Insufficient organization permissions`: この組織の人や役割を動かす権限がありません。
- `Cannot remove a member ranked above you`: 自分より上の役割の人は外せません。

行う前に、この端末のパスキーで確かめる (`member.remove` の証明)。 その組織での顔認証の同意も取り消される。

### `organizations.update`

組織の名前と説明を直す。段は `write`。使うパーツ: `organization-edit`

今の口: `WS /auth organization.update`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `name` | 文字 | 必須 | 入力欄「名前」 |
| `description` | 文字 | 任意 | 入力欄「説明」 |
| `organizationId` | 文字 | 必須 | `{$props.id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `organizationId is required`: 組織が選ばれていません。
- `name is required`: 名前を入れてください。
- `Organization not found`: この組織は見つかりません。

### `organizations.delete`

組織を消す。人の所属も消え、元に戻せない。段は `human`。行う前に確かめる。使うパーツ: `organization-edit`

今の口: `WS /auth organization.delete`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `organizationId` | 文字 | 必須 | `{$props.id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `System admin required`: 管理者だけが使えます。
- `organizationId is required`: 組織が選ばれていません。
- `Organization not found`: この組織は見つかりません。

行う前に、この端末のパスキーで確かめる (`organization.delete` の証明)。 その組織を施設にした、顔認証の同意も取り消される。

## 移る先

`#organization-add-member`、`#organizations`
