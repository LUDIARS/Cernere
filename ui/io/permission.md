# サービス 1 つの権限 (`permission`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#permission`。Cernere 自身の画面でだけ開ける

受け取る値 (`#permission?名前=値`): `kind`、`key`

必須パーツ:

- `permission-view`: 何を、何のために渡していて、だれが読めるかを確かめます。
- `permission-choice`: 渡す物を減らすか、利用を止めます。
- `permission-fields`: サービスで使う情報を直します。

## 読む

### `permissions.get`

1 つのサービスに渡している権限と、そのサービスで使う情報。段は `read`。使うパーツ: `permission-choice`、`permission-fields`、`permission-view`

今の口: `WS /auth consent.get`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `subjectKind` | `project` `oidc_client` | 必須 | `{$props.kind}` |
| `subjectKey` | 文字、128 文字まで | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `decidedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `revokedAt` | ISO 8601 の時刻 (空あり) | 必ず |
| `serviceName` | 文字 | 必ず |
| `signupFields.fields` | 並び | 無い時がある |
| `signupFields.fields[].column` | 文字 | 無い時がある |
| `signupFields.fields[].filled` | 真偽 | 無い時がある |
| `signupFields.fields[].help` | 文字 (空あり) | 無い時がある |
| `signupFields.fields[].input` | `text` `textarea` `select` `tabs` `boolean` `number` | 無い時がある |
| `signupFields.fields[].label` | 文字 | 無い時がある |
| `signupFields.fields[].options` | 並び (空あり) | 無い時がある |
| `signupFields.fields[].options[].label` | 文字 | 無い時がある |
| `signupFields.fields[].options[].value` | 文字 | 無い時がある |
| `signupFields.fields[].placeholder` | 文字 (空あり) | 無い時がある |
| `signupFields.fields[].required` | 真偽 | 無い時がある |
| `signupFields.fields[].sharedWith` | 文字の並び (空あり) | 無い時がある |
| `signupFields.fields[].value` | 形の決まらない値 | 無い時がある |
| `signupFields.fields[].visibleTo` | 文字の並び (空あり) | 無い時がある |
| `signupFields.fields[].visibleWhen` | 組 | 無い時がある |
| `view.declared` | 真偽 | 必ず |
| `view.recommended` | 並び | 必ず |
| `view.recommended[].decision` | `granted` `denied` (空あり) | 必ず |
| `view.recommended[].isNew` | 真偽 | 必ず |
| `view.recommended[].key` | 文字 | 必ず |
| `view.recommended[].level` | `required` `recommended` | 必ず |
| `view.recommended[].privacyDependent` | 真偽 | 必ず |
| `view.recommended[].purpose` | 文字 | 必ず |
| `view.recommended[].sharedBeyondSelf` | 真偽 | 必ず |
| `view.recommended[].visibleTo[].audience` | 文字 | 必ず |
| `view.recommended[].visibleTo[].services` | 文字の並び | 無い時がある |
| `view.recommended[].visibleTo[].source` | `service` `cernere` | 必ず |
| `view.required[].decision` | `granted` `denied` (空あり) | 必ず |
| `view.required[].isNew` | 真偽 | 必ず |
| `view.required[].key` | 文字 | 必ず |
| `view.required[].level` | `required` `recommended` | 必ず |
| `view.required[].privacyDependent` | 真偽 | 必ず |
| `view.required[].purpose` | 文字 | 必ず |
| `view.required[].sharedBeyondSelf` | 真偽 | 必ず |
| `view.required[].visibleTo[].audience` | 文字 | 必ず |
| `view.required[].visibleTo[].services` | 文字の並び | 無い時がある |
| `view.required[].visibleTo[].source` | `service` `cernere` | 必ず |

1 件も無い時: 「渡す物はありません。」、「読める人: このサービス」、「入れる物はありません。」

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `subjectKind, subjectKey (and recommended) are required`: サービスが選ばれていません。
- `Service not found or inactive`: このサービスは見つからないか、止まっています。

### `permissions.granted`

推奨の権限のうち、いま許している物の名前。段は `read`。使うパーツ: `permission-choice`

**Cernere (C++) に、まだ口が無い。** `consent.get` は権限ごとに印を付けて返す。選ぶ欄の初めの値には、許した物だけの並びが要る。これが無いまま選ばせると、触っていない権限まで断ってしまう。 想定する口: `WS /auth consent.granted`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `subjectKind` | `project` `oidc_client` | 必須 | `{$props.kind}` |
| `subjectKey` | 文字、128 文字まで | 必須 | `{$props.key}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `granted` | 文字の並び | 必ず |
| `ready` | 真偽 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Service not found or inactive`: このサービスは見つからないか、止まっています。

`ready` は、いつも `true`。読めるまで選ぶ欄を出さないために使う。`consent.get` に欄を足す形でもよい。

## 行う

### `permissions.decide`

推奨の権限のうち、許す物を決める。渡さなかった推奨は断った事になる。止めていたサービスは、また使えるようになる。段は `human`。行う前に確かめる。使うパーツ: `permission-choice`

今の口: `WS /auth consent.decide`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `recommended` | 文字の並び | 必須 | 入力欄「許す物」 |
| `subjectKind` | `project` `oidc_client` | 必須 | `{$props.kind}` |
| `subjectKey` | 文字、128 文字まで | 必須 | `{$props.key}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `subjectKind, subjectKey (and recommended) are required`: サービスが選ばれていません。
- `Service not found or inactive`: このサービスは見つからないか、止まっています。

