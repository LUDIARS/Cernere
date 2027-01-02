# ログインの戻り先 (`service-login`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#service-login`。Cernere 自身の画面でだけ開ける

受け取る値 (`#service-login?名前=値`): `key`

必須パーツ:

- `service-login-settings`: サービスから Cernere でログインした人を、どこへ戻してよいかを決めます。

## 読む

### `services.get`

1 つのサービスの登録と定義。段は `read`。使うパーツ: `service-login-settings`

今の口: `WS /auth managed_project.get`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `name` | 文字 | 必ず |
| `schemaDefinition.composite_origins` | 文字の並び | 無い時がある |
| `schemaDefinition.hub_url` | 文字 | 無い時がある |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `key is required`: サービスが選ばれていません。
- `Project not found`: このサービスは見つかりません。

`schemaDefinition` には、ここに書いていない項目 (権限の宣言など) も入る。

## 行う

### `services.set-login`

ログインの後に戻ってよいアドレスと、トークンの宛先を決める。段は `human`。行う前に確かめる。使うパーツ: `service-login-settings`

**Cernere (C++) に、まだ口が無い。** 宣言の入力欄が送れるのは文字だけである。今の口は組か並びで受け、画面の側で作り直している。`managed_project.update_schema` は定義の全部を渡す口で、一部だけを渡すと、利用者のデータの項目が消した扱いになる (`screen_admin.cpp` の `with_login_settings` が作り直している)。 想定する口: `WS /auth managed_project.set_login`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `origins` | 文字 (空あり)、4000 文字まで | 必須 | 入力欄「ログインの後に戻ってよいアドレス」 |
| `hubUrl` | 文字 (空あり)、300 文字まで | 必須 | 入力欄「サービスに渡すトークンの宛先」 |
| `key` | 文字 | 必須 | `{$props.key}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `System admin required`: 管理者だけが使えます。
- `Project not found`: このサービスは見つかりません。
- `composite_origins must contain canonical HTTPS origins (development exceptions require cernere-test)`: 戻り先は、https:// と名前だけのアドレスにしてください。
- `hub_url must be a canonical HTTPS origin`: トークンの宛先は、https:// と名前だけのアドレスにしてください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。

`origins` は 1 行に 1 つか「,」で区切る。`hubUrl` が空なら、今の値のまま。

## 移る先

`#service`、`#service-definition`、`#service-login`、`#service-sharing`、`#services`
