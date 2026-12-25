---
title: チェーンの運び
type: feature
service: cernere
domain: process-chain
status: implemented
---

# チェーンの運び

時間のかかる操作を [ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md)
として進め、途中の様子と結果を返すための、Cernere の共通の部品を定める。運ぶ形は AIFormat の
[protocol/chain-carriage.md](https://github.com/LUDIARS/AIFormat/blob/main/protocol/chain-carriage.md) に従い、
台帳 (受付、規定時間、続きの知らせ、期限、保持) は Portus の `ChainHost` を使う。
どの操作がどんな段を持つかは、[API の定義](../interface/README.md)に書く。

## 段

実装: `native/src/core/steps.hpp`

仕事の側は `Steps` だけを受け取り、段を足し、始め、終わりか失敗を知らせる。チェーンの形も、運び方も知らない。

- 段を始める (`begin`) のは、外に触れる前とする。取り消し、期限、証明の失効の後は始まらず、`StepStopped` が出る。
- 失敗の理由は、小文字とハイフンの短い名前にする。例外の文、渡された値、接続先を入れない。
- 何も知らせない `silent_steps()` を渡せば、これまでどおり最後の結果だけを返す。段の無い口はこれを使う。
- 順に一つずつ進む仕事は `StepSequence` で書く。段は最初に全部足すので、始まらなかった段も `skipped` として残る。
- 後始末のある仕事は、後始末が済んでから親の段を終える。残ったものは、後始末を受け持つ段の `effect` に書く。

## 受付

実装: `native/src/app/chain_desk.hpp`

`Desk` は、台帳 1 つに、排他、時計、届け先を付けたもの。認証、権限、項目の検査は、受け付ける前に呼ぶ側が済ませる。

| 起きること | 根の状態 |
|---|---|
| 仕事が結果を返した | `succeeded`。結果は `data` |
| 段が失敗した | `failed`、理由は `child-failed`。中身は失敗した段が持つ |
| 段の外で失敗した | `failed`、理由は操作が決めた名前。分からなければ `internal` |
| 期限を過ぎた | `timed_out`。仕事には止める合図を送り、後始末が済むまで待つ |
| 取り消された | 動いている段が止まってから `cancelled` |

## 子プロセス

実装: `native/src/app/chain_lines.hpp`

`--json` だけを付けて起動したコマンドは、標準入力の最初の一行で項目と `ctx` を受け、標準出力に封筒を一行ずつ書く。

- 標準出力には、この形の行だけを書く。人が読む文は標準エラーと記録のファイルに出す。
- 一行目が読めない、項目が足りない、知らない項目があるときは、`error` の行を一つ書いて 1 で終わる。何も始めない。
- 取り消しの行のほかは読み飛ばす。標準入力が閉じても、仕事は続ける。
- 終了コードは、根が `succeeded` なら 0、ほかは 1。呼ぶ側は、終了コードではなく封筒から結果を決める。
- 子プロセスのチェーンは `durable` にしない。終端の封筒の前にプロセスが終わったら、呼ぶ側が `interrupted` とする。

## 受け入れケース

| 入力・状況 | 期待結果 |
|---|---|
| 規定時間の中で終わる | `response` の一行だけ。`chainState` は `succeeded` |
| 規定時間を超える | `response` が `pending`。続きが `push` で届く |
| 途中の段が失敗する | その段に理由が残り、後ろの段は `skipped`。終了コードは 1 |
| 取り消しの行が届く | 動いている仕事が片付けてから `cancelled` |
| 一行目が JSON でない | `error` の `CHAIN_INVALID_ARGUMENT`。仕事は始まらない |
