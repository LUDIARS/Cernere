# 拠点の認証 (`workloads`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

拠点どうしの通信を、Cernere が確かめます。登録と許しの一覧を読む口は無いので、番号は控えてください。

開く所: `#workloads`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `workload-grant-form`: 拠点に、要る事だけを許します。
- `workload-revoke-form`: 要らなくなった拠点と許しを止めます。

## 行う

### `workload.grant`

拠点に、別の拠点でしてよい事を 1 つ許す。段は `human`。行う前に確かめる。使うパーツ: `workload-grant-form`

今の口: `WS /auth workload_authority.grant`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `subject` | 文字、128 文字まで | 必須 | 入力欄「許しを受ける拠点」 |
| `audience` | 文字、128 文字まで | 必須 | 入力欄「相手の拠点」 |
| `action` | 文字、128 文字まで | 必須 | `monitor`、入力欄「する事」、`hq-config`、`bundle` |
| `resource` | 文字、256 文字まで | 必須 | `node:{$input.audience}`、入力欄「サービスのコード」、`service:{$input.resource}`、`service:concordia`、入力欄「リポ (持ち主/名前)」、`repository:{$input.resource}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `id` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Invalid workload grant`: 拠点の名前か、相手の形が違います。
- `System admin required`: 管理者だけが使えます。
- `Workload management unavailable`: 拠点の登録を読み書きできませんでした。同じ許しがもうあるか、拠点が登録されていません。

本物の口は `keys` (読んでよい秘密情報の名前) も受ける。許しの番号は、この答えでしか見られない。同じ許しがもうあると、`Workload management unavailable` になる。

### `workload.grant-keys`

拠点に、秘密情報を名前を決めて読ませる。段は `human`。行う前に確かめる。使うパーツ: `workload-grant-form`

**Cernere (C++) に、まだ口が無い。** 宣言の入力欄が送れるのは文字だけである。今の口は組か並びで受け、画面の側で作り直している (`workload_authority.grant` の `keys`)。 想定する口: `WS /auth workload_authority.grant_names`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `subject` | 文字、128 文字まで | 必須 | 入力欄「許しを受ける拠点」 |
| `audience` | 文字、128 文字まで | 必須 | 入力欄「相手の拠点」 |
| `service` | 文字、120 文字まで | 必須 | 入力欄「サービスのコード」 |
| `names` | 文字、65000 文字まで | 必須 | 入力欄「読んでよい秘密情報の名前」 |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `id` | 文字 | 必ず |

断り:

- `Invalid workload grant`: 拠点の名前か、相手の形が違います。
- `System admin required`: 管理者だけが使えます。
- `Workload management unavailable`: 拠点の登録を読み書きできませんでした。同じ許しがもうあるか、拠点が登録されていません。

`names` は 1 行に 1 つ、500 個まで。受けるのは名前だけで、秘密情報の中身は通らない。

### `workload.revoke-principal`

拠点の登録を失効させる。元に戻せない。段は `human`。行う前に確かめる。使うパーツ: `workload-revoke-form`

今の口: `WS /auth workload_authority.revoke_principal`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | 入力欄「拠点の名前 (例: site-a/monitor)」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Invalid revocation request`: 番号の形が違います。登録した時の結果に出た番号を入れてください。
- `System admin required`: 管理者だけが使えます。
- `Workload management unavailable`: 拠点の登録を読み書きできませんでした。同じ許しがもうあるか、拠点が登録されていません。

無い番号を渡しても、失効した事になる。

### `workload.revoke-key`

拠点の公開の鍵を失効させる。元に戻せない。段は `human`。行う前に確かめる。使うパーツ: `workload-revoke-form`

今の口: `WS /auth workload_authority.revoke_key`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | 入力欄「鍵の番号」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Invalid revocation request`: 番号の形が違います。登録した時の結果に出た番号を入れてください。
- `System admin required`: 管理者だけが使えます。
- `Workload management unavailable`: 拠点の登録を読み書きできませんでした。同じ許しがもうあるか、拠点が登録されていません。

無い番号を渡しても、失効した事になる。

### `workload.revoke-grant`

許した事を失効させる。元に戻せない。段は `human`。行う前に確かめる。使うパーツ: `workload-revoke-form`

今の口: `WS /auth workload_authority.revoke_grant`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | 入力欄「許しの番号」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Invalid revocation request`: 番号の形が違います。登録した時の結果に出た番号を入れてください。
- `System admin required`: 管理者だけが使えます。
- `Workload management unavailable`: 拠点の登録を読み書きできませんでした。同じ許しがもうあるか、拠点が登録されていません。

無い番号を渡しても、失効した事になる。

## 移る先

`#hub-admin`、`/admin/workloads`
