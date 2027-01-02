# 企業のつなぎ方 1 つ (`enterprise-connection`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#enterprise-connection`。Cernere 自身の画面でだけ開ける

受け取る値 (`#enterprise-connection?名前=値`): `key`

必須パーツ:

- `enterprise-connection-form`: つなぐ相手と、確かめの厳しさを決めます。
- `enterprise-suggestion-list`: ログインしに来た人を、確かめて入れます。
- `enterprise-identity-list`: 入れる人を見て、辞めた人を止めます。

## 読む

### `enterprise.list`

Cloudflare とつなぐ設定の全部と、選べる物。段は `read`。使うパーツ: `enterprise-connection-form`、`enterprise-identity-list`、`enterprise-suggestion-list`

今の口: `WS /auth enterprise.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `clients` | 並び | 必ず |
| `clients[].clientId` | 文字 | 必ず |
| `clients[].name` | 文字 | 必ず |
| `connections[].audience` | 文字 | 必ず |
| `connections[].isActive` | 真偽 | 必ず |
| `connections[].maxAuthenticationAge` | 整数 | 必ず |
| `connections[].maxSessionSeconds` | 整数 | 必ず |
| `connections[].oidcClientId` | 文字 | 必ず |
| `connections[].organizationId` | 文字 | 必ず |
| `connections[].projectKey` | 文字 | 必ず |
| `connections[].requireMfa` | 真偽 | 必ず |
| `connections[].revision` | 文字 | 必ず |
| `connections[].teamDomain` | 文字 | 必ず |
| `identities[].isActive` | 真偽 | 必ず |
| `identities[].projectKey` | 文字 | 必ず |
| `identities[].userId` | 文字 | 必ず |
| `members` | 並び | 必ず |
| `members[].name` | 文字 | 必ず |
| `members[].role` | 文字 | 必ず |
| `members[].userId` | 文字 | 必ず |
| `organizations` | 並び | 必ず |
| `organizations[].id` | 文字 | 必ず |
| `organizations[].name` | 文字 | 必ず |
| `suggestions[].firstSeenAt` | ISO 8601 の時刻 | 必ず |
| `suggestions[].lastSeenAt` | ISO 8601 の時刻 | 必ず |
| `suggestions[].name` | 文字 | 必ず |
| `suggestions[].projectKey` | 文字 | 必ず |
| `suggestions[].subjectHash` | 文字 | 必ず |
| `suggestions[].userId` | 文字 | 必ず |

1 件も無い時: 「このつなぎ方は見つかりません。」、「提案はありません。」、「対応付けた人はいません。」、「この人は、もう組織にいません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `Enterprise configuration could not be saved or loaded. Reload and check the selected registrations.`: 企業のつなぎ方を読み書きできませんでした。読み直して、選んだ物を確かめてください。

## 行う

### `enterprise.save-connection`

企業のつなぎ方を保存する。前の企業のログインは全部切れる。段は `human`。行う前に確かめる。使うパーツ: `enterprise-connection-form`

今の口: `WS /auth enterprise.save_connection`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `organizationId` | 文字 | 必須 | 入力欄「組織」 |
| `teamDomain` | 文字、253 文字まで | 必須 | 入力欄「Cloudflare の Team domain」 |
| `audience` | 文字、64 文字まで | 必須 | 入力欄「Application の AUD」 |
| `oidcClientId` | 文字、128 文字まで | 必須 | 入力欄「専用の OIDC クライアント」 |
| `requireMfa` | 真偽 | 必須 | 入力欄「追加の認証を必ず求める」 |
| `maxAuthenticationAge` | 整数 | 必須 | 入力欄「もう一度確かめるまでの長さ (秒、60 から 86400)」 |
| `maxSessionSeconds` | 整数 | 必須 | 入力欄「企業のログインが続く長さ (秒、60 から 86400)」 |
| `isActive` | 真偽 | 必須 | 入力欄「つなぎを使えるようにする」 |
| `projectKey` | 文字、128 文字まで | 必須 | `{projectKey}` |
| `expectedRevision` | 文字 (空あり) | 必須 | `{revision}` |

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
- `Enterprise configuration could not be saved or loaded. Reload and check the selected registrations.`: 企業のつなぎ方を読み書きできませんでした。読み直して、選んだ物を確かめてください。
- `Invalid enterprise connection settings`: 入れた値の形が違います。Team domain、AUD、秒数を確かめてください。
- `Connection changed. Reload before saving.`: 開いた後に、別の所で直されています。読み直してから、もう一度直してください。
- `Select a registered organization, project, and OIDC client with the exact Cloudflare callback`: 組織、サービス、OIDC クライアントのどれかが合いません。OIDC クライアントの戻り先は、Cloudflare の 1 つだけにしてください。
- `Activate the project and OIDC client first`: 先に、サービスと OIDC クライアントを使えるようにしてください。

行う前に、この端末のパスキーで確かめる (`enterprise.save_connection` の証明)。 新しく作る時は `expectedRevision` に `null` を渡す。組織か Team domain を変えると、人の対応付けも消える。

### `enterprise.accept`

ログインの時に残った、対応付けの提案を決める。段は `human`。行う前に確かめる。使うパーツ: `enterprise-suggestion-list`

今の口: `WS /auth enterprise.accept_suggestion`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `projectKey` | 文字、128 文字まで | 必須 | `{projectKey}` |
| `userId` | 文字 | 必須 | `{userId}` |
| `subjectHash` | 文字、64 文字まで | 必須 | `{subjectHash}` |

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
- `Enterprise configuration could not be saved or loaded. Reload and check the selected registrations.`: 企業のつなぎ方を読み書きできませんでした。読み直して、選んだ物を確かめてください。
- `Select the suggestion to accept`: 提案が正しく選ばれていません。読み直してください。
- `This suggestion no longer exists; reload`: この提案は、もうありません。読み直してください。
- `Enterprise connection not found`: この企業のつなぎ方は、もうありません。
- `Add this user to the organization first`: 先に、この人を組織に入れてください。
- `Cloudflare subject is already assigned`: この Cloudflare の番号は、もう別の人に付いています。

行う前に、この端末のパスキーで確かめる (`enterprise.save_identity` の証明)。

### `enterprise.revoke`

企業の入口から、1 人を入れなくする。段は `human`。行う前に確かめる。使うパーツ: `enterprise-identity-list`

今の口: `WS /auth enterprise.revoke_user`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `projectKey` | 文字、128 文字まで | 必須 | `{projectKey}` |
| `userId` | 文字 | 必須 | `{userId}` |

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
- `Enterprise configuration could not be saved or loaded. Reload and check the selected registrations.`: 企業のつなぎ方を読み書きできませんでした。読み直して、選んだ物を確かめてください。
- `Select the project and user to revoke`: 止める人が正しく選ばれていません。読み直してください。

行う前に、この端末のパスキーで確かめる (`enterprise.revoke_user` の証明)。

### `enterprise.save-identity`

組織の人に、Cloudflare の利用者の番号を対応付ける。段は `human`。行う前に確かめる。使うパーツ: `enterprise-identity-list`

今の口: `WS /auth enterprise.save_identity`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `userId` | 文字 | 必須 | 入力欄「組織の人」 |
| `cloudflareSubject` | 文字、128 文字まで | 必須 | 入力欄「Cloudflare の利用者の番号 (UUID)」 |
| `projectKey` | 文字、128 文字まで | 必須 | `{$props.key}` |
| `isActive` | 真偽 | 必須 | `true` |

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
- `Enterprise configuration could not be saved or loaded. Reload and check the selected registrations.`: 企業のつなぎ方を読み書きできませんでした。読み直して、選んだ物を確かめてください。
- `Select a user and the Cloudflare subject UUID`: 人を選び、Cloudflare の利用者の番号 (UUID) を入れてください。
- `Enterprise connection not found`: この企業のつなぎ方は、もうありません。
- `Add this user to the organization first`: 先に、この人を組織に入れてください。
- `Cloudflare subject is already assigned`: この Cloudflare の番号は、もう別の人に付いています。

行う前に、この端末のパスキーで確かめる (`enterprise.save_identity` の証明)。

## 移る先

`#enterprise`
