# サービスの定義 (`service-definition`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#service-definition`。Cernere 自身の画面でだけ開ける

受け取る値 (`#service-definition?名前=値`): `key`

必須パーツ:

- `service-definition-form`: 画面に欄の無い物も含めて、定義の全部を直します。

## 読む

### `services.get`

1 つのサービスの登録と定義。段は `read`。使うパーツ: `service-definition-form`

今の口: `WS /auth managed_project.get`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `name` | 文字 | 必ず |
| `schemaDefinition` | 組 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `key is required`: サービスが選ばれていません。
- `Project not found`: このサービスは見つかりません。

`schemaDefinition` には、ここに書いていない項目 (権限の宣言など) も入る。

## 行う

### `services.set-definition`

サービスの定義を、JSON の文で置き換える。段は `human`。行う前に確かめる。使うパーツ: `service-definition-form`

**Cernere (C++) に、まだ口が無い。** 宣言の入力欄が送れるのは文字だけである。今の口は組か並びで受け、画面の側で作り直している (`managed_project.update_schema` と、`screen_admin.cpp` の `definition_from`)。 想定する口: `WS /auth managed_project.update_schema_text`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `definition` | 文字、200000 文字まで | 必須 | 入力欄「サービスの定義 (JSON)」 |
| `key` | 文字 | 必須 | `{$props.key}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `System admin required`: 管理者だけが使えます。
- `Project not found`: このサービスは見つかりません。
- `definition_not_json`: サービスの定義が、JSON として読めません。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。

`key` と `project.key` は、渡した `key` にそろえる。定義の直す所は、今の口と同じ `Invalid definition: <場所>` で返す。

## 移る先

`#service`、`#service-definition`、`#service-login`、`#service-sharing`、`#services`
