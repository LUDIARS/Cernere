# テスト用のアカウントを消す (`account-delete`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

テスト環境だけで使う画面です。

開く所: `#account-delete`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `test-account-delete`: 登録の流れを試し直すために、自分のテスト用のアカウントを消します。

## 読む

### `account.test-deletion`

テスト用のアカウントを自分で消せる環境か。段は `read`。使うパーツ: `test-account-delete`

今の口: `WS /auth user.test_account_deletion`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `enabled` | 真偽 | 必ず |

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

### `me.get`

ログインしている人の名前、役割、外のアカウントとの連携。段は `read`。使うパーツ: `test-account-delete`

今の口: `GET /api/auth/me`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `id` | 文字 | 必ず |
| `name` | 文字 | 必ず |

断り:

- `Unauthorized: No token provided`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Invalid or expired token`: ログインの期限が切れました。もう一度ログインしてください。
- `Unauthorized: User not found`: アカウントが見つかりません。

`email` は欄だけが残り、C++ 版ではいつも空。

## 行う

### `account.delete-test`

テスト環境の、自分のアカウントを消す。元に戻せない。段は `human`。行う前に確かめる。使うパーツ: `test-account-delete`

今の口: `WS /auth user.delete_account`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `confirmation` | 文字、10 文字まで | 必須 | 入力欄「確かめのため、大文字で DELETE と入れてください」 |
| `hqTest` | 真偽 | 必須 | `true` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `Test account deletion is unavailable`: この環境では、テスト用のアカウントを消せません。
- `Confirm deletion of your own test account with DELETE`: 確かめの欄に、大文字で DELETE と入れてください。
- `User not found`: 利用者が見つかりません。
- `User owns organizations and cannot be deleted`: 作った組織が残っているので、消せません。

行う前に、この端末のパスキーで確かめる (`user.delete_account` の証明)。

## 移る先

`#my-data`
