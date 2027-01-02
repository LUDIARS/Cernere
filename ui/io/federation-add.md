# 連携に端末を迎える (`federation-add`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

同じアカウントにパスキーを足すだけなら、「別の端末を追加する」を使います。

開く所: `#federation-add`。Cernere 自身の画面でだけ開ける

受け取る値 (`#federation-add?名前=値`): `id`

必須パーツ:

- `federation-invite`: 新しい端末で読む QR を出します。
- `federation-approve`: 加わるのが自分の端末かを、番号で確かめます。

## 読む

### `federation.request`

自分が迎えている端末の様子。段は `read`。使うパーツ: `federation-approve`

今の口: `POST /api/federation/request-describe`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `requestId` | 文字 | 必須 | `{$props.id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `device` | 文字 (空あり) | 必ず |
| `joinerServices` | 並び | 必ず |
| `joinerServices[].key` | 文字 | 必ず |
| `joinerServices[].name` | 文字 | 必ず |
| `kind` | `new_device` `existing_account` (空あり) | 必ず |
| `state` | `open` `claimed` `approved` `completed` `locked` | 必ず |

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `requestId is required`: QR を出し直してください。
- `Sign-in transfer not found`: この QR は見つかりません。出し直してください。
- `This sign-in transfer has expired. Start again.`: QR の期限が切れました。初めからやり直してください。

## 行う

### `federation.invite`

新しい端末で読む QR の中身を出す。10 分で使えなくなる。段は `human`。行う前に確かめる。使うパーツ: `federation-invite`

今の口: `POST /api/federation/invite-create`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `joinUrl` | 文字 | 必ず |
| `requestId` | 文字 | 必ず |

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。

`joinUrl` には 1 回だけの印が入っている。この答えでしか見られない。

### `federation.approve`

加わる端末に出た 4 桁の番号を照らして、連携に迎える。段は `human`。行う前に確かめる。使うパーツ: `federation-approve`

今の口: `POST /api/federation/request-approve`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、4 文字まで | 必須 | 入力欄「新しい端末に出ている 4 桁の番号」 |
| `requestId` | 文字 | 必須 | `{$props.id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `Unauthorized: missing bearer token`: ログインが要ります。
- `Internal server error`: Cernere の中で失敗しました。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `requestId and the 4-digit number shown on the other device are required`: 追加する端末に出ている 4 桁の番号を入れてください。
- `Sign-in transfer not found`: この QR は見つかりません。出し直してください。
- `This sign-in transfer has expired. Start again.`: QR の期限が切れました。初めからやり直してください。
- `This sign-in transfer cannot be approved now`: この端末の追加は、いまは承認できません。
- `The number did not match too many times; start again`: 番号が続けて違ったので、止めました。QR を出し直してください。
- `The number does not match the one on the other device`: 番号が違います。追加する端末に出ている 4 桁を確かめてください。
- `This account is locked.`: このアカウントは止められています。運用している人に連絡してください。

行う前に、この端末のパスキーで確かめる (`federation.approve` の証明)。

## 移る先

`#device-add`、`#federation`、`/settings/federation`
