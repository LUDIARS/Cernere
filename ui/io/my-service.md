# サービスに登録したデータ (`my-service`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

Cernere を通して登録した分です。直す時は、そのサービスの画面か「サービスの権限」を使います。

開く所: `#my-service`

受け取る値 (`#my-service?名前=値`): `key`

必須パーツ:

- `my-service-values`: 何が登録されているかを、項目ごとに読みます。

## 読む

### `data.values`

1 つのサービスに登録した、自分のデータ。段は `read`。使うパーツ: `my-service-values`

**Cernere (C++) に、まだ口が無い。** 今の口は、項目を名前の組で返す。宣言の一覧が回せるのは並びだけなので、並びで返す口が要る。今は画面の側で並べ直している (`managed_project.my_data`、`screen_account.cpp`)。 想定する口: `WS /auth managed_project.my_data_list`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `projectKey` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `projectName` | 文字 | 必ず |
| `values[].column` | 文字 | 必ず |
| `values[].label` | 文字 | 必ず |
| `values[].value` | 文字 (空あり) | 必ず |

1 件も無い時: 「データは入っていません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Project not found`: このサービスは見つかりません。
- `This account is locked.`: このアカウントは止められています。運用している人に連絡してください。
- `This account left its federation while the federation still uses its number. Rejoin or close the federation.`: 連携から抜けたアカウントの番号を、連携がまだ使っています。もう一度連携するか、連携を終えてください。

`value` は、真偽や組も人が読める文字にして返す。`label` は定義の説明で、無ければ項目の名前。

## 移る先

`#data-stop`、`#my-data`、`#permissions`
