# データの共有 (`service-sharing`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

このサービスに登録したデータを、ほかのサービスに読ませます。

開く所: `#service-sharing`。Cernere 自身の画面でだけ開ける

受け取る値 (`#service-sharing?名前=値`): `key`

必須パーツ:

- `service-share-list`: だれに、何を読ませているかを確かめて、やめます。
- `service-share-form`: 要る項目だけを、相手を決めて読ませます。

## 読む

### `services.get`

1 つのサービスの登録と定義。段は `read`。使うパーツ: `service-share-list`

今の口: `WS /auth managed_project.get`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `name` | 文字 | 必ず |
| `schemaDefinition.data_sharing[].access` | `read` `readwrite` | 無い時がある |
| `schemaDefinition.data_sharing[].columns` | 文字の並び | 無い時がある |
| `schemaDefinition.data_sharing[].description` | 文字 | 無い時がある |
| `schemaDefinition.data_sharing[].modules` | 文字の並び | 無い時がある |
| `schemaDefinition.data_sharing[].project_key` | 文字 | 無い時がある |

1 件も無い時: 「ほかのサービスには読ませていません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `key is required`: サービスが選ばれていません。
- `Project not found`: このサービスは見つかりません。

`schemaDefinition` には、ここに書いていない項目 (権限の宣言など) も入る。

### `services.list`

登録したサービスの全部。止めた物も出る。段は `read`。使うパーツ: `service-share-form`

今の口: `WS /auth managed_project.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].key` | 文字 | 必ず |
| `[].name` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

### `services.columns`

サービスが持つ、利用者のデータの項目。段は `read`。使うパーツ: `service-share-form`

**Cernere (C++) に、まだ口が無い。** 今の口は、項目を名前の組で返す。宣言の一覧が回せるのは並びだけなので、並びで返す口が要る。今は画面の側で並べ直している (`managed_project.get` の `schemaDefinition.user_data.columns`)。 想定する口: `WS /auth managed_project.columns`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `columns` | 並び | 必ず |
| `columns[].description` | 文字 (空あり) | 必ず |
| `columns[].module` | 文字 | 必ず |
| `columns[].name` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Project not found`: このサービスは見つかりません。

## 行う

### `services.remove-share`

ほかのサービスに読ませるのをやめる。段は `human`。行う前に確かめる。使うパーツ: `service-share-list`

**Cernere (C++) に、まだ口が無い。** `services.set-share` と同じ。1 件を抜いた定義を、React の画面が作っている。 想定する口: `WS /auth managed_project.remove_share`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$props.key}` |
| `target` | 文字 | 必須 | `{project_key}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `System admin required`: 管理者だけが使えます。
- `Project not found`: このサービスは見つかりません。
- `share_target_not_found`: 相手のサービスが見つかりません。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。

### `services.set-share`

ほかのサービスに読ませる項目を決める。同じ相手なら置き換える。段は `human`。行う前に確かめる。使うパーツ: `service-share-form`

**Cernere (C++) に、まだ口が無い。** 今の口は定義の全部を渡す `managed_project.update_schema` だけで、選んだ 1 件を差し込んだ定義を、React の画面 (`ManagedSchemaSharingEditor.tsx`) が作っている。C++ の画面には、この欄が無い。 想定する口: `WS /auth managed_project.set_share`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `target` | 文字 | 必須 | 入力欄「相手のサービス」 |
| `access` | `read` `readwrite` | 必須 | 入力欄「できる事」 |
| `columns` | 文字の並び | 必須 | 入力欄「読ませる項目」 |
| `description` | 文字 (空あり)、300 文字まで | 必須 | 入力欄「目的」 |
| `key` | 文字 | 必須 | `{$props.key}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `System admin required`: 管理者だけが使えます。
- `Project not found`: このサービスは見つかりません。
- `share_target_not_found`: 相手のサービスが見つかりません。
- `share_columns_required`: 読ませる項目を 1 つ以上選んでください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。

## 移る先

`#service`、`#service-definition`、`#service-login`、`#service-sharing`、`#services`
