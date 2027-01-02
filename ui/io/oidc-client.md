# OIDC クライアント 1 つ (`oidc-client`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#oidc-client`。Cernere 自身の画面でだけ開ける

受け取る値 (`#oidc-client?名前=値`): `id`

必須パーツ:

- `oidc-client-view`: 戻り先を直し、鍵を作り直し、要らない物を止めます。

## 読む

### `oidc.list`

Cernere のログインを使う、外のサービス (OIDC クライアント) の一覧。段は `read`。使うパーツ: `oidc-client-view`

今の口: `WS /auth oidc_client.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].clientId` | 文字 | 必ず |
| `[].consentMode` | `off` `warn` `enforce` | 必ず |
| `[].createdAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `[].isActive` | 真偽 | 必ず |
| `[].lastUsedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `[].mcpOnly` | 真偽 | 必ず |
| `[].name` | 文字 | 必ず |
| `[].redirectUris` | 文字の並び | 必ず |
| `[].redirectUris[]` | 文字 | 必ず |
| `[].scopes` | 文字の並び | 必ず |
| `[].tokenEndpointAuthMethod` | `none` `client_secret_basic` `client_secret_post` | 必ず |

1 件も無い時: 「この OIDC クライアントは見つかりません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。

## 行う

### `oidc.set-redirects`

ログインの後に戻ってよい道を、渡した物で丸ごと置き換える。段は `human`。行う前に確かめる。使うパーツ: `oidc-redirect-form`

今の口: `WS /auth oidc_client.update_redirect_uris`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `clientId` | 文字 | 必須 | `{$props.client}` |
| `redirectUris` | 文字の並び | 必須 | `["{$state.first}","{$state.second}","{$state.third}","{$state.fourth}","{$state.fifth}"]` |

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
- `clientId is required`: OIDC クライアントが選ばれていません。
- `OIDC client not found`: この OIDC クライアントは見つかりません。
- `redirect_uris must be an array`: 戻り先の形が違います。
- `at least one redirect_uri is required`: 戻り先を 1 つ以上入れてください。
- `Invalid MCP redirect_uri`: 戻り先に使えないアドレスがあります。

行う前に、この端末のパスキーで確かめる (`oidc_client.update_redirect_uris` の証明)。 形の違う戻り先は、`invalid redirect_uri: <値>` のように値を付けて断る。空の値は飛ばす。

### `oidc.rotate-key`

OIDC クライアントの鍵を作り直す。前の鍵はすぐ使えなくなる。段は `human`。行う前に確かめる。使うパーツ: `oidc-client-view`

今の口: `WS /auth oidc_client.rotate_secret`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `clientId` | 文字 | 必須 | `{clientId}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `client.clientId` | 文字 | 必ず |
| `clientSecret` | 文字 (空あり) | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `System admin required`: 管理者だけが使えます。
- `clientId is required`: OIDC クライアントが選ばれていません。
- `OIDC client not found`: この OIDC クライアントは見つかりません。
- `Public clients have no secret`: このクライアントは、鍵を持たない形です。

行う前に、この端末のパスキーで確かめる (`oidc_client.rotate_secret` の証明)。

### `oidc.disable`

OIDC クライアントを止める。段は `human`。行う前に確かめる。使うパーツ: `oidc-client-view`

今の口: `WS /auth oidc_client.disable`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `clientId` | 文字 | 必須 | `{clientId}` |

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
- `clientId is required`: OIDC クライアントが選ばれていません。
- `OIDC client not found`: この OIDC クライアントは見つかりません。

行う前に、この端末のパスキーで確かめる (`oidc_client.disable` の証明)。

### `oidc.enable`

止めた OIDC クライアントを、また使えるようにする。段は `human`。行う前に確かめる。使うパーツ: `oidc-client-view`

今の口: `WS /auth oidc_client.enable`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `clientId` | 文字 | 必須 | `{clientId}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `clientId is required`: OIDC クライアントが選ばれていません。
- `OIDC client not found`: この OIDC クライアントは見つかりません。

## 移る先

`#oidc-clients`、`/oidc-clients`
