# 企業のつなぎ方を足す (`enterprise-new`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#enterprise-new`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `enterprise-connection-new`: サービスの入口を Cloudflare Access で守り始めます。

## 読む

### `enterprise.list`

Cloudflare とつなぐ設定の全部と、選べる物。段は `read`。使うパーツ: `enterprise-connection-new`

今の口: `WS /auth enterprise.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `clients` | 並び | 必ず |
| `clients[].clientId` | 文字 | 必ず |
| `clients[].name` | 文字 | 必ず |
| `organizations` | 並び | 必ず |
| `organizations[].id` | 文字 | 必ず |
| `organizations[].name` | 文字 | 必ず |
| `projects` | 並び | 必ず |
| `projects[].key` | 文字 | 必ず |
| `projects[].name` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `Enterprise configuration could not be saved or loaded. Reload and check the selected registrations.`: 企業のつなぎ方を読み書きできませんでした。読み直して、選んだ物を確かめてください。

## 行う

### `enterprise.save-connection`

企業のつなぎ方を保存する。前の企業のログインは全部切れる。段は `human`。行う前に確かめる。使うパーツ: `enterprise-connection-new`

今の口: `WS /auth enterprise.save_connection`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `projectKey` | 文字、128 文字まで | 必須 | 入力欄「サービス」 |
| `organizationId` | 文字 | 必須 | 入力欄「組織」 |
| `teamDomain` | 文字、253 文字まで | 必須 | 入力欄「Cloudflare の Team domain」 |
| `audience` | 文字、64 文字まで | 必須 | 入力欄「Application の AUD」 |
| `oidcClientId` | 文字、128 文字まで | 必須 | 入力欄「専用の OIDC クライアント」 |
| `requireMfa` | 真偽 | 必須 | 入力欄「追加の認証を必ず求める」 |
| `maxAuthenticationAge` | 整数 | 必須 | 入力欄「もう一度確かめるまでの長さ (秒、60 から 86400)」 |
| `maxSessionSeconds` | 整数 | 必須 | 入力欄「企業のログインが続く長さ (秒、60 から 86400)」 |
| `isActive` | 真偽 | 必須 | 入力欄「つなぎを使えるようにする」 |
| `expectedRevision` | 文字 (空あり) | 必須 | `null` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `projectKey` | 文字 | 必ず |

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

## 移る先

`#enterprise`、`#enterprise-connection`、`#oidc-client-new`
