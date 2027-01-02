# GLab の在籍と GitHub (`glab`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

入会と OB への切り替えを記録し、GitHub のチームに反映します。GLab のリーダー以上の人が使えます。

開く所: `#glab`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `glab-member-list`: 入会と卒業を記録し、反映できていない人を見つけます。
- `glab-github`: 記録と GitHub の食い違いを見つけます。

## 読む

### `glab.list`

GLab の人の在籍と、GitHub に反映できているか。段は `read`。使うパーツ: `glab-member-list`

今の口: `WS /auth glab_membership.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `githubConfigured` | 真偽 | 必ず |
| `members[].alumniAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `members[].displayName` | 文字 | 必ず |
| `members[].githubLinked` | 真偽 | 必ず |
| `members[].githubSyncError` | 文字 (空あり) | 必ず |
| `members[].githubSyncedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `members[].joinedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `members[].status` | `student` `alumni` (空あり) | 必ず |
| `members[].userId` | 文字 | 必ず |

1 件も無い時: 「当たる人はいません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `GLab membership is not configured`: この Cernere では、GLab を設定していません。
- `GLab leader or above is required`: GLab のリーダー以上の人だけが使えます。

### `me.get`

ログインしている人の名前、役割、外のアカウントとの連携。段は `read`。使うパーツ: `glab-member-list`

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

### `glab.join`

入会を記録して、GitHub の在校生のチームに入れる。段は `human`。行う前に確かめる。使うパーツ: `glab-member-list`

今の口: `WS /auth glab_membership.join`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `userId` | 文字 | 必須 | `{userId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `GLab membership is not configured`: この Cernere では、GLab を設定していません。
- `GLab leader or above is required`: GLab のリーダー以上の人だけが使えます。
- `userId is required`: 人が選ばれていません。
- `You cannot change your own GLab status`: 自分の区分は変えられません。
- `Not a member of the GLab organization`: この人は GLab の組織にいません。
- `Already recorded as a GLab member`: もう入会を記録しています。

### `glab.graduate`

OB にして、GitHub のチームを替える。段は `human`。行う前に確かめる。使うパーツ: `glab-member-list`

今の口: `WS /auth glab_membership.graduate`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `userId` | 文字 | 必須 | `{userId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `GLab membership is not configured`: この Cernere では、GLab を設定していません。
- `GLab leader or above is required`: GLab のリーダー以上の人だけが使えます。
- `userId is required`: 人が選ばれていません。
- `You cannot change your own GLab status`: 自分の区分は変えられません。
- `Not a member of the GLab organization`: この人は GLab の組織にいません。
- `Record the GLab join first`: 先に、入会を記録してください。
- `Already an alumnus`: もう OB になっています。

### `glab.restore`

OB にしたのを、在校生に戻す。段は `human`。行う前に確かめる。使うパーツ: `glab-member-list`

今の口: `WS /auth glab_membership.restore_student`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `userId` | 文字 | 必須 | `{userId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `GLab membership is not configured`: この Cernere では、GLab を設定していません。
- `GLab leader or above is required`: GLab のリーダー以上の人だけが使えます。
- `userId is required`: 人が選ばれていません。
- `You cannot change your own GLab status`: 自分の区分は変えられません。
- `Not a member of the GLab organization`: この人は GLab の組織にいません。
- `Only an alumnus can be restored`: 在校生に戻せるのは、OB の人だけです。

### `glab.sync`

1 人の在籍を、GitHub のチームに反映し直す。段は `human`。行う前に確かめる。使うパーツ: `glab-member-list`

今の口: `WS /auth glab_membership.sync`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `userId` | 文字 | 必須 | `{userId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `GLab membership is not configured`: この Cernere では、GLab を設定していません。
- `GLab leader or above is required`: GLab のリーダー以上の人だけが使えます。
- `userId is required`: 人が選ばれていません。
- `No GLab membership record`: この人の在籍の記録がありません。

### `glab.reconcile`

記録と GitHub のチームを見比べる。何も変えない。段は `write`。使うパーツ: `glab-github`

今の口: `WS /auth glab_membership.reconcile`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `discrepancies[].displayName` | 文字 (空あり) | 必ず |
| `discrepancies[].githubLogin` | 文字 (空あり) | 必ず |
| `discrepancies[].kind` | `alumni_in_student_team` `student_missing` `alumni_missing` `student_in_alumni_team` `unknown_member` `unlinked` | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `GLab membership is not configured`: この Cernere では、GLab を設定していません。
- `GLab leader or above is required`: GLab のリーダー以上の人だけが使えます。
- `GitHub is not configured`: GitHub との連携を設定していません。

読むだけだが、人の数だけ GitHub に聞くので、押した時だけ動くように `write` にした。

### `glab.apply-settings`

GitHub の組織で、公開のリポを作れないようにする。段は `human`。行う前に確かめる。使うパーツ: `glab-github`

今の口: `WS /auth glab_membership.apply_org_settings`

渡す物は無い。

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `GLab membership is not configured`: この Cernere では、GLab を設定していません。
- `GLab leader or above is required`: GLab のリーダー以上の人だけが使えます。
- `System admin required`: 管理者だけが使えます。
- `GitHub is not configured`: GitHub との連携を設定していません。

## 移る先

`#organizations`
