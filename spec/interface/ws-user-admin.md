---
title: 利用者の WebSocket — 組織と管理の操作
type: interface
service: cernere
domain: organization-management
status: implemented
---

# 利用者の WebSocket — 組織と管理の操作

組織の人とプロジェクト、サービスの登録、外のアプリ、Bot、拠点の資格、GLab の在籍を扱う操作。接続、送る形、共通の拒否、
action proof は [ws-user.md](ws-user.md) に、本人の操作は [ws-user-account.md](ws-user-account.md) にある。

読み方:

- 各 module の表の「口」は、`module_request` に書く `module.action`。「proof」は、直前のパスキーの確認が要るか。
- 認可の「管理者」は、有効な役割が `admin` の人 (連携していれば主の役割)。「利用者」は、許可された人の全員。
- 拒否の `409「…」` は、`error` の `message`。数字は分類で、応答には出ない。共通の拒否は書かない。
- 答え方は、GLab の 6 つと [discord-bot.register-commands](#discord-botregister-commands) のほかは `単発`、`waitMs` は
  どれも 1000。チェーンの節の木と単位はこれからの形の定義で、今の動きは「切り替え」の表に書く。
- 日時は UTC の ISO 8601 の文字列。

## organization

実装: `native/src/app/commands_project.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `organization.list` | 利用者 (自分の組織だけ) | 不要 | なし | `browser` |
| `organization.get` | 組織の人か管理者 | 不要 | なし | なし |
| `organization.presence` | 組織の人か管理者 | 不要 | なし | `browser` |
| `organization.create` | 管理者 | 不要 | 組織を作り、自分を `owner` にする | `browser` |
| `organization.update` | 管理者 | 不要 | 名前と説明を変える | なし |
| `organization.delete` | 管理者 | 要 | 組織を消す | なし |

組織の中の役割は、強い順に `owner`、`maintainer` と `admin` (同じ強さ)、`leader`、`member`。組織に入っている人は、
**管理者でも、組織の中の役割で判定する。** 組織の形は `{ id, name, slug, description, createdBy, createdAt, updatedAt }`。
見る操作の拒否は 404「Organization not found」で、組織が無いのか、入っていないのかを区別しない。

### organization.list

- 自分が入っている組織を読む。要求: なし。応答: 組織の形に `myRole` を足したものの配列。知らない役割の組織は出ない。
- ケース: 入っていない管理者 → その組織は出ない。

### organization.get

- 一つの組織を読む。要求: `organizationId:UUID` (必須)。応答: 組織の形。
- ケース: 組織の外の人 → 404。

### organization.presence

- 組織の人が、今 Cernere の画面につないでいるかを読む。要求: `organizationId:UUID` (必須)。
- 応答: `{ userId, online:真偽 }` の配列。このプロセスの接続だけを見る。
- ケース: 画面を閉じた人 → `online:false`。

### organization.create

- 組織を作る。要求: `name:文字列`、`slug:文字列` (どちらも必須)、`description?:文字列`。長さと形の検査は無い。
- 応答: 組織の形 (`updatedAt` は無い)。
- 拒否: 409「Organization slug already exists」(`slug` が使われている)。別の `slug` にする。
- ケース: 作った人が [member.list](#memberlist) に `owner` で出る。

### organization.update

- 名前と説明を変える。要求: `organizationId:UUID`、`name:文字列` (必須)、`description?:文字列` (省けば前のまま)。
- 応答: `ok:true`。無い組織でも同じ。拒否: 404「Organization not found」(UUID でない)。
- ケース: 組織の `leader` で管理者でない人 → 403「System admin required」。

### organization.delete

- 組織を、所属と有効にしたプロジェクトの記録ごと消す。顔の同意をした人の分は、施設へ失効の指示を残す。
- 要求: `organizationId:UUID` (必須)。応答: `ok:true`。無い組織でも同じ。拒否: 404「Organization not found」(UUID でない)。
- ケース: 消した後に [organization.get](#organizationget) → 404。

## member

実装: `native/src/app/commands_project.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `member.list` | 組織の人か管理者 | 不要 | なし | `browser` |
| `member.add` | `leader` 以上か、組織に入っていない管理者 | 不要 | 人を足す | `browser` |
| `member.update_role` | 同じ | 要 | 役割を変える | `browser` |
| `member.remove` | 同じ。自分が抜けるのは誰でも | 要 | 人を外し、その施設での顔の同意を失効させる | `browser` |

共通の拒否: 403「Insufficient organization permissions」、403「Unknown organization role: <役割>」、
403「Cannot assign a role above your own」(自分より強い役割は付けられない)。

### member.list

- 組織の人を読む。要求: `organizationId:UUID` (必須)。
- 応答: `{ userId, role, joinedAt, login, displayName, avatarUrl }` の配列。件数の上限は無い。拒否: 404「Organization not found」。

### member.add

- 人を足す。要求: `organizationId:UUID`、`userId:UUID` (必須)、`role?:文字列` (省けば `member`)。応答: `ok:true`。
- 拒否: 共通のほか、もう入っている人と、いない利用者も断る。文は決めていない。
- ケース: `leader` が `owner` を付ける → 403。

### member.update-role

- 役割を変える。口は `member.update_role`。要求: `organizationId:UUID`、`userId:UUID`、`role:文字列` (全部必須)。応答: `ok:true`。
- 拒否: 404「Member not found」、403「Cannot change a member ranked above you」。
- ケース: 同じ接続のまま役割を下げられた人 → 次の操作から新しい役割で判定する。

### member.remove

- 人を外す。自分を指せば抜ける。要求: `organizationId:UUID`、`userId:UUID` (必須)。応答: `ok:true`。
- 拒否: 404「Member not found」、403「Cannot remove a member ranked above you」。
- ケース: 最後の `owner` も自分で抜けられる。入っていない組織から自分を外す → `ok:true`。

## project_definition

組織で有効にできるプロジェクトの種類。サービスの登録は [managed_project](#managed_project)。
実装: `native/src/app/commands_project.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `project_definition.list`、`get` | 利用者 | 不要 | なし | なし |
| `project_definition.create`、`update` | 管理者 | 不要 | 定義を作る、変える | なし |
| `project_definition.delete` | 管理者 | 要 | 定義を消し、有効にしていた組織からも外れる | なし |

定義の形は `{ id, code, name, dataSchema, commands, pluginRepository, createdAt, updatedAt }`。

### project-definition.list

- 全部の定義を読む。口は `project_definition.list`。要求: なし。応答: 定義の形の配列。

### project-definition.get

- 一つを読む。口は `project_definition.get`。要求: `id:UUID` (必須)。応答: 定義の形。拒否: 404「Project definition not found」。

### project-definition.create

- 定義を作る。口は `project_definition.create`。応答: `id:UUID`。拒否: 409「Project definition code already exists」。
- 要求: `code:文字列`、`name:文字列` (必須)、`dataSchema?` (省けば `{}`)、`commands?` (省けば `[]`)、`pluginRepository?:文字列`。
- ケース: 同じ `code` をもう一度 → 409。

### project-definition.update

- `code` のほかを変える。口は `project_definition.update`。要求: `id:UUID`、`name:文字列` (必須) と、`create` の残りの項目。
  `dataSchema` と `commands` は、**省くと空に戻る。** `pluginRepository` は、省けば前のまま。応答: `ok:true`。無い定義でも同じ。

### project-definition.delete

- 定義を消す。口は `project_definition.delete`。要求: `id:UUID` (必須)。応答: `ok:true`。拒否: 404「Project definition not found」(UUID でない)。
- ケース: 消した後に読む → 404。

## org_project

組織で使うプロジェクトを決める。
実装: `native/src/app/commands_project.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `org_project.list` | 組織の人か管理者 | 不要 | なし | なし |
| `org_project.enable` | `leader` 以上か、組織に入っていない管理者 | 不要 | 有効にする | なし |
| `org_project.disable` | 同じ | 要 | 無効にする | なし |

### org-project.list

- 有効なプロジェクトを読む。口は `org_project.list`。要求: `organizationId:UUID` (必須)。
- 応答: [定義の形](#project_definition)の配列。拒否: 404「Organization not found」。

### org-project.enable

- 有効にする。口は `org_project.enable`。要求: `organizationId:UUID`、`projectDefinitionId:UUID` (必須)。応答: `ok:true`。
- 拒否: 403「Insufficient organization permissions」、409「Project is already enabled for this organization」、
  404「Organization or project definition not found」。
- ケース: 2 回続けて有効にする → 2 回目は 409。

### org-project.disable

- 無効にする。口は `org_project.disable`。要求は `enable` と同じ。応答: `ok:true`。有効でなくても同じ。

## managed_project

Cernere につなぐサービスの登録と定義。定義の書き方は [project-management.md](../feature/project-management.md)、本人のデータの操作は
[ws-user-account.md](ws-user-account.md#managed_project)。
実装: `native/src/app/commands_project.cpp`、`project_schema.cpp`、`project_registry.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `managed_project.list`、`get` | 利用者 | 不要 | なし | `browser` |
| `managed_project.templates`、`get_template` | 利用者 | 不要 | なし | `browser` |
| `managed_project.connections`、`definition_history` | 利用者 | 不要 | なし | なし |
| `managed_project.register` | 管理者 | 不要 | サービスと保存用の表を作る | `browser` |
| `managed_project.update_schema` | 管理者 | 要 | 定義を変え、列を足し、全員分のキャッシュを消す | `browser` |
| `managed_project.delete` | 管理者 | 要 | サービスを止める | `browser` |
| `managed_project.rotate_secret` | 管理者 | 要 | 秘密の鍵を作り直す | `browser` |

### managed-project.list

- 全部のサービスを、つながり具合と一緒に読む。口は `managed_project.list`。要求: なし。止めたサービスも出る。
- 応答: `{ key, name, description, isActive, createdAt, frontendUrl, connectionCount, lastConnectedAt, lastDisconnectedAt }` の配列。
  つながりは、このプロセスが起動してからの分。

### managed-project.get

- 一つのサービスの定義を読む。口は `managed_project.get`。要求: `key:文字列` (必須)。拒否: 404「Project not found」。
- 応答: `key`、`name`、`description`、`clientId`、`schemaDefinition`、`columnsByModule` (module ごとの `{ name, type, description }`)、
  `isActive`、`createdAt`、`updatedAt`。秘密の鍵は出ない。

### managed-project.connections

- サービスの今の接続を読む。口は `managed_project.connections`。要求: `projectKey:文字列` (必須)。拒否: 404「Project not found」。
- 応答: `connectionCount`、`lastConnectedAt`、`lastDisconnectedAt`、`connections` に `{ connectionId, clientId, connectedAt }` の配列。

### managed-project.templates

- 登録の画面で選ぶ、ひな形の一覧を読む。口は `managed_project.templates`。要求: なし。応答: `{ key, name, description }` の配列。

### managed-project.get-template

- ひな形を一つ読む。口は `managed_project.get_template`。要求: `key:文字列` (必須)。応答: 定義の全体。
- ケース: 知らない `key` → 汎用のひな形。

### managed-project.register

サービスを登録し、つなぐための資格を発行する。止めたサービスを登録し直すと、資格とデータはそのままで有効に戻り、定義は丸ごと替わる。

- 要求: 定義の全体。`project.key` (英字で始まる 2〜63 文字の英数字、`_`、`-`) と `project.name` が必須。
- 応答: 新しい登録は `message`、`key`、`name`、`clientId`、`clientSecret`、`tableCreated:false`、`columnsAdded`。
  **`clientSecret` は、この応答でだけ返る。** 有効に戻したときは `message:"Project reactivated"`、`key`、`columnsAdded`。
- 拒否: 409「Project '<key>' already exists」、409「Project storage is unavailable」、400「Invalid definition: <場所>」、
  400「Column type change is not supported: <列>」、400「Invalid consent declaration: …」、
  400「composite_origins must contain canonical HTTPS origins …」、400「hub_url must be a canonical HTTPS origin」。
- ケース: 定義に誤りがある → 何も登録しない。同じ `key` をもう一度 → 409。

### managed-project.update-schema

サービスの定義を変える。口は `managed_project.update_schema`。

- 要求: `key:文字列` (必須) と、変える定義。`endpoint`、`consent`、`signup_fields` と管理者の項目は、省けば前のまま。
  **`user_data.columns` は、省いた列が消した扱いになる** (値は残る)。
- 応答: `message:"Schema updated"`、`key`、`columnsAdded:文字列の配列`。変えるたびに履歴の版が 1 増える。
- 拒否: 404「Project not found」、400「Project key in body does not match request key」と、`register` の 400。
- ケース: 列を足す → `columnsAdded` に名前が入る。型を変える → 400 で何も変わらない。

### managed-project.delete

- サービスを止める。表とデータは残る。口は `managed_project.delete`。要求: `key:文字列` (必須)。拒否: 404「Project not found」。
- 応答: `message:"Project deactivated"`、`key`。戻すには [managed-project.register](#managed-projectregister)。

### managed-project.rotate-secret

- 秘密の鍵を作り直す。口は `managed_project.rotate_secret`。前の鍵は使えなくなる。
- 要求: `key:文字列` (必須)。拒否: 404「Project not found」。
- 応答: `message`、`key`、`clientId`、`clientSecret` (この応答でだけ返る)。

### managed-project.definition-history

- 定義の版を全部読む。口は `managed_project.definition_history`。要求: `key:文字列` (必須)。
- 応答: `{ id, version, definition, appliedBy (不明なら null), createdAt }` の配列。新しい版から。件数の上限は無い。無いサービスなら空。

## account_recovery

パスキーを失くした人が、もう一度登録するための許可を、管理者が出す。
実装: `native/src/app/recovery.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `account_recovery.issue` | 管理者 | 要 | 回復の許可を作る | `browser` |
| `account_recovery.revoke` | 管理者 | 要 | 許可を取り消す | `browser` |
| `account_recovery.freeze` | 管理者 | 要 | 本人が進めている回復を止める | なし |

共通の拒否: 400「Invalid recovery selection」(形の違い、余分な項目)、403「Administrator required」。

### account-recovery.issue

回復の許可を作る。口は `account_recovery.issue`。期限は 15 分、使えるのは 1 回。

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `userId` | UUID | 必須 | 回復する人 |
| `revokeAllExistingPasskeys` | 真偽 | 必須 | 今のパスキーを全部止めるか |
| `revokePasskeyIds` | UUID の配列 | `false` のとき必須 | 止めるパスキー。100 件まで |

- 応答: `grantId:UUID`、`token:文字列` (この応答でだけ返る)、`expiresAt`。パスキーを止めるのは、本人が登録し終えたとき。
- 拒否: 400「Select either all passkeys or specific passkeys」、400「Recovery scope contains an unavailable passkey」、
  403「An active administrator and existing target user are required」。

### account-recovery.revoke

- 使っていない許可を取り消す。口は `account_recovery.revoke`。要求: `grantId:UUID` だけ。応答: `revoked:真偽`。使用済みなら `false`。
- ケース: 2 回続けて取り消す → `true`、`false`。

### account-recovery.freeze

- 本人のリカバリー QR で進んでいる回復を止める。口は `account_recovery.freeze`。要求: `userId:UUID` だけ。応答: `frozen:真偽`。
- ケース: 進んでいる回復が無い → `false`。

## enterprise

Cloudflare Access を通る企業アプリの設定。ログインの側は [cloudflare-enterprise-sso.md](../feature/cloudflare-enterprise-sso.md)。
実装: `native/src/app/enterprise_admin.cpp`、`enterprise_session.cpp`

どの操作も認可は管理者、使う相手は `browser`。proof は `enterprise.list` のほかは要る。要求の項目は全部必須で、余分な項目があれば断る。
DB などの失敗は 503「Enterprise configuration could not be saved or loaded. Reload and check the selected registrations.」になる。

### enterprise.list

- 設定の画面に要るものをまとめて読む。副作用は無い。要求: なし。応答は次の配列。件数の上限は無い。
  `connections` (`save-connection` の応答と同じ形)、`identities` (`{ projectKey, userId, isActive }`)、`organizations` (`{ id, name }`)、
  `projects` (`{ key, name, isActive }`)、`clients` (`{ clientId, name, redirectUris, isActive }`)、
  `members` (`{ organizationId, userId, name, role }`)、
  `suggestions` (`{ projectKey, subjectHash, userId, name, firstSeenAt, lastSeenAt }`)。

### enterprise.save-connection

サービスと、組織、Cloudflare のチームを結び付ける。口は `enterprise.save_connection`。チームか組織を変えると、前の人の対応付けを全部消す。

| 要求 | 型 | 値域 |
|---|---|---|
| `projectKey`、`oidcClientId` | 文字列 | 1〜128 文字。登録済み |
| `organizationId` | UUID | 登録済みの組織 |
| `teamDomain` | 文字列 | `<チーム>.cloudflareaccess.com` |
| `audience` | 文字列 | 小文字の 16 進数 64 桁 |
| `requireMfa`、`isActive` | 真偽 | - |
| `maxAuthenticationAge`、`maxSessionSeconds` | 整数 | 60〜86400 秒 |
| `expectedRevision` | UUID か null | 読んだ `revision`。新しく作るときは `null` |

- 応答: 保存した接続 (`projectKey` から `isActive` までの 9 項目と、`revision`、`updatedAt`)。
- 拒否: 400「Invalid enterprise connection settings」、409「Connection changed. Reload before saving.」、
  400「Select a registered organization, project, and OIDC client with the exact Cloudflare callback」、
  400「Activate the project and OIDC client first」。
- ケース: 古い `expectedRevision` → 409 で何も変わらない。

### enterprise.save-identity

- 人と Cloudflare の利用者を結び付ける。口は `enterprise.save_identity`。応答: `saved:true`。
- 要求: `projectKey:文字列`、`userId:UUID`、`cloudflareSubject:UUID`、`isActive:真偽`。`cloudflareSubject` は hash だけを保存する。
- 拒否: 400「Select a user and the Cloudflare subject UUID」、404「Enterprise connection not found」、
  400「Add this user to the organization first」、409「Cloudflare subject is already assigned」。

### enterprise.accept-suggestion

- ログインのときに残った提案を、対応付けとして確定する。口は `enterprise.accept_suggestion`。proof は `enterprise.save_identity`。
- 要求: `projectKey:文字列`、`userId:UUID`、`subjectHash:文字列` (16 進数 64 桁)。応答: `saved:true`。
- 拒否: 400「Select the suggestion to accept」、404「This suggestion no longer exists; reload」と、`save-identity` の 404、400、409。
- ケース: 同じ提案を 2 回確定する → 2 回目は 404。

### enterprise.revoke-user

- 人の対応付けを止める。口は `enterprise.revoke_user`。要求: `projectKey:文字列`、`userId:UUID`。応答: `revoked:真偽` (無ければ `false`)。
- 拒否: 400「Select the project and user to revoke」。

## oidc_client

Cernere でログインする外のアプリ。決まりは [oidc-provider.md](../feature/oidc-provider.md)。
実装: `native/src/app/oidc_clients.cpp`

どの操作も認可は管理者。使う相手は `update_consent` のほかは `browser`。proof は `rotate_secret`、`update_redirect_uris`、`disable`、
`update_consent` で要る。
client の形は `{ id, clientId, name, redirectUris, scopes, isActive, tokenEndpointAuthMethod, mcpOnly, consentMode, consent, lastUsedAt, createdAt }`。
対象を指す操作の拒否は 404「OIDC client not found」。

### oidc-client.list

- 全部を、登録の古い順で読む。口は `oidc_client.list`。要求: なし。応答: client の形の配列。秘密の鍵は出ない。

### oidc-client.register

外のアプリを登録する。口は `oidc_client.register`。

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `name` | 文字列 | 必須 | 空白だけは不可 |
| `redirectUris` (または `redirect_uris`) | 文字列の配列 | 必須 | 1 件以上。https。`localhost` と `127.0.0.1` は http も可。`#` は不可 |
| `scopes` | 文字列の配列 | 任意 | `openid`、`email`、`profile`。省けば全部。`openid` はいつも入る |
| `token_endpoint_auth_method` | 文字列 | 任意 | `client_secret_basic` (既定)、`client_secret_post`、`none` |
| `mcp_only` | 真偽 | 任意 | `none` なら必ず `true` になる |

- 応答: `client` (client の形)、`clientSecret:文字列か null` (この応答でだけ返る)。
- 拒否: 400「name is required」、400「redirect_uri must use https (got …)」、400「unsupported scope: …」、
  400「Invalid token_endpoint_auth_method」など、合わない項目の文言。
- ケース: `scopes:["email"]` → `["openid","email"]`。`none` → `clientSecret` が `null`。

### oidc-client.rotate-secret

- 秘密の鍵を作り直す。口は `oidc_client.rotate_secret`。前の鍵はすぐ使えなくなる。要求: `clientId:文字列` (必須)。
- 応答: `register` と同じ形。拒否: 400「Public clients have no secret」。

### oidc-client.update-redirect-uris

- 戻り先を丸ごと替える。口は `oidc_client.update_redirect_uris`。要求: `clientId:文字列`、`redirectUris:文字列の配列` (必須)。
- 応答: client の形。拒否: `register` と同じ 400。

### oidc-client.enable

- 止めたアプリを使えるようにする。口は `oidc_client.enable`。proof は要らない。要求: `clientId:文字列` (必須)。応答: client の形。

### oidc-client.disable

- アプリを止める。口は `oidc_client.disable`。要求: `clientId:文字列` (必須)。応答: client の形 (`isActive:false`)。

### oidc-client.update-consent

- 同意の宣言と、確かめ方を変える。口は `oidc_client.update_consent`。使う相手はまだ無い。応答: client の形。
- 要求: `clientId:文字列` (必須)、`consentMode?` (`off`、`warn`、`enforce`)、`consent?:object か null` (`null` で消す)。省けば前のまま。
- 拒否: 400「consentMode must be off, warn or enforce」、400「Invalid consent declaration: …」(版を下げる、scope を超える)。

## oidc_keys

### oidc-keys.status

- 署名の鍵の番号を読む。実装: `native/src/app/oidc_keys.cpp`。口は `oidc_keys.status`。認可は管理者、proof は不要、副作用は無く、使う相手は `browser`。
- 要求: なし。応答: `enabled:真偽`、`activeKid:文字列か null`、`keys` に `{ kid, current:真偽 }` の配列。鍵そのものは出ない。

## mcp_connector

MCP の宛先 (resource) ごとの設定。決まりは [mcp-oauth-auth.md](../feature/mcp-oauth-auth.md)。
実装: `native/src/app/mcp.cpp`

どの操作も認可は管理者で、使う相手はまだ無い。proof は `list` のほかは要る。
設定の形は `{ connectorId, projectKey, resource, clientId, allowedPermissions, requireDeviceChallenge, accessTokenTtlSec, refreshTokenTtlSec, isActive }`。
形の違いは 400「Invalid <項目>」、無い番号は 404「MCP connector not found」。

### mcp-connector.create

宛先を足す。口は `mcp_connector.create`。応答は設定の形。

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `project_key` | 文字列 | 必須 | 有効なサービス。128 文字まで |
| `resource` | 文字列 | 必須 | https の URL。2048 文字まで |
| `client_id` | 文字列か null | 任意 | 有効な OIDC の client。省けば、どの client でもよい |
| `allowed_permissions` | 文字列の配列 | 必須 | `a:b:c` の形。100 件、1 件 128 文字まで |
| `require_device_challenge`、`is_active` | 真偽 | 任意 | 既定は `true` |
| `access_token_ttl_sec`、`refresh_token_ttl_sec` | 整数 | 任意 | 1〜1800、1〜2592000。既定は上限 |

- 拒否: 404「Active project not found」、404「Active OIDC client not found」、
  409「An MCP connector already owns this resource and client」。

### mcp-connector.list

- 全部を、サービスと resource の順で読む。口は `mcp_connector.list`。要求: なし。応答: 設定の形の配列。

### mcp-connector.update-permissions

- 許してよい権限を丸ごと替える。口は `mcp_connector.update_permissions`。要求: `connector_id:UUID`、`allowed_permissions` (必須)。
- 応答: 設定の形。減らした権限は、発行済みの token でもすぐ使えなくなる。

### mcp-connector.set-active

- 宛先を使えるようにする、止める。口は `mcp_connector.set_active`。要求: `connector_id:UUID`、`is_active:真偽` (必須)。
- 応答: 設定の形。止めると、その宛先の許可を全部失効させる。戻しても、許可は戻らない。

## discord_bot

V.O.B の登録に使う Discord の Bot の設定。1 組だけ持つ。決まりは [vob-discord-registration.md](../feature/vob-discord-registration.md)。
実装: `native/src/app/vob_settings.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `discord_bot.get` | 管理者 | 不要 | なし | `browser` |
| `discord_bot.update` | 管理者 | 要 | 設定を書き換える | `browser` |
| `discord_bot.register_commands` | 管理者 | 不要 | Discord のサーバーのコマンドを置き換える | `browser` |

DB や復号などの失敗は 503「Discord Bot の設定を読み書きできませんでした。」になる。

### discord-bot.get

- 設定を読む。口は `discord_bot.get`。要求: なし。応答: `enabled`、`applicationId`、`publicKeyHex`、`hasBotToken`、`botTokenUnreadable`、
  `guildId`、`organizationId`、`adminChannelId`、`approvalWindowDays`、`ready` (全部揃って使えるか)、`interactionsEndpointUrl`、`updatedAt`。token は返さない。

### discord-bot.update

設定を丸ごと替える。口は `discord_bot.update`。応答は `get` と同じ形。

| 要求 (余分な項目は断る) | 型 | 必須 | 値域 |
|---|---|---|---|
| `enabled` | 真偽 | 必須 | `true` なら、ほかの必要な値が揃っていること |
| `applicationId`、`guildId`、`adminChannelId` | 文字列か null | 必須 | Discord の ID (数字 5〜25 桁)。空は未設定 |
| `publicKeyHex` | 文字列か null | 必須 | 16 進数 64 桁 |
| `organizationId` | 文字列か null | 必須 | UUID |
| `botToken` | 文字列 | 任意 | 256 文字まで。省くか空なら、今の token を残す |
| `approvalWindowDays` | 整数 | 必須 | 0〜90 |

- 拒否: 400「<項目> の形式が正しくありません」、400「有効にするには Application ID・Public Key・…が必要です」、形の違いの 400。
- ケース: `botToken` を省く → 前の token のまま。

### discord-bot.register-commands

保存した設定で、Discord のサーバーに `/register` を登録する。同じ内容で上書きするので、何度送ってもよい。

- 口は `POST /api/discord-bot/register-commands` のチェーン。`/auth` の `discord_bot.register_commands` も残す。要求の項目は無い。`waitMs` は 1000、`timeoutMs` は 45000
  (DB の上限 30 秒と、Discord の 10 秒に、余裕を加えた)、`retainMs` は 600000、`durable` は `true`、`cancel` は `none`、
  同時に進める数は全体で 1。

```text
discord-bot-register-commands
├─ settings                  設定を読み、揃っているか確かめる
└─ put      after settings   Discord へ登録する
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限の時間 |
|---|---|---|---|---|---|---|
| `settings` | - | 必須 | なし | `not-configured` (再試行不可)、`database-failed` (再試行可) | 自分 (DB) | 30 秒 |
| `put` | `settings` | 必須 | `registered:文字列[]` | `refused`、`unreachable` (再試行可)。届いたか分からなければ `effect` は `unknown` | Discord `PUT …/guilds/{id}/commands` | 10 秒 |

- 深さは 2、単位は最大 3。応答: `registered:文字列の配列` (登録したコマンドの名前)。
- チェーンの拒否: 403「System admin required」、400 (項目がある)。設定の不足と Discord の失敗は、上の段の理由で返る。
- `/auth` の口の拒否: 400「先に Application ID・Bot トークン・サーバー ID を保存してください」、
  502「Discord command registration failed (<番号>)」。通信の失敗と時間切れは、上の 503 になる。
- ケース: 1 秒以内に終わる → `registered:["register"]`。遅い → `pending` の後に push。Discord が 401 → `put` が `refused` で失敗する。
- 切り替え: Bot の設定の画面はチェーンを使い、チェーンの無い版のサーバーでは `/auth` の口を使う。`/auth` の口は終わるまで答えず、
  最長 10 秒ほど待つ。

## workload_authority

拠点どうしが使う資格と許可。決まりと画面は [workload-authority.md](../feature/workload-authority.md)。
実装: `native/src/app/workload.cpp`

どの操作も認可は管理者、proof は不要、使う相手は `browser`。監査に要求の中身を残さない。DB の失敗は、同じ名前の登録や、知らない相手への許可も含めて 503「Workload management unavailable」になる。
名前 (`id`) は `拠点/サービス` の形 (小文字の英数字、`.`、`_`、`-`)、128 文字まで。

### workload-authority.register

- 拠点を登録し、資格を発行する。口は `workload_authority.register`。要求: `id`、`publicKeyPem:文字列` (Ed25519 の公開鍵、4096 文字まで) だけ。
- 応答: `id`、`key_id`、`client_id`、`client_secret` (この応答でだけ返る)。
- 拒否: 400「Invalid workload registration」、400「An Ed25519 SPKI public key is required」。
- ケース: 失効させた `id` をもう一度登録する → 503。名前は使い回せない。

### workload-authority.grant

- 拠点に、相手と操作を一つ許す。口は `workload_authority.grant`。応答: `id:UUID`。拒否: 400「Invalid workload grant」。
- 要求: `subject`、`audience` (名前)、`action`、`resource` (必須)、`keys` (`vault` で必須、ほかでは不可。1〜500 件)。
  `action` と `resource` の組は [workload-authority.md](../feature/workload-authority.md) の一覧のものだけ。

### workload-authority.revoke-principal

- 拠点を失効させる。口は `workload_authority.revoke_principal`。要求: `id` (名前) だけ。
- 失効の 4 つに共通: 応答は `revoked:true` で、**無い番号でも同じ**。もう失効していれば、前の日時を残す。発行済みの token もすぐ使えなくなる。
  拒否は 400「Invalid revocation request」。

### workload-authority.revoke-key

- 公開鍵を失効させる。口は `workload_authority.revoke_key`。要求: `id:UUID` だけ。鍵を足す操作は無い。

### workload-authority.revoke-grant

- 許可を失効させる。口は `workload_authority.revoke_grant`。要求: `id:UUID` だけ。同じ内容の許可は、失効の後に作り直せる。

### workload-authority.revoke-token

- 発行した token を失効させる。口は `workload_authority.revoke_token`。要求: `id:UUID` だけ。

## glab_membership

GLab の在籍 (在校生と OB) を記録し、GitHub の組織のチームへ反映する。決まりと食い違いの種類は
[glab-membership-github.md](../feature/glab-membership-github.md)。
実装: `native/src/app/glab.cpp`、`outbound.cpp`

| 口 | 認可 | proof | 副作用 | 使う相手 |
|---|---|---|---|---|
| `glab_membership.list` | GLab の `leader` 以上か管理者 | 不要 | なし | `browser` |
| `glab_membership.join`、`graduate`、`restore_student` | 同じ。自分は変えられない | 不要 | 記録と GitHub のチームを変える | `browser` |
| `glab_membership.sync` | 同じ | 不要 | GitHub のチームを変える | `browser` |
| `glab_membership.reconcile` | 同じ | 不要 | なし | `browser` |
| `glab_membership.apply_org_settings` | 管理者 | 不要 | GitHub の組織の設定を変える | `browser` |

共通の拒否: 503「GLab membership is not configured」、403「GLab leader or above is required」、400「userId is required」。
GitHub への 1 回の呼び出しは 10 秒で打ち切り、やり直さない。最初の 1 回は、token を取るためにもう 1 回増える
(期限の 1 分前まで使い回す)。

### glab-membership.list

- 組織の人と在籍の記録を読む。口は `glab_membership.list`。答え方は単発。要求: なし。応答: `organizationId`、`githubConfigured:真偽`、
  `members` に `{ userId, displayName, orgRole, githubLinked, status, joinedAt, alumniAt, githubSyncedAt, githubSyncError }` の配列。
- `status` は `student`、`alumni`、`null` (記録が無い)。ケース: 記録の無い人 → `status` も日時も `null`。

### glab-membership.join

- 入会を記録し、GitHub の在校生チームに入れる。記録の無い人だけ。口は `glab_membership.join`。拒否: 409「Already recorded as a GLab member」。
- この節から [glab-membership.sync](#glab-membershipsync) までの 4 つは、要求が `userId:UUID` だけで、
  [同じ木](#glab-membershipsync)で進み、応答が次の形になる (`status` は `sync` には無い)。

| 応答 | 値 |
|---|---|
| `status` | `student` か `alumni` |
| `github` | `{ kind:"synced", login }`、`{ kind:"skipped", reason }` (`github_not_configured`、`github_unlinked`、`github_user_missing`)、`{ kind:"failed", error }` |

- 記録を変える 3 つに共通の拒否: 403「You cannot change your own GLab status」、404「Not a member of the GLab organization」。
- ケース: 2 人が同時に入会を記録する → 片方だけ通り、もう片方は 409。

### glab-membership.graduate

- 在校生を OB に切り替える。口は `glab_membership.graduate`。拒否: 409「Record the GLab join first」、409「Already an alumnus」。

### glab-membership.restore-student

- 間違えて OB にした人を、在校生に戻す。口は `glab_membership.restore_student`。拒否: 409「Only an alumnus can be restored」。

### glab-membership.sync

今の記録を、GitHub のチームへもう一度反映する。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/glab-membership/sync` のチェーン。`join`、`graduate`、`restore-student` も同じ形の path と同じ木。要求は `userId`。`/auth` の 4 つの操作も残す |
| `waitMs` / `timeoutMs` | 1000 / 120000。DB の 30 秒、GitHub の 4 回で 40 秒、DB の 30 秒を足し、余裕を加えた |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` (外して入れる途中で止めない) |
| 同時に進める数 | 同じ人につき 1 |

```text
glab-membership-sync
├─ record                      区分を決めて記録する (sync では記録を読むだけ)
├─ github     after record     GitHub のチームへ反映する
│  ├─ token                    GitHub App の token を取る (使い回せれば呼ばない)
│  ├─ login   after token      番号から今の login を引く
│  ├─ leave   after login      前のチームから外す
│  └─ enter   after leave      今のチームに入れる
└─ note       after github     反映の結果を記録に残す
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限の時間 |
|---|---|---|---|---|---|---|
| `record` | - | 必須 | `status:文字列` | `transition-invalid`、`not-member` (再試行不可) | 自分 (DB) | 30 秒 |
| `github` | `record` | 任意 | なし。結果は `note` に入る | `child-failed` | 自分 | 40 秒 |
| `token` | - | 必須 | なし (秘密) | `refused`、`unreachable` (再試行可) | GitHub `POST …/access_tokens` | 10 秒 |
| `login` | `token` | 必須 | `login:文字列か null` | 同じ | GitHub `GET /user/{番号}` | 10 秒 |
| `leave` | `login` | 必須 | なし | 同じ。届いたか分からなければ `unknown` | GitHub `DELETE …/memberships/{login}` | 10 秒 |
| `enter` | `leave` | 必須 | なし | 同じ。前のチームから外れたまま残る | GitHub `PUT …/memberships/{login}` | 10 秒 |
| `note` | `github` | 必須 | `github:object` | `database-failed` (再試行可) | 自分 (DB) | 30 秒 |

- 深さは 3、単位は最大 8。連携していない人と設定の無いときは、`github` の下を作らない。先に外すのは、OB に書き込みの権限が残る時間を作らないため。
- **GitHub の失敗では、記録を戻さず、根も失敗にしない。** `github.kind` と `githubSyncError` に理由が残り、`sync` でやり直せる。
- 根の `data` は `/auth` の口の応答と同じ。`userId` の形と権限は受け付ける前に確かめ、400、403 で断る。
- `/auth` の `sync` の拒否: 404「No GLab membership record」。チェーンでは `record` の `not-member` になる。
- 期限を過ぎて途中で止まったら、`githubSyncError` に止まったことを残す。前のチームから外れただけのことがあるので、`sync` でやり直す。

| 入力・状況 | 期待結果 |
|---|---|
| 規定時間内に終わる | `kind:"synced"` と `login` |
| GitHub が遅い | 1 秒で `pending` (`record` の結果が入る)。残りは push |
| `leave` が 500 | `enter` は `skipped`、`kind:"failed"`。区分の記録は変わったまま |

切り替え:

- 組織の画面の GLab の欄はチェーンを使い、チェーンの無い版のサーバーでは `/auth` の口を使う。
- `/auth` の口は、終わるまで答えない。GitHub を待つのは最長 40 秒で、その間、同じ接続のほかの操作と ping も止まる。

### glab-membership.reconcile

GitHub の 2 つのチームと記録を比べ、食い違いを読む。何も直さない。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/glab-membership/reconcile` のチェーン。`/auth` の `glab_membership.reconcile` も残す。要求の項目は無い |
| `waitMs` / `timeoutMs` | 1000 / 600000。DB の 30 秒、token の 10 秒、並列の中で一番長い `login-batch` の 500 秒を足し、余裕を加えた |
| `retainMs` / `durable` / `cancel` | 3600000 / `false` (副作用が無い) / `cooperative` |
| 同時に進める数 | 全体で 1 |

```text
glab-membership-reconcile
├─ records                          記録と GitHub の番号を読む
├─ github         after records     GitHub から読む
│  ├─ token                         GitHub App の token を取る
│  └─ read        after token
│     ├─ logins                     番号を今の login に替える
│     │  └─ login-batch × 記録 50 件ごと (上限 8、並列)
│     ├─ student-team               在校生チームの人と招待中の人
│     └─ alumni-team                OB チームの人と招待中の人
└─ compare        after github      食い違いを出す
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限の時間 |
|---|---|---|---|---|---|---|
| `records` | - | 必須 | `members:整数` | `database-failed` (再試行可) | 自分 (DB) | 30 秒 |
| `github`、`read`、`logins` | `github` は `records`、`read` は `token` | 必須 | なし。子にある | `child-failed`、`unit-limit` | 自分 | 子による |
| `token` | - | 必須 | なし (秘密) | `refused`、`unreachable` (再試行可) | GitHub | 10 秒 |
| `login-batch`。`key` は何番目か | - | 必須 | `resolved:整数` | 同じ | GitHub `GET /user/{番号}` を最大 50 回 | 500 秒 |
| `student-team`、`alumni-team` | - | 必須 | `members:整数` | 同じ | GitHub の一覧を最大 20 ページと招待 1 回 | 210 秒 |
| `compare` | `github` | 必須 | なし。根の `data` に入る | なし | 自分 | 1 秒 |

- 深さは 5、単位は最大 17。記録が 400 件を超えたら `logins` を `unit-limit` で失敗にする。
- 応答: `discrepancies` に `{ kind, userId, displayName, githubLogin }` の配列。無い値は `null`。
- 拒否: 503「GitHub is not configured」。GitHub の失敗は段の理由で返る (`/auth` の口では 503 の文)。一つでも失敗すれば、結果は返らない。
- ケース: 1 秒以内に終わる → `succeeded` と `discrepancies`。30 人で GitHub が遅い → 1 秒で `pending`、残りは push。
  GitHub が一人について 403 → その `login-batch` が失敗し、根も失敗。ほかの結果は `trace` に残る。

切り替え:

- `/auth` の口は、GitHub を 1 件ずつ順に呼び、終わるまで答えない。回数は、GitHub の番号のある記録の数 N に、token の 1 回、
  2 チームの一覧の 2〜40 回、招待の 2 回を足したもの。上限は (N + 43) × 10 秒で、100 人なら 1430 秒。N の上限は無い。
- その間 ping を送れないので、画面が何も送らなければ、最後の受信から 120 秒で接続が切れ、結果は届かない。
- チェーンでは、長くかかっても結果が届き、ほかの操作を止めない。相手は `sync` と同じ。

### glab-membership.apply-org-settings

GitHub の組織の設定を、private のリポジトリだけを作れる決まった形にする。同じ値で上書きするので、何度送ってもよい。

- 口は `POST /api/glab-membership/apply-org-settings` のチェーン。`/auth` の `glab_membership.apply_org_settings` も残す。要求の項目は無い。`waitMs` は 1000、
  `timeoutMs` は 30000 (GitHub の 2 回で 20 秒に、余裕を加えた)、`retainMs` は 600000、`durable` は `true`、`cancel` は `none`、
  同時に進める数は全体で 1。
- 木: 根の下に `token` (10 秒)、`patch` (`after` は `token`、GitHub `PATCH /orgs/{組織}`、10 秒) の 2 つ。どちらも必須で、
  失敗は `refused` か `unreachable`。深さは 2、単位は最大 3。
- 応答: `ok:true`。拒否: 403「System admin required」、503「GitHub is not configured」。`/auth` の口では、GitHub の失敗も 503
  「GitHub org settings failed (<番号>)」になる。
- ケース: 1 秒以内 → `ok:true`。遅い → `pending` の後に push。App に権限が無い → `patch` が失敗し、設定は変わらない。
- 切り替え: `/auth` の口は終わるまで答えず、最長 20 秒待つ。画面は `sync` と同じ。
