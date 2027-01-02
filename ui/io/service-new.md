# サービスを登録する (`service-new`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

登録すると、つなぐための鍵が 1 回だけ出ます。

開く所: `#service-new`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `service-register`: 新しいサービスを、すぐにつなげるようにします。
- `service-register-text`: ひな形から、データの項目まで決めて登録します。

## 読む

### `services.templates`

サービスの定義のひな形の一覧。段は `read`。使うパーツ: `service-register-text`

今の口: `WS /auth managed_project.templates`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].key` | 文字 | 必ず |
| `[].name` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

### `services.template`

ひな形 1 つの定義。段は `read`。使うパーツ: `service-register-text`

今の口: `WS /auth managed_project.get_template`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `key` | 文字 | 必須 | `{$state.template}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `key is required`: サービスが選ばれていません。

無い名前を渡すと、空のひな形を返す。形はサービスの定義で、物ごとに違う。

## 行う

### `services.register`

サービスを登録して、鍵を出す。止めた物と同じキーなら、定義を置き換えて、また動かす。段は `human`。行う前に確かめる。使うパーツ: `service-register`

今の口: `WS /auth managed_project.register`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `project` | 組 | 必須 | `{"key":"{$state.key}","name":"{$state.name}","description":"{$state.description}"}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `clientId` | 文字 | 無い時がある |
| `clientSecret` | 文字 | 無い時がある |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `Invalid project definition: project`: サービスの名前とキーを入れてください。
- `key is required`: サービスが選ばれていません。
- `Invalid definition: project.key`: キーは、英字で始め、英数字と - _ だけで、2 から 63 文字にしてください。
- `Invalid definition: project.name: name is required`: サービスの名前を入れてください。

`clientSecret` は、この答えでしか見られない。本物の口は、定義の残りの項目も受ける。もう動いている物と同じキーなら `Project '<キー>' already exists` と断る。

### `services.register-text`

定義の JSON の文で、サービスを登録して、鍵を出す。段は `human`。行う前に確かめる。使うパーツ: `service-register-text`

**Cernere (C++) に、まだ口が無い。** 宣言の入力欄が送れるのは文字だけである。今の口は組か並びで受け、画面の側で作り直している (`managed_project.register` と、`screen_admin.cpp` の `definition_from`)。 想定する口: `WS /auth managed_project.register_text`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `definition` | 文字、200000 文字まで | 必須 | 入力欄「サービスの定義 (JSON)」 |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `clientId` | 文字 | 無い時がある |
| `clientSecret` | 文字 | 無い時がある |

断り:

- `System admin required`: 管理者だけが使えます。
- `definition_not_json`: サービスの定義が、JSON として読めません。

`clientSecret` は、この答えでしか見られない。

## 移る先

`#services`
