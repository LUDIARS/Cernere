---
title: 利用者の WebSocket — 本人の操作
type: interface
service: cernere
domain: authentication
status: implemented
---

# 利用者の WebSocket — 本人の操作

ログインした本人が、自分のプロフィール、端末、通知、サービスへの同意を扱う操作。接続、送る形、共通の拒否、
審査待ちの人に許す操作、action proof は [ws-user.md](ws-user.md) に、組織と管理の操作は [ws-user-admin.md](ws-user-admin.md) にある。

読み方:

- 各 module の表の「口」は、`module_request` に書く `module.action`。「proof」は、直前のパスキーの確認が要るか。
- 「認可」が「本人」の操作は、自分のデータだけを扱う。
- 拒否の `409「…」` は、`error` の `message`。数字は分類で、応答には出ない。共通の拒否は書かない。
- 答え方は、[login-alert.start](#login-alertstart) のほかは `単発`、`waitMs` はどれも 1000。
- 日時は UTC の ISO 8601 の文字列。

## profile

実装: `native/src/app/commands_self.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `profile.get` | 本人 | 不要 | なし | `browser` |
| `profile.set_display_name`、`profile.update`、`profile.update_privacy` | 本人 | 不要 | プロフィールを書き換える | `browser` |
| `profile.list_optouts` | 本人 | 不要 | なし | `browser` |
| `profile.optout`、`profile.remove_optout` | 本人 | 不要 | 拒否の記録を足す、消す | `browser` |

プロフィールの形 (`Profile`):

| 項目 | 型 | 内容 |
|---|---|---|
| `userId` | UUID | 本人 |
| `roleTitle`、`bio` | 文字列 | 肩書、自己紹介。未設定は空 |
| `expertise`、`hobbies` | 文字列の配列 | 未設定は空 |
| `privacy` | 項目名と真偽の object | `true` の項目を他人に見せる。未設定は `bio`、`roleTitle`、`expertise`、`hobbies` が全部 `true` |
| `createdAt`、`updatedAt` | 日時 | まだ保存していなければ、項目ごと無い |

### profile.get

自分のプロフィールを読む。

- 要求: なし。
- 応答: `Profile`。
- ケース: 一度も保存していない人 → 空の `Profile`。`createdAt` は無い。

### profile.set-display-name

自分の表示名を変える。以後、ログインの連携先から来る名前では上書きしない。口は `profile.set_display_name`。

- 要求: `displayName:文字列`。前後の空白を除いて 1〜80 文字。ほかの項目があれば断る。
- 応答: `displayName` (空白を除いた値)。
- 拒否: 400「displayName must be 1-80 characters」。
- ケース: `"  Bobby  "` → `Bobby`。余分な項目を付ける → 400。

### profile.update

自分のプロフィールの、送った項目だけを書き換える。行が無ければ作る。

- 要求: `roleTitle?:文字列`、`bio?:文字列`、`expertise?:文字列の配列`、`hobbies?:文字列の配列`。長さと件数の上限は無い。
- 応答: 書き換えた後の `Profile`。
- 拒否: 400「roleTitle and bio must be strings」、400「expertise and hobbies must be arrays of strings」。
- ケース: `bio` だけを送る → `roleTitle` は前のまま。`bio` が数値 → 400。

### profile.update-privacy

項目ごとに、他人へ見せるかどうかを決める。渡した object で丸ごと置き換える。口は `profile.update_privacy`。

- 要求: `privacy:object` (必須)。値は全部が真偽。書かなかった項目は見せない。
- 応答: `ok:true`。
- 拒否: 400「privacy object is required」(object でない、真偽でない値がある)。
- ケース: `bio` を `false` にする → 他人が読む [user.get-profile](#userget-profile) に `bio` が無い。

### profile.list-optouts

自分が利用を断ったデータの一覧を、全サービス分読む。口は `profile.list_optouts`。

- 要求: なし。
- 応答: `{ serviceId, categoryKey, optedOutAt }` の配列。無ければ空。
- ケース: 何も断っていない → `[]`。

### profile.optout

データの種類を一つ、利用を断る。`core` の `personality` を断ると、`roleTitle`、`bio`、`expertise`、`hobbies` も消す。
サービスの module を断るときは [managed-project.optout](#managed-projectoptout) を使う。

- 要求: `serviceId:文字列`、`categoryKey:文字列` (どちらも必須)。知らない名前も受け付けて記録する。
- 応答: `ok:true`。
- ケース: `core` / `personality` → プロフィールの 4 項目が空になる。`privacy` は残る。同じ要求を 2 回 → 2 回目も `ok:true`。

### profile.remove-optout

断った記録を消す。消したデータは戻らない。口は `profile.remove_optout`。

- 要求: `serviceId:文字列`、`categoryKey:文字列` (どちらも必須)。
- 応答: `ok:true`。記録が無くても同じ。
- ケース: 断った後に消す → [profile.list-optouts](#profilelist-optouts) が空になる。

## user

実装: `native/src/app/commands_self.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `user.get` | 有効な利用者 | 不要 | なし | なし |
| `user.search` | 有効な利用者 | 不要 | なし | `browser` |
| `user.get_profile` | 有効な利用者 | 不要 | なし | `browser` |
| `user.test_account_deletion` | 本人 | 不要 | なし | `browser` |
| `user.delete_account` | 本人。他人はシステム管理者 | 要 | アカウントを消す | `browser` |

メールアドレスは、どの操作でも返さない。検索の対象にもしない。

### user.get

利用者の基本の情報を読む。

- 要求: `userId:UUID` (必須)。
- 応答: `id`、`login`、`displayName`、`avatarUrl:文字列か null`。自分か、システム管理者が読むときだけ `role`。
- 拒否: 404「User not found」(無い、UUID でない)。
- ケース: 他人を読む → `role` が無い。

### user.search

login か表示名の一部で利用者を探す。組織へ人を足すときに使う。

- 要求: `query:文字列` (必須、2 文字以上)。`%` と `_` は文字そのものとして探す。
- 応答: `{ id, login, displayName, avatarUrl }` の配列。10 件まで。
- 拒否: 400「Query must be at least 2 characters」。
- ケース: メールアドレスの一部で探す → 空。

### user.get-profile

他人のプロフィールの、本人が公開した項目だけを読む。口は `user.get_profile`。

- 要求: `userId:UUID` (必須)。
- 応答: `userId`、`displayName`、`avatarUrl` と、公開している `roleTitle`、`bio`、`expertise`、`hobbies`。隠した項目は、項目ごと無い。
- 拒否: 404「User not found」。
- ケース: プロフィールを保存していない人 → 4 項目が空で返る。

### user.test-account-deletion

検証用のアカウントを、画面から消せる環境かどうかを確かめる。口は `user.test_account_deletion`。
条件は [hq-test-account-deletion.md](../feature/hq-test-account-deletion.md)。

- 要求: なし。
- 応答: `enabled:真偽`。
- ケース: 本番の設定 → `false`。

### user.delete-account

アカウントを、関係するデータと一緒に消す。元に戻せない。口は `user.delete_account`。

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `userId` | UUID | 任意 | 省けば自分。他人はシステム管理者だけ |
| `hqTest` | 真偽 | 任意 | `true` なら検証用の削除。環境の条件を満たすときだけ通る |
| `confirmation` | 文字列 | `hqTest` で必須 | `DELETE`。`userId` とは一緒に使えない |

- 応答: `ok:true`、`userId`。
- 副作用: 連携から外し、顔の同意をした施設へ失効の指示を残し、その人の操作の記録を消してから、利用者を消す。
  全部を一度に確定する。開いている接続は、次の ping (30 秒以内) で切れる。
- 拒否: 404「User not found」、409「User owns organizations and cannot be deleted」(組織を渡すか消してからやり直す)、
  403「Test account deletion is unavailable」、400「Confirm deletion of your own test account with DELETE」。
- ケース: 組織を作った人を消す → 409。連携の主を消す → 残りが 2 人以上なら一人が主になり、1 人なら連携を解く。

## security_event

実装: `native/src/app/commands_self.cpp`

### security-event.list

自分のアカウントに起きた、ログインや回復などの出来事を読む。口は `security_event.list`、認可は本人、proof は不要、
副作用は無く、使う相手は `browser`。

- 要求: どちらも省略できる。`only` は `"login"` だけで、ログイン (`session.new` と、回復が済んで入った `recovery.completed`) に絞る。
  `before` は出来事の `id` で、それより古い物を返す。自分の出来事でない `id` なら空。
- 応答: `events` に `{ id, kind, severity, detail, ip, createdAt }` の配列。新しい順に 50 件まで。`more` は、もっと古い物があるか。
  `severity` は `normal`、`high`、`critical` のどれか。`ip` はログインの接続元で、ログイン以外の出来事、残し始める前のログイン、
  接続元を確かめられなかったログインでは `null`。信頼する中継 (`CERNERE_TRUSTED_PROXIES`) が 1 つだけ伝えた値を残し、画面への知らせ (`security_alert`) と Discord の通知には入れない。
- ケース: 出来事が 2 件 → 新しい方が先。`only` が別の値 → 400「only must be login」。`before` が UUID でない → 400「before must be an event id」。

## user_access

利用の許可を申し込み、管理者が決める。
実装: `native/src/app/commands_self.cpp`、`ws_user_session.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `user_access.status` | 本人 | 不要 | なし | `browser` |
| `user_access.apply`、`user_access.withdraw` | 本人 | 不要 | 申請を作る、取り下げる | `browser` |
| `user_access.list` | システム管理者で、自分の状態も `active` | 不要 | なし | `browser` |
| `user_access.decide` | 同じ | 要 | 許可の状態を変え、その人の接続を切る | `browser` |

### user-access.status

自分の許可の状態と、最後の申請を読む。口は `user_access.status`。

- 要求: なし。
- 応答: `status` (`pending`、`active`、`locked`)。連携していれば主の状態。`request` は `{ id, state, purpose, createdAt }` か `null`。
  `state` は `open`、`approved`、`rejected`、`withdrawn`。
- ケース: 申請していない審査待ちの人 → `pending` と `null`。

### user-access.apply

利用の許可を申し込む。口は `user_access.apply`。

- 要求: `purpose:文字列` だけ (必須)。前後の空白を除いて 1〜500 文字。
- 応答: `requestId:UUID`。
- 拒否: 400「purpose is required」、400「Describe how you will use Cernere (1-500 characters)」、
  409「Only accounts waiting for approval can apply」、409「A request is already waiting for review」。
- ケース: 続けて 2 回申し込む → 2 回目は 409。

### user-access.withdraw

審査を待っている申請を取り下げる。口は `user_access.withdraw`。

- 要求: なし。
- 応答: `withdrawn:真偽`。取り下げる申請が無ければ `false`。
- ケース: 2 回続けて取り下げる → `true`、`false`。

### user-access.list

管理者が、審査する人の一覧を読む。口は `user_access.list`。

- 要求: `payload` を省けば、申請のある人。`status:文字列` (`requests`、`pending`、`active`、`locked`) で絞る。空の object は断る。
- 応答: `items` に、登録の古い順で 200 件まで。続きを読む方法は無い。
- 拒否: 400「status must be requests, pending, active or locked」、403「An active administrator is required」。

| `items` の項目 | 型 | 内容 |
|---|---|---|
| `userId`、`displayName`、`status`、`createdAt` | 文字列 | 対象の人 |
| `revision` | 整数 | `decide` に渡す版 |
| `registrationOrigin`、`registrationPlaceId` | 文字列か null | 登録した経路と場所 |
| `exception`、`defaultDecision` | 真偽、文字列か null | 会場の外からの登録なら `true` と `reject` |
| `vob` | object か null | Discord から登録した人の `{ discordUserId, guildJoinedAt, requiresApproval, approvalWindowDays }` |
| `request` | object か null | 審査を待つ申請の `{ id, purpose, createdAt }` |

- ケース: 管理者でない人 → 403。

### user-access.decide

管理者が、利用を許可する、断る、止める、止めたのを戻す。口は `user_access.decide`。

| 要求 (4 項目とも必須。ほかの項目は断る) | 型 | 値域 |
|---|---|---|
| `userId` | UUID | 自分以外 |
| `decision` | 文字列 | `approve` (`pending` から)、`reject` (`pending` から)、`lock` (どこからでも)、`unlock` (`locked` から) |
| `expectedRevision` | 整数 | `list` で読んだ `revision` |
| `reasonCode` | 文字列 | 空白を除いて 1〜64 文字 |

- 応答: `status` (変わった後の状態)、`revision` (1 増えた版)。
- 副作用: その人のログインを全部無効にし、開いている接続を、応答より前に `1008` で切る。`reject` と `lock` は、
  端末と、進んでいる回復も失効させる。Discord から登録した人を許可すると、組織の `member` にする。本人に知らせる。
- 拒否: 400「userId, decision, expectedRevision and reasonCode are required」、403「You cannot decide your own access」、
  403「An active administrator is required」、404「User not found」、
  409「This account changed since you loaded it; reload and try again」(一覧を読み直す)、
  409「Cannot <decision> an account that is <状態>」、409「The last active administrator cannot be locked here」。
- ケース: 古い `expectedRevision` → 409 で何も変わらない。`approve` → 本人の接続が `1008`、`revision` が 1 増える。

## login_alert

ログインなどの出来事を、連携した Discord の DM に送るための宛先を扱う。`channel` は `discord` だけ。
実装: `native/src/app/notify.cpp`、`commands_self.cpp`、`outbound.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `login_alert.list` | 本人 | 不要 | なし | `browser` |
| `login_alert.start` | 本人 | 要 (`login_alert.manage`) | 宛先を作り直し、DM を送る | `browser` |
| `login_alert.verify` | 本人 | 不要 | 宛先を有効にする | `browser` |
| `login_alert.remove` | 本人 | 要 (`login_alert.manage`) | 宛先を外す | `browser` |

### login-alert.list

今の宛先を読む。口は `login_alert.list`。

- 要求: なし。
- 応答: `targets` に `{ channel, verified, degraded }` の配列、`linked` に `{ discord:真偽 }`。`degraded` は、届かなくなった宛先。
- ケース: 確認の前 → `verified` が `false`。

### login-alert.start

連携した Discord の本人へ、6 桁の確認番号を DM で送る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/login-alert/start` のチェーン。`/auth` の `login_alert.start` も残す |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 本人。proof `login_alert.manage` |
| 副作用 | 確かめていない前の宛先を外し、新しい宛先を作る。DM が 1 通届く |
| `waitMs` / `timeoutMs` | 1000 / 90000。DB の 1 文の上限 30 秒、DM の 2 回で 20 秒、DB 30 秒を足し、余裕を加えた |
| `retainMs` / `durable` / `cancel` | 600000 (番号の期限と同じ) / `true` / `none` |
| 同時に進める数 | 本人につき 1 |

- 要求: `channel:"discord"` だけ (必須)。
- 応答: `sent:true`。

```text
login-alert-start
├─ target                       宛先の行を作る
├─ dm         after target      確認番号を届ける
│  ├─ dm-open                   Discord に DM の相手を開く
│  └─ dm-send after dm-open     番号を送る
└─ activate   after dm          番号の照合に使う値を書く
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限の時間 |
|---|---|---|---|---|---|---|
| `target` | - | 必須 | なし。宛先を応答に出さない | `not-linked`、`already-active` (再試行不可)、`database-failed` (再試行可) | 自分 (DB) | 30 秒 |
| `dm` | `target` | 必須 | なし。番号を応答に出さない | `child-failed`。作った行を外してから終える | 自分 | 20 秒 |
| `dm-open` | - | 必須 | なし | `refused` (再試行不可)、`rate-limited`、`unreachable` (再試行可) | Discord `POST /users/@me/channels` | 10 秒 |
| `dm-send` | `dm-open` | 必須 | なし | 同じ | Discord `POST /channels/{id}/messages` | 10 秒 |
| `activate` | `dm` | 必須 | なし | `target-changed`、`database-failed` (再試行可)。DM は届いている | 自分 (DB) | 30 秒 |

- 深さは 3、単位は最大 6。失敗したら次へ進まない。Discord の応答は 1 回 10 秒で打ち切る。送り直しはしない。
- チェーンが受け付ける前に断るのは、下の表の 400 と、proof の 403 だけ。ほかの行は `/auth` の口の答えで、チェーンでは段の理由になる。

| 拒否 | 条件 | 復旧 |
|---|---|---|
| 400「channel must be discord」 | ほかの値、余分な項目 | 要求を直す |
| 409「Link your Discord account first」 | Discord を連携していない | 連携する |
| 409「This notification target is already active」 | 同じ宛先が有効 | そのまま使う |
| 502「Discord cannot deliver a DM to this user」 | DM を受け取らない設定 (403、404) | Discord の設定を直す |
| 502「Discord rate limited」、「Discord API <番号>」、「Discord did not open a DM channel」 | Discord の拒否 | 時間を置く |
| 502「The confirmation message could not be delivered」 | 通信の失敗、時間切れ | 時間を置く |
| 502「Discord notifications are not configured」 | サーバに Bot の設定が無い | 管理者に頼む |
| 409「Notification target changed; start again」 | 送っている間に連携を変えた | 最初からやり直す |

| 入力・状況 | 期待結果 |
|---|---|
| 規定時間内に DM が送れる | `sent:true`。宛先はまだ `verified:false` |
| Discord の応答が遅い | 1 秒で `pending`。`dm` の終わりが push で届く |
| DM の送信が 403 | 失敗。宛先の行は外れていて、一覧に出ない |

切り替え: 通知の設定の画面はチェーンを使い、チェーンの無い版のサーバーでは `/auth` の口を使う。`/auth` の口は終わるまで答えず、
外を待つ最長 20 秒の間、同じ接続のほかの操作も待つ。

### login-alert.verify

DM で届いた番号を入れて、宛先を有効にする。口は `login_alert.verify`。

- 要求: `channel:"discord"`、`code:文字列` (数字 6 桁) の 2 項目だけ。
- 応答: `verified:true`。
- 回数の上限: 1 つの番号につき、間違いは 5 回まで。期限は 10 分。
- 拒否: 400「channel and code are required」、400「Enter the 6-digit code」、401「The code does not match」、
  401「The code has expired; send a new one」(期限切れ、5 回の間違い、連携を変えた)。
- ケース: 5 回間違えた後の正しい番号 → 期限切れの 401。

### login-alert.remove

宛先を外す。以後 DM は届かない。口は `login_alert.remove`。

- 要求: `channel:"discord"` だけ。
- 応答: `removed:真偽`。宛先が無ければ `false`。
- 拒否: 400「channel must be discord」。
- ケース: 有効な宛先を外す → `true`。外したことが出来事に残る。

## device_session

端末の記憶 (続けてログインできる状態) を扱う。
実装: `native/src/app/commands_self.cpp`、`device.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `device_session.list` | 本人 | 不要 | なし | `browser` |
| `device_session.revoke` | 本人 | 要 | その端末を失効させる | `browser` |
| `device_session.revoke_all` | 本人 | 要 | 全部のログインを無効にする | `browser` |

### device-session.list

使える端末の一覧を読む。口は `device_session.list`。

- 要求: なし。
- 応答: `enabled:真偽` (この機能を使う設定か)、`currentDeviceId?` (今の接続が端末の記憶から来たときだけ)、
  `devices` に `{ deviceId, clientKind, createdAt, lastUsedAt, expiresAt }` の配列。期限切れと失効は出ない。
- ケース: 期限切れの端末が 1 台 → 一覧に無い。

### device-session.revoke

自分の端末を 1 台失効させる。口は `device_session.revoke`。

- 要求: `deviceId:UUID` だけ (必須)。
- 応答: `revoked:真偽`。もう失効しているか、自分の端末でなければ `false`。
- 拒否: 400「Invalid device selection」。
- ケース: 失効した端末から開いていた接続 → 次の ping か要求で `1008`。

### device-session.revoke-all

全部の端末からログアウトする。口は `device_session.revoke_all`。

- 要求: なし。
- 応答: `revoked:整数` (失効させた端末の数)。
- 副作用: 端末、更新用の token、発行済みの access token、確認中の回復の手続きが、どれも使えなくなる。
  **今の接続も、応答の後に `1008` で切れる。** 出来事に残る。
- ケース: 端末の記憶が 0 台 → `0`。それでもログインは全部無効になる。

## signup_fields

サービスが利用の前に尋ねる入力項目を扱う。審査待ちの人も使える。
実装: `native/src/app/signup_fields.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `signup_fields.for_return` | 本人 | 不要 | なし | `browser` |
| `signup_fields.save` | 本人 | 不要 | サービスのデータに書き、キャッシュを消す | `browser` |

入力項目の形は `{ project, column, label, required, visibleWhen?, minimum?, input, columnType, maxLength, placeholder, help, options, visibleTo, sharedWith, value, filled }`。
保存先は、連携しているときは連携の番号の行になる。

### signup-fields.for-return

ログインの後に戻るサービスが、尋ねる項目を持つかどうかを調べる。口は `signup_fields.for_return`。

- 要求: `returnTo:文字列` だけ (必須、4096 文字まで)。Cernere の中の path で、`redirect_uri` か、
  `/composite/login` の `origin` に戻り先を書いたもの。
- 応答: 項目を尋ねるサービスなら `{ version, fields, projectKey, serviceName, missingRequired }`。`fields` は、
  今から入力してほしい項目だけ。登録の無い戻り先、尋ねないサービスなら `null`。
- 拒否: 400「returnTo is required」、501 (サービスの宣言が壊れている)。
- ケース: 戻り先が外の URL そのもの → `null`。登録の無い origin → `null`。

### signup-fields.save

入力した値を保存する。口は `signup_fields.save`。

- 要求: `projectKey:文字列` (128 文字まで)、`fields:object` (列の名前と値。名前は 128 文字まで) の 2 項目だけ。
- 応答: 通れば `ok:true` と、`for_return` と同じ項目。値が合わなければ **成功の応答として** `ok:false` と
  `fieldErrors` (列の名前と理由) を返し、何も保存しない。
- 拒否: 400「projectKey and fields are required」、404「This service does not ask for sign-up fields」、501。
- ケース: 必須の項目が無い → `ok:false`、`fieldErrors` に「入力してください」。前後の空白は除いて保存する。

## consent

サービスや、外のアプリ (OIDC の client) に渡してよい情報を、本人が見直す。保存先は連携の番号。
実装: `native/src/app/consent_flow.cpp`、`consent.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `consent.list`、`consent.get` | 本人 | 不要 | なし | `list` は `browser`、`get` はなし |
| `consent.decide`、`consent.revoke` | 本人 | 要 | 同意を書き換え、断った分のデータを隠す | `browser` |

対象は `subjectKind` (`project` か `oidc_client`) と `subjectKey` (project の key か client の ID、128 文字まで) で指す。

| 同意の形 (`Consent`) | 型 | 内容 |
|---|---|---|
| `serviceName`、`subjectKind`、`subjectKey` | 文字列 | 対象 |
| `mode` | 文字列 | `off`、`warn`、`enforce` |
| `view` | object | `{ version, declared, reconsent, required[], recommended[] }`。各権限は `{ key, kind, level, purpose, visibleTo, sharedBeyondSelf, privacyDependent, isNew, decision }` |
| `satisfied` | 真偽 | 今の宣言に答え終わっているか |
| `signupFields` | object か null | `{ version, fields }`。見直せる項目の全部 |
| `decidedAt`、`revokedAt` | 日時か null | 最後に決めた日時、取り消した日時 |

共通の拒否は、400「subjectKind, subjectKey (and recommended) are required」、404「Service not found or inactive」、
501 (宣言が壊れている)。

### consent.list

一度でも同意を決めたサービスを、全部読む。

- 要求: なし。
- 応答: `Consent` の配列。無効になったサービスと client は出ない。
- ケース: 取り消したサービス → `revokedAt` が入って残る。

### consent.get

一つのサービスの同意を読む。

- 要求: `subjectKind`、`subjectKey` (必須)。
- 応答: `Consent`。
- ケース: まだ決めていないサービス → `satisfied:false`、`decidedAt:null`。

### consent.decide

推奨の権限のうち、どれを許すかを決める。必須の権限は、いつも許したことになる。

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `subjectKind`、`subjectKey` | 文字列 | 必須 | 上のとおり |
| `recommended` | 文字列の配列 | 必須 | 許す権限の key。100 件、1 件 160 文字まで。宣言に無い key は無視する |
| `fields` | object | 任意 | 入力項目の値。[signup-fields.save](#signup-fieldssave) と同じ検査 |

- 応答: 書き換えた後の `Consent`。値が合わなければ、成功の応答として `fieldErrors` だけを返し、何も保存しない。
- 副作用: 断った `user_data.module:*` の列を空にし、値は消した列として残す。そのサービスに預けた OAuth の token も消す。
  許し直しても値は戻らない。
- ケース: `user_data.module:home` を含めない → その module の列が空になる。

### consent.revoke

サービスの利用をやめる。`identity.basic` のほかの全部を断ったことにする。

- 要求: `subjectKind`、`subjectKey` (必須)。
- 応答: `Consent` (`satisfied:false`、`revokedAt` あり)。
- 副作用: `consent.decide` で全部を断ったときと同じ。次にそのサービスへログインするときに、もう一度尋ねる。
- 拒否: 404「No consent to revoke for this service」。
- ケース: 決めたことの無いサービス → 404。

## managed_project

サービスに登録した自分のデータを見る、断る。管理の操作は [ws-user-admin.md](ws-user-admin.md#managed_project)。
実装: `native/src/app/commands_project.cpp`、`consent_flow.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `managed_project.my_data`、`my_data_all`、`overview` | 本人 | 不要 | なし | `browser` |
| `managed_project.open_url` | 本人 | 不要 | なし | `browser` |
| `managed_project.list_optouts` | 本人 | 不要 | なし | `browser` |
| `managed_project.optout`、`remove_optout` | 本人 | 不要 | 拒否を記録し、データを隠す | `browser` |

`open_url` のほかは、データの行を連携の番号で探し、サービスを使える人だけに答える。共通の拒否は
403「This account is locked.」、403「This account is waiting for approval. …」、
403「This account left its federation while the federation still uses its number. …」(連携に戻るか、連携を解く)。

### managed-project.my-data

一つのサービスにある、自分のデータを読む。口は `managed_project.my_data`。

- 要求: `projectKey:文字列` (必須)。
- 応答: `projectKey`、`projectName`、`schema` (列の名前と宣言)、`data` (列の名前と値、行が無ければ `null`)。
  消した列と内部の列は出ない。
- 拒否: 404「Project not found」。
- ケース: 消した列がある → `schema` にも `data` にも無い。

### managed-project.my-data-all

有効な全サービスの自分のデータを読む。口は `managed_project.my_data_all`。

- 要求: なし。
- 応答: [managed-project.my-data](#managed-projectmy-data) の応答の配列。`projectKey` の順。件数の上限は無い。
- ケース: 列を持たないサービス → `schema:{}`、`data:null` で入る。

### managed-project.overview

ダッシュボード用に、サービスごとの使い具合を読む。

- 要求: なし。
- 応答: `{ key, name, description, isActive, totalColumns, filledColumns, inUse, connectionCount, lastConnectedAt, frontendUrl }`
  の配列。列を持たないサービスは出ない。`inUse` は、値の入った列が 1 つでもあるか。`connectionCount` は、このプロセスにつながる
  サービスの接続の数。
- ケース: 値を 1 つ持つ → `filledColumns:1`、`inUse:true`。

### managed-project.open-url

サービスを開くための URL を受け取る。口は `managed_project.open_url`。同意が要るかどうかは、開いた先のログインで確かめる。

- 要求: `projectKey:文字列` (必須)。
- 応答: `url` だけ。登録した `frontend_url`。
- 拒否: 404「Project not found」、400「Project is inactive」、400「Project has no frontend_url configured」、
  401「Invalid Composite destination」(URL が、許したログインの戻り先に無い)。
- ケース: 登録済みのサービス → 項目は `url` の 1 つだけ。

### managed-project.list-optouts

一つのサービスで断った module を読む。口は `managed_project.list_optouts`。

- 要求: `projectKey:文字列` (必須)。
- 応答: `{ userId, serviceId, categoryKey, optedOutAt }` の配列。`userId` は連携の番号、`categoryKey` は `module:<名前>`。
- ケース: 知らない `projectKey` → 空。

### managed-project.optout

サービスの module を一つ断る。その module の列を空にし、**そのサービスに預けた OAuth の token を全部消す。**

- 要求: `projectKey:文字列`、`moduleKey:文字列` (どちらも必須)。
- 応答: `projectKey`、`moduleKey`、`message`、`deletedColumns:文字列の配列`。サービスが無ければ拒否だけを記録し、
  `message` が `Opted out (no project)` で `deletedColumns` は無い。
- ケース: 値のある列を持つ module → 列の名前が `deletedColumns` に入り、値は消した列として残る。

### managed-project.remove-optout

断ったのを取り消す。隠した値は戻らない。口は `managed_project.remove_optout`。

- 要求: `projectKey:文字列`、`moduleKey:文字列` (どちらも必須)。
- 応答: `projectKey`、`moduleKey`、`message:"Opt-out removed"`。記録が無くても同じ。
- ケース: 断って戻す → [managed-project.my-data](#managed-projectmy-data) の値は `null` のまま。

## mcp_grant

MCP のアプリに許した権限を、本人が見て取り消す。決まりは [mcp-oauth-auth.md](../feature/mcp-oauth-auth.md)。
実装: `native/src/app/mcp.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `mcp_grant.list` | 本人。`user_id` で他人を見るのはシステム管理者 | 不要 | なし | なし |
| `mcp_grant.revoke` | 同じ | 要 | 許可と token を失効させる | なし |

### mcp-grant.list

許した権限の一覧を読む。口は `mcp_grant.list`。

- 要求: `user_id?:UUID`。省けば自分。
- 応答: `{ grantId, projectKey, resource, connectorId, clientId, deviceId (無ければ null), permissions:文字列の配列, createdAt, expiresAt, revokedAt (有効なら null) }`
  の配列。新しい順。失効したものも出る。件数の上限は無い。
- 拒否: 400「Invalid user_id」。
- ケース: 管理者でない人が他人の `user_id` を渡す → 403。

### mcp-grant.revoke

許可を一つ取り消す。口は `mcp_grant.revoke`。

- 要求: `grant_id:UUID` (必須)、`user_id?:UUID`。
- 応答: `revoked:true`。もう失効していても同じ。
- 拒否: 400「Invalid grant_id」、404「MCP grant not found」(無い、対象の人のものでない)。
- ケース: 取り消した後 → その access token を MCP の確認の口が無効と答える。

## mcp_device

MCP の中継をする端末の公開鍵を、本人のものとして登録する。
実装: `native/src/app/mcp.cpp`、`device_proof.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `mcp_device.register` | 本人 | 要 | 鍵を登録する | なし (端末の中継が使う決まり) |
| `mcp_device.revoke` | 本人 | 要 | 鍵と、その端末に結び付いた許可を失効させる | なし |
| `mcp_device.list` | 本人 | 不要 | なし | なし |

### mcp-device.register

端末の公開鍵を登録する。口は `mcp_device.register`。

- 要求: `public_key:文字列` (必須)。P-256 の公開鍵 (SPKI DER) の base64url、122 文字。
- 応答: `device_id:UUID`。同じ鍵をもう一度送ると、別の番号で登録する。
- 拒否: 400「Invalid public_key」、400「Invalid device public key」。
- ケース: 形の違う鍵 → 400。proof は使い終わる。

### mcp-device.revoke

端末の鍵を失効させる。口は `mcp_device.revoke`。

- 要求: `device_id:UUID` (必須)。
- 応答: `revoked:true`。自分のものでない番号、もう失効した番号でも同じ。
- 拒否: 400「Invalid device_id」。
- ケース: 失効させる → [mcp-device.list](#mcp-devicelist) の `revoked_at` に日時が入る。

### mcp-device.list

登録した端末を読む。口は `mcp_device.list`。

- 要求: なし。
- 応答: `{ device_id, created_at, revoked_at (有効なら null) }` の配列。古い順。失効したものも出る。
- ケース: 登録していない → 空。
