# Discord Bot (`discord-bot`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

Discord から、1 回だけ使える登録リンクを返す Bot です。

開く所: `#discord-bot`。Cernere 自身の画面でだけ開ける

必須パーツ:

- `discord-state`: Bot が動くかを確かめます。
- `discord-settings`: どのサーバーの人を、どの組織に入れるかを決めます。
- `discord-commands`: Discord で命令を使えるようにします。

## 読む

### `discord.get`

Discord Bot の設定。トークンは返さない。段は `read`。使うパーツ: `discord-commands`、`discord-settings`、`discord-state`

今の口: `WS /auth discord_bot.get`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `adminChannelId` | 文字 (空あり) | 必ず |
| `applicationId` | 文字 (空あり) | 必ず |
| `approvalWindowDays` | 整数 | 必ず |
| `botTokenUnreadable` | 真偽 | 必ず |
| `enabled` | 真偽 | 必ず |
| `guildId` | 文字 (空あり) | 必ず |
| `hasBotToken` | 真偽 | 必ず |
| `interactionsEndpointUrl` | 文字 | 必ず |
| `organizationId` | 文字 (空あり) | 必ず |
| `publicKeyHex` | 文字 (空あり) | 必ず |
| `ready` | 真偽 | 必ず |
| `updatedAt` | ISO 8601 の時刻 (空あり) | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `Discord Bot の設定を読み書きできませんでした。`: Discord Bot の設定を読み書きできませんでした。

### `organizations.list`

自分が入っている組織と、自分の役割。段は `read`。使うパーツ: `discord-settings`

今の口: `WS /auth organization.list`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `[].id` | 文字 | 必ず |
| `[].name` | 文字 | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。

## 行う

### `discord.update`

Discord Bot の設定を、渡した物で置き換える。トークンだけは、渡さなければ残る。段は `human`。行う前に確かめる。使うパーツ: `discord-settings`

今の口: `WS /auth discord_bot.update`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `enabled` | 真偽 | 必須 | 入力欄「Bot を使えるようにする」 |
| `applicationId` | 文字 (空あり)、128 文字まで | 必須 | 入力欄「Application ID」 |
| `guildId` | 文字 (空あり)、128 文字まで | 必須 | 入力欄「Discord のサーバー ID」 |
| `organizationId` | 文字 (空あり)、128 文字まで | 必須 | 入力欄「登録した人を入れる組織」 |
| `adminChannelId` | 文字 (空あり)、128 文字まで | 必須 | 入力欄「管理者だけが見るチャンネル ID」 |
| `approvalWindowDays` | 整数 | 必須 | 入力欄「サーバーに入ってから何日たたない人に、許可を求めるか」 |
| `publicKeyHex` | 文字 (空あり)、128 文字まで | 必須 | `{$reads.bot.publicKeyHex}` |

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
- `Discord Bot の設定を読み書きできませんでした。`: Discord Bot の設定を読み書きできませんでした。
- `Application ID の形式が正しくありません`: Application ID の形が違います。数字だけで入れてください。
- `Public Key の形式が正しくありません`: 登録してある公開の鍵の形が違います。今の画面で入れ直してください。
- `サーバー ID の形式が正しくありません`: サーバー ID の形が違います。数字だけで入れてください。
- `組織 ID の形式が正しくありません`: 組織が正しく選ばれていません。
- `管理者チャンネル ID の形式が正しくありません`: 管理者のチャンネルの ID の形が違います。数字だけで入れてください。
- `Too big: expected number to be <=90`: 日数は 90 までにしてください。
- `Too small: expected number to be >=0`: 日数は 0 以上にしてください。
- `有効にするには Application ID・Public Key・Bot トークン・サーバー ID・組織 ID が必要です`: 使えるようにするには、Application ID、公開の鍵、Bot のトークン、サーバー ID、組織 ID が全部要ります。

行う前に、この端末のパスキーで確かめる (`discord_bot.update` の証明)。 本物の口は `botToken` も受ける。宣言には、トークンを入れる欄を作らない。

### `discord.register-commands`

Discord のサーバーに、登録リンクを返すコマンドを入れる。段は `human`。行う前に確かめる。使うパーツ: `discord-commands`

今の口: `WS /auth discord_bot.register_commands`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `registered` | 文字の並び | 必ず |

断り:

- `This account is waiting for approval. Request access from Cernere.`: 管理者の許可を待っています。「利用の許可」で申請してください。
- `Rate limit exceeded. Please try again later.`: 短い間に続けて行ったので、止めています。少し待ってください。
- `Command failed`: 処理できませんでした。少し待ってから、もう一度試してください。
- `System admin required`: 管理者だけが使えます。
- `Discord Bot の設定を読み書きできませんでした。`: Discord Bot の設定を読み書きできませんでした。
- `先に Application ID・Bot トークン・サーバー ID を保存してください`: 先に、Application ID、Bot のトークン、サーバー ID を保存してください。

Discord が断ると、`Discord command registration failed (<番号>)` と返る。

## 移る先

`#hub-admin`、`/admin/discord-bot`
