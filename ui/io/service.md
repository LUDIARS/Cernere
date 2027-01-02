# サービス 1 つ (`service`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#service`。Cernere 自身の画面でだけ開ける

受け取る値 (`#service?名前=値`): `key`

必須パーツ:

- `service-view`: 登録の中身と、つながり具合を確かめます。
- `service-key`: 鍵がもれた時に作り直し、使わないサービスを止めます。
- `service-column-list`: どんな利用者のデータを持つかを見ます。

## 読む

### `services.get`

1 つのサービスの登録と定義。段は `read`。使うパーツ: `service-key`、`service-view`

今の口: `WS /auth managed_project.get`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `clientId` | 文字 | 必ず |
| `createdAt` | ISO 8601 の時刻 | 必ず |
| `description` | 文字 | 必ず |
| `isActive` | 真偽 | 必ず |
| `key` | 文字 | 必ず |
| `name` | 文字 | 必ず |
| `updatedAt` | ISO 8601 の時刻 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `key is required`: サービスが選ばれていません。
- `Project not found`: このサービスは見つかりません。

`schemaDefinition` には、ここに書いていない項目 (権限の宣言など) も入る。

### `services.connections`

サービスのつながり具合。段は `read`。使うパーツ: `service-view`

今の口: `WS /auth managed_project.connections`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `projectKey` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `connectionCount` | 整数 | 必ず |
| `connections[].connectedAt` | ISO 8601 の時刻 | 必ず |
| `connections[].connectionId` | 文字 | 必ず |
| `lastConnectedAt` | ISO 8601 の時刻 (空あり) | 必ず |

1 件も無い時: 「いまはつながっていません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `projectKey is required`: サービスが選ばれていません。
- `Project not found`: このサービスは見つかりません。

### `services.list`

登録したサービスの全部。止めた物も出る。段は `read`。使うパーツ: `service-open`

今の口: `WS /auth managed_project.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].frontendUrl` | 文字 (空あり) | 必ず |
| `[].isActive` | 真偽 | 必ず |
| `[].key` | 文字 | 必ず |

1 件も無い時: 「開けません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

### `services.open-url`

サービスを開く道。登録した戻り先に合うかも確かめる。段は `read`。使うパーツ: `service-open`

今の口: `WS /auth managed_project.open_url`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `projectKey` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `url` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `projectKey is required`: サービスが選ばれていません。
- `Project not found`: このサービスは見つかりません。
- `Project is inactive`: このサービスは止まっています。
- `Project has no frontend_url configured`: このサービスには、開くアドレスが登録してありません。
- `Invalid Composite destination`: 登録してある戻り先と、サービスのアドレスが合いません。

### `services.columns`

サービスが持つ、利用者のデータの項目。段は `read`。使うパーツ: `service-column-list`

**Cernere (C++) に、まだ口が無い。** 今の口は、項目を名前の組で返す。宣言の一覧が回せるのは並びだけなので、並びで返す口が要る。今は画面の側で並べ直している (`managed_project.get` の `schemaDefinition.user_data.columns`)。 想定する口: `WS /auth managed_project.columns`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `columns[].deleted` | 真偽 | 必ず |
| `columns[].description` | 文字 (空あり) | 必ず |
| `columns[].module` | 文字 | 必ず |
| `columns[].name` | 文字 | 必ず |
| `columns[].type` | 文字 | 必ず |

1 件も無い時: 「利用者のデータの項目はありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Project not found`: このサービスは見つかりません。

## 行う

### `services.rotate-key`

サービスの鍵を作り直す。前の鍵はすぐ使えなくなる。段は `human`。行う前に確かめる。使うパーツ: `service-key`

今の口: `WS /auth managed_project.rotate_secret`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `clientId` | 文字 | 必ず |
| `clientSecret` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `System admin required`: 管理者だけが使えます。
- `key is required`: サービスが選ばれていません。
- `Project not found`: このサービスは見つかりません。

行う前に、この端末のパスキーで確かめる (`managed_project.rotate_secret` の証明)。 `clientSecret` は、この答えでしか見られない。

### `services.stop`

サービスを止める。表とデータは残る。段は `human`。行う前に確かめる。使うパーツ: `service-key`

今の口: `WS /auth managed_project.delete`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$props.key}` |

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
- `key is required`: サービスが選ばれていません。
- `Project not found`: このサービスは見つかりません。

行う前に、この端末のパスキーで確かめる (`managed_project.delete` の証明)。

## 移る先

`#service`、`#service-definition`、`#service-login`、`#service-sharing`、`#services`
