# 外のアカウントとの連携 (`linked-accounts`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#linked-accounts`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `linked-account-list`: どのアカウントとつないでいるかを見て、つなぐか外します。

## 読む

### `me.get`

ログインしている人の名前、役割、外のアカウントとの連携。段は `read`。使うパーツ: `linked-account-list`

今の口: `GET /api/auth/me`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `discordUsername` | 文字 (空あり) | 必ず |
| `hasDiscordAuth` | 真偽 | 必ず |
| `hasGitHubAuth` | 真偽 | 必ず |
| `hasGoogleAuth` | 真偽 | 必ず |

断り:

- `Unauthorized: No token provided`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Invalid or expired token`: ログインの期限が切れました。もう一度ログインしてください。
- `Unauthorized: User not found`: アカウントが見つかりません。

`email` は欄だけが残り、C++ 版ではいつも空。

## 行う

### `me.link`

GitHub、Google、Discord との連携を始める。移る先の道を返す。段は `human`。行う前に確かめる。使うパーツ: `linked-account-list`

今の口: `POST /api/auth/link`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `provider` | `github` `google` `discord` | 必須 | `github`、`google`、`discord` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `authorizationUrl` | 文字 | 必ず |

断り:

- `Unauthorized: No token provided`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `Unsupported OAuth provider`: このアカウントとは連携できません。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。

行う前に、この端末のパスキーで確かめる (`oauth.link` の証明)。 パスキーを持たない人には、証明を求めない。答えと一緒に付く cookie が、戻って来た時に要る。画面の口は、この cookie をそのまま渡す。

### `me.unlink`

外のアカウントとの連携を外す。Discord なら、ログイン通知の宛先も外す。段は `human`。行う前に確かめる。使うパーツ: `linked-account-list`

今の口: `POST /api/auth/unlink`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `provider` | `github` `google` `discord` | 必須 | `github`、`google`、`discord` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Unauthorized: No token provided`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `Unsupported OAuth provider`: このアカウントとは連携できません。

行う前に、この端末のパスキーで確かめる (`oauth.unlink` の証明)。

## 移る先

`#hub-login`、`#login-alerts`
