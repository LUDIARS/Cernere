---
title: 外のサービスとの連携の API
type: interface
service: cernere
domain: vob-registration
status: implemented
---

# 外のサービスとの連携の API

Discord と GitHub が呼ぶ口と、V.O.B の名簿を渡す口を定める。設定、考え方、人が行う準備は、
[V.O.B の Discord からの登録](../feature/vob-discord-registration.md)と
[GLab の在籍と GitHub のチーム](../feature/glab-membership-github.md)にある。GitHub の口は `glab-membership` の領域に属する。

## 共通の決まり

実装: `native/src/app/http_routes.cpp`

- 答え方はすべて `単発`、`waitMs` は 1000。どの応答にも `Cache-Control: no-store` が付く。
- 拒否の本文は `{ error }` だけで、`code` は付かない。共通の拒否は [README](README.md#共通の拒否) にある。
- 機能の設定が無い、揃っていない、止めてある配備では 503。設定の確認は署名の確認より先に行う。

Discord と GitHub の口は外の返事を待つが、要求と応答の形を相手が決めているので、`チェーン` にできない。どちらの口も、
終わるまで答えず、応答の途中の様子は返さない。待ちの最長は次のとおり。名前解決の時間は、この上限に入らない。

| 口 | 待つ相手 | 今の最長 | 相手が待つ時間 |
|---|---|---|---|
| `vob.interaction` | Discord のメンバーの照会 1 回 | 2 秒 | 3 秒 |
| `glab.github-webhook` | GitHub のトークンの取得 1 回と、権限の付与 2 回 (順に行う) | 30 秒 (10 秒 × 3) | 10 秒 |

## V.O.B

実装: `native/src/app/vob.cpp`、`native/src/app/vob_settings.cpp`

### vob.interaction

Discord で `/register` (`/登録`) を打った人に、登録リンクを返す。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/discord/vob/interactions` |
| 認証と認可 | Discord の Ed25519 の署名。時刻が今から 300 秒以内であること |
| 副作用 | あり。同じ人の前のリンクを無効にし、30 分のリンクを作る。管理者のチャンネルへ、待たずに知らせる |
| 使う相手 | `discord` |

ヘッダー `X-Signature-Ed25519` と `X-Signature-Timestamp` が要る。本文は Discord の interaction で、16384 バイトまで。
使う項目は `type`、`data.name`、`guild_id`、`member.user.id`、`member.user.username`。

成功は 200 で、Discord の決めた形で返す。

| 受け取ったもの | 応答 |
|---|---|
| `type` が 1 (疎通の確認) | `{ type: 1 }` |
| `type` が 2 で、名前が `register` か `登録` | `{ type: 4, data: { content, flags: 64, allowed_mentions: { parse: [] } } }` |
| それ以外 | 同じ形で、対応していないと伝える文 |

`content` は、打った人にだけ見える文になる。登録リンクのほか、次の場合も 200 で理由を文にして返す。別のサーバーや DM から打った、
もうアカウントとつながっている、サーバーに居ない、Discord かデータベースに確かめられない。最後の場合は、時間を置いて打ち直してもらう。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `invalid request signature` | 署名が合わない、時刻が離れている | Discord の公開鍵の設定を確かめる |
| 400 | `Request body too large` | 本文が 16384 バイトを超えた | 不要 |

| 入力・状況 | 期待結果 |
|---|---|
| 署名の合う疎通の確認 | 200 `{ type: 1 }` |
| 同じ人が 2 回打つ | 2 つ目のリンクだけが使える |
| Discord のメンバーの照会が 2 秒で終わらない | 200 で、今は発行できないと伝える文。前のリンクは残る |

### vob.shared-members

V.O.B の組織の人を、決めた項目だけ渡す。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/vob/shared-members` |
| 認証と認可 | `vob-roster:read` を宣言した project のトークン、または管理者の Bearer |
| 副作用 | なし |
| 使う相手 | GLab。公開リポに呼ぶ所は無い |

要求の項目は無い。成功は `{ members: [{ userId, displayName, affiliation, discordUsername }] }`。`affiliation` は常に `V.O.B`、
`discordUsername` は null のことがある。全員を一度に返し、頁には分けない。並びは決めていない。

| 入力・状況 | 期待結果 |
|---|---|
| 範囲を宣言していない project のトークン | 403 |
| V.O.B の設定が止めてある | 503 |

## GLab

実装: `native/src/app/glab.cpp`

### glab.github-webhook

GLab の GitHub の組織でリポジトリが作られたら、チームに権限を付ける。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/glab/github/webhook` |
| 認証と認可 | `X-Hub-Signature-256` の署名 |
| 副作用 | あり。在校生が作ったリポジトリに、在校生のチームへ書き込み、OB のチームへ読み取りの権限を付け、記録を残す |
| 使う相手 | `github` |

ヘッダー `X-Hub-Signature-256` と `X-GitHub-Event` が要る。本文は GitHub の webhook の JSON。使う項目は `action`、
`repository.full_name`、`repository.owner.login`、`sender.id`。

成功は 200 で、次のどれか。

| 応答 | 条件 |
|---|---|
| `{ handled: true, granted: 2 }` | 在校生が作った。二つのチームに権限を付けた |
| `{ handled: true, granted: 0 }` | OB か、記録に無い人が作った。記録だけ残す |
| `{ handled: false, reason }` | 何もしない。`reason` は `ping`、`ignored_event`、`ignored_action`、`other_owner` |

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `invalid webhook signature` | 署名が合わない | 署名の鍵の設定を確かめる |
| 500 | 本番では決まった一文 | GitHub が断った、届かない | GitHub の画面から送り直す |

500 のときは、片方のチームにだけ権限が付いていることがあり、記録は残らない。権限の付与は何度行っても同じ結果になるので、
送り直してよい。成功した知らせを送り直しても、記録は増えない。

| 入力・状況 | 期待結果 |
|---|---|
| `repository` 以外の出来事 | 200 `{ handled: false, reason: "ignored_event" }` |
| ほかの組織のリポジトリ | 200 `{ handled: false, reason: "other_owner" }` |
| 二つ目のチームへの付与で GitHub が断る | 500。一つ目のチームの権限は残る |
