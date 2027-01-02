# データの停止 (`data-stop`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

登録したデータを消して、これからの書き込みも止めます。

開く所: `#data-stop`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `core-data-stop`: Cernere に書いた自分の紹介を消します。
- `module-stop-list`: サービスに渡したデータを、要る分だけ残して消します。

## 読む

### `data.stops`

自分が止めたデータの一覧。段は `read`。使うパーツ: `core-data-stop`

今の口: `WS /auth profile.list_optouts`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].categoryKey` | 文字 | 必ず |
| `[].optedOutAt` | ISO 8601 の時刻 | 必ず |
| `[].serviceId` | 文字 | 必ず |

1 件も無い時: 「止めていません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

ログインしているアカウントの分だけを返す。アカウントを連携している人の、サービスの分の記録は主の番号で残るので、ここに出ない事がある。

### `data.modules`

サービスに登録したデータのまとまりと、止めているか。段は `read`。使うパーツ: `module-stop-list`

**Cernere (C++) に、まだ口が無い。** 今の口は、項目を名前の組で返す。宣言の一覧が回せるのは並びだけなので、並びで返す口が要る。今は画面の側で並べ直している (`managed_project.my_data_all` と `profile.list_optouts` を合わせている、`screen_account.cpp`)。 想定する口: `WS /auth managed_project.my_modules`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `modules[].filled` | 整数 | 必ず |
| `modules[].id` | 文字 | 必ず |
| `modules[].labels` | 文字の並び | 必ず |
| `modules[].moduleKey` | 文字 | 必ず |
| `modules[].projectKey` | 文字 | 必ず |
| `modules[].projectName` | 文字 | 必ず |
| `modules[].stoppedAt` | ISO 8601 の時刻 (空あり) | 必ず |

1 件も無い時: 「サービスに登録したデータはありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `This account is locked.`: このアカウントは止められています。運用している人に連絡してください。
- `This account left its federation while the federation still uses its number. Rejoin or close the federation.`: 連携から抜けたアカウントの番号を、連携がまだ使っています。もう一度連携するか、連携を終えてください。

`id` は `<projectKey>:<moduleKey>`。止めた記録は、連携の主の番号で調べる。

## 行う

### `data.allow-core`

Cernere のプロフィールを、また入れられるようにする。段は `human`。行う前に確かめる。使うパーツ: `core-data-stop`

今の口: `WS /auth profile.remove_optout`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `serviceId` | `core` | 必須 | `core` |
| `categoryKey` | `personality` | 必須 | `personality` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `serviceId is required`: 止めるデータが選ばれていません。
- `categoryKey is required`: 止めるデータが選ばれていません。

### `data.stop-core`

Cernere のプロフィールを消して、止めた事にする。段は `human`。行う前に確かめる。使うパーツ: `core-data-stop`

今の口: `WS /auth profile.optout`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `serviceId` | `core` | 必須 | `core` |
| `categoryKey` | `personality` | 必須 | `personality` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `serviceId is required`: 止めるデータが選ばれていません。
- `categoryKey is required`: 止めるデータが選ばれていません。

止めた後も、本人は自分の画面から書ける。サービスには渡らない。

### `data.stop-module`

サービスに登録したデータのまとまりを消して、これからの書き込みも止める。段は `human`。行う前に確かめる。使うパーツ: `module-stop-list`

今の口: `WS /auth managed_project.optout`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `projectKey` | 文字 | 必須 | `{projectKey}` |
| `moduleKey` | 文字 | 必須 | `{moduleKey}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `projectKey is required`: サービスが選ばれていません。
- `moduleKey is required`: データのまとまりが選ばれていません。
- `This account is locked.`: このアカウントは止められています。運用している人に連絡してください。
- `This account left its federation while the federation still uses its number. Rejoin or close the federation.`: 連携から抜けたアカウントの番号を、連携がまだ使っています。もう一度連携するか、連携を終えてください。

### `data.allow-module`

止めたデータのまとまりに、また書けるようにする。消したデータは戻らない。段は `human`。行う前に確かめる。使うパーツ: `module-stop-list`

今の口: `WS /auth managed_project.remove_optout`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `projectKey` | 文字 | 必須 | `{projectKey}` |
| `moduleKey` | 文字 | 必須 | `{moduleKey}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `projectKey is required`: サービスが選ばれていません。
- `moduleKey is required`: データのまとまりが選ばれていません。
- `This account is locked.`: このアカウントは止められています。運用している人に連絡してください。
- `This account left its federation while the federation still uses its number. Rejoin or close the federation.`: 連携から抜けたアカウントの番号を、連携がまだ使っています。もう一度連携するか、連携を終えてください。

## 移る先

`#data-stop`、`#permissions`