行う前に、この端末のパスキーで確かめる (`consent.decide` の証明)。 本物の口は `fields` (サービスで使う情報) も受ける。項目の名前がサービスごとに違い、宣言の form では作れないので、ここでは渡さない。断った権限が預けたデータのまとまりなら、そのデータも消える。

### `permissions.revoke`

サービスの利用を止める。渡す情報を全部止める。段は `human`。行う前に確かめる。使うパーツ: `permission-choice`

今の口: `WS /auth consent.revoke`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `subjectKind` | `project` `oidc_client` | 必須 | `{$props.kind}` |
| `subjectKey` | 文字、128 文字まで | 必須 | `{$props.key}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `Action authentication required`: この端末のパスキーで、本人だと確かめてください。
- `Action proof is missing, expired, or already used`: パスキーでの確かめの期限が切れました。もう一度やり直してください。
- `Action proof is invalid`: パスキーでの確かめが正しくありません。もう一度やり直してください。
- `Action proof does not match this operation`: 確かめた内容と、行おうとした事が違います。もう一度やり直してください。
- `subjectKind, subjectKey (and recommended) are required`: サービスが選ばれていません。
- `Service not found or inactive`: このサービスは見つからないか、止まっています。
- `No consent to revoke for this service`: このサービスには、まだ何も許していません。

行う前に、この端末のパスキーで確かめる (`consent.revoke` の証明)。

### `signup.set-field`

サービスで使う情報を 1 つだけ保存する。段は `write`。使うパーツ: `signup-field`

**Cernere (C++) に、まだ口が無い。** 今の口 (`signup_fields.save`、`consent.decide`) は、項目の名前がサービスごとに違う組で受ける。宣言の form は、名前の決まった欄しか作れない。 想定する口: `WS /auth signup_fields.set_field`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `value` | 文字 (空あり)、2000 文字まで | 必須 | 入力欄「{$props.field.label}」、入力欄「{$props.field.label} (数字)」 |
| `projectKey` | 文字、128 文字まで | 必須 | `{$props.service}` |
| `column` | 文字、128 文字まで | 必須 | `{$props.field.column}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `This service does not ask for sign-up fields`: このサービスは、入力を求めていません。
- `signup_field_invalid`: 入れた値が、この項目に合いません。

真偽は `true` `false`、数は数字の文字で受ける。`null` は消す。必須を空にしたら断る。

## 移る先

`#data-stop`、`#permissions`
