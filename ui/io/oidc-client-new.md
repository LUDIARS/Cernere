# OIDC クライアントを登録する (`oidc-client-new`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

登録すると、つなぐための鍵が 1 回だけ出ます。

開く所: `#oidc-client-new`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `oidc-register`: 外のサービスが、Cernere でログインできるようにします。

## 行う

### `oidc.register`

OIDC クライアントを登録して、鍵を出す。段は `human`。行う前に確かめる。使うパーツ: `oidc-register`

今の口: `WS /auth oidc_client.register`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `name` | 文字 | 必須 | `{$state.name}` |
| `redirectUris` | 文字の並び | 必須 | `["{$state.first}","{$state.second}","{$state.third}"]` |
| `scopes` | 文字の並び | 任意 | `["openid","{$state.email}","{$state.profile}"]` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `client.clientId` | 文字 | 必ず |
| `clientSecret` | 文字 (空あり) | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `name is required`: 名前を入れてください。
- `scopes must be an array`: 渡す情報の形が違います。
- `redirect_uris must be an array`: 戻り先の形が違います。
- `at least one redirect_uri is required`: 戻り先を 1 つ以上入れてください。
- `Invalid MCP redirect_uri`: 戻り先に使えないアドレスがあります。

`clientSecret` は、この答えでしか見られない。形の違う戻り先は、`invalid redirect_uri: <値>` のように値を付けて断る。空の値は飛ばす。

## 移る先

`#oidc-clients`
