---
title: サービス間の接続の API
type: interface
service: cernere
domain: service-link
status: implemented
---

# サービス間の接続の API

サービスどうしが直につながるときに、相手がだれかを確かめるための口を定める。Cernere は、サービスの公開鍵と、つないでよい組の
登録を持ち、各サービスへ、相手の一覧と、ほかのサービスを呼ぶための短い資格を渡す。サービスが自分の資格で呼ぶ Cernere の操作も、
同じ接続で受ける。

運び方は AIFormat の [サービス間 transport](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-transport.md)
(共通の実装は LUDIARS/Celeritas) に従う。受ける側の確かめ方は、Portus の `ServiceTrust` と `ServiceSession` に実装がある。

実装: `native/src/wire/service_link.cpp`、`native/src/wire/service_book.cpp`、`native/src/wire/service_commands.cpp`、
`native/src/app/service_keys.cpp`

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [service-link.session.open](#service-linksessionopen) | `0x0501` | 単発 | 5000 / - | あり | 鍵を登録したサービス |
| [service-link.credential.issue](#service-linkcredentialissue) | `0x0502` | 単発 | 1000 / - | なし | 同上 |
| [service-link.register.wait](#service-linkregisterwait) | `0x0503` | 単発 | 11000 / - | なし | 同上 |
| [service-link.command](#service-linkcommand) | `0x0504` | 単発 | 30000 / - | 操作による | 同上 |
| [service-link.key.register](#service-linkkeyregister) | `/auth` の `service_link.register_key` | 単発 | 1000 / - | あり | `browser` |
| [service-link.key.revoke](#service-linkkeyrevoke) | `/auth` の `service_link.revoke_key` | 単発 | 1000 / - | あり | `browser` |
| [service-link.pair.allow](#service-linkpairallow) | `/auth` の `service_link.allow` | 単発 | 1000 / - | あり | `browser` |
| [service-link.list](#service-linklist) | `/auth` の `service_link.list` | 単発 | 1000 / - | なし | `browser` |

契約の番号 `0x05` と、操作と error の番号は、AIFormat の台帳へ登録するまでの仮の割り当てである。

## 待受

`CERNERE_SERVICE_LINK_KEY` を設定したときだけ開く。設定しなければ、ほかの口の動きは何も変わらない。

| 経路 | 開く条件 | 名前 |
|---|---|---|
| 同じ PC (共有メモリ) | 鍵を設定したとき | `cernere` |
| 別の PC (wss) | さらに `CERNERE_SERVICE_LINK_PORT` を設定したとき | 設定した port。`LISTEN_HOST` の先頭のアドレスで受ける |

- 接続は TLS 1.3 の相互認証で確かめる。示した鍵が登録に無い相手とは、つながらない。TLS を終端する中継を通さない。
- 起動の記録に、Cernere 自身の鍵の指紋を出す。各サービスは、この指紋を設定で受け取る。
- 鍵が読めない、PASETO の署名鍵が無い、port がほかの待受と重なるときは、起動しない。

## 鍵と名前

| 言葉 | 意味 |
|---|---|
| サービスの名前 | 登録の `storage_slug`。接続で名乗る名前、資格の `sub` と `aud`、一覧の `service` は、どれもこれを使う。Cernere は `cernere` |
| 指紋 | 公開鍵 (SubjectPublicKeyInfo の DER) の SHA-256。小文字の hex 64 桁 |
| 世代 | 登録の client secret を入れ替えるたびに上がる番号。上がると、前の世代の資格とセッションは使えない |

- 鍵は Ed25519 で、サービスごとに分ける。秘密鍵は動かす PC で作って、その PC の保管場所に置き、Cernere には公開鍵だけを登録する。
- 証明書は配らない。サービスが、起動のたびに秘密鍵から自分で作る。
- 同じサービスを二つの場所で動かすときは、別の登録にする。

## サービスから見た流れ

1. 自分の鍵で Cernere につなぎ、`service-link.session.open` でセッションを開く。一覧と、Cernere を呼ぶ資格を受け取る。
2. `service-link.register.wait` を出し続ける。一覧が変わると答えが来るので、差し替えて、張ってある接続を見直す。
3. ほかのサービスを呼ぶ前に、`service-link.credential.issue` で、その相手宛ての資格を受け取る。期限の 1 分前まで使い回す。

次のどれかになったら、セッションが切れたとみなし、1 からやり直す。利用者に結び付くものを持っていれば、そこですべて捨てる。

- 接続が切れた。
- 要求の答えが 15 秒届かない。
- `service-link.register.wait` が error で終わった、または一覧の形が違う。

切れている間も、最後に受け取った一覧と、期限の内の資格で、サービスどうしの呼び出しは続けてよい。資格は 15 分で切れるので、
Cernere が止まり続ければ、長くて 15 分で全部止まる。利用者の証明が付いた要求は、切れている間は断る。

Cernere の側のセッションは、一つのサービスに一つ。もう一度開くと前のものは終わる。次のときにも終わる。

- 答えた後、15 秒たっても次の `service-link.register.wait` が来ない。
- 鍵の失効か期限切れ、client secret の入れ替え、登録の停止。
- Cernere の再起動。

## 受ける側の確かめ方

要求を受けるサービスは、次の二つを、最後に受け取った一覧で確かめる。一覧がまだ無い間は、Cernere のほかを認めない。

**接続の相手 (`peer_check`)**: 相手が示した鍵の指紋を `peers[].keys` から引き、その `service` を相手とする。無ければ断る。
Cernere の指紋だけは設定で持つ。`inbound` と `outbound` がどちらも `false` の相手は認めない。待つ処理をせず、手元の表だけを引く。

**要求の資格 (`serviceAuth`)**: `params` を読む前に、要求ごとに、次を全部確かめる。一つでも違えば、その契約の認証の error で断る。
どれが違ったかは返さない。前の要求の結果を使い回さない。

1. 接続の相手が一覧にあり、`inbound` が `true` で、接続の鍵が今も `keys` に入っている。
2. 資格の署名が、`signingKeys` のどれかで確かめられる。
3. `kind` が `service`、`exp` が先、`iat` が 10 秒より先でない。
4. `aud` が自分の名前。
5. `sub` が接続の相手。
6. `cnf.spki` が接続の鍵の指紋。
7. `gen` が、一覧の `generation` と同じ。

**操作の許可**: 上を通った後で、相手のサービスに許す操作を、受ける側の表で決める。`peers[].scopes` は、Cernere に登録した
相手の権限 (`資源:動作`) で、足りなければ、その契約の権限の error で断る。資格の中の `scope` ではなく、一覧の方を見る。

Portus と Celeritas を使う C++ のサービスは、次のように組み立てる。`ServiceTrust` は `Node` より先に宣言する。

```cpp
portus::ServiceTrust trust{"example", {.service = "cernere", .keys = {cernere_fingerprint}}};
options.identity = {.certificate_pem = portus::tls_self_signed(private_key), .private_key_pem = private_key};
options.peer_check = [&](const celeritas::PeerKey& key) { return trust.service_for_key(key.sha256); };
options.verify = [&](const celeritas::Credentials& c) -> std::optional<celeritas::Caller> {
	if (!c.subject_auth.empty() || !trust.accepts({c.service_auth, c.connected_service, c.connected_key})) return std::nullopt;
	return celeritas::Caller{.service = c.connected_service};
};
```

`portus::ServiceSession` に、`node->peer({.service = "cernere", …}).call(…)` を呼ぶ関数を渡すと、開く、待つ、取り直すを続ける。
`changed` では `node->recheck_peers()` を呼ぶ。止めるときは、`Node::stop` の後に `ServiceSession::stop` を呼ぶ。

## 共通の形

`params` と応答は CBOR の map で、`contractVersion` は 1。要求に知らない key があれば `SESSION_INVALID_ARGUMENT` で断る。
応答には後から key を足すことがあるので、受け手は知らない key を読み飛ばす。

### 資格

| 項目 | 型 | 内容 |
|---|---|---|
| `token` | 文字列 | 相手を呼ぶときの `serviceAuth`。PASETO v4.public |
| `expiresInMs` | 整数 | 期限までの残り。900000 (15 分)。頼んだ時刻から数える |

`token` の中身は、`kind` (`service`)、`sub` (呼ぶ側)、`aud` (呼ばれる側)、`scope`、`cnf.spki` (セッションを開いた鍵の指紋)、
`gen` (世代)、`iat`、`exp`、`jti`。`cnf` と `gen` があるのは、この口で出した資格だけである。

### 一覧

| 項目 | 型 | 内容 |
|---|---|---|
| `revision` | 文字列 | 一覧の版。中身が同じなら同じ値 |
| `signingKeys` | 配列 | 資格の署名を確かめる公開鍵。`kid` と `publicKey` (標準 base64 の 32 バイト) |
| `peers` | 配列 | つなぐ組のある相手。使える鍵の無い相手は入らない |

| `peers` の項目 | 型 | 内容 |
|---|---|---|
| `service` | 文字列 | 相手の名前 |
| `keys` | 文字列の配列 | 使える鍵の指紋。入れ替えの間だけ 2 つになる |
| `generation` | 整数 | 相手の世代 |
| `inbound` | 真偽 | 相手がこのサービスを呼んでよい |
| `outbound` | 真偽 | このサービスが相手を呼んでよい |
| `scopes` | 文字列の配列 | 相手の登録の `service_scopes` |

### error

| 番号 | `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| `0x0501` | `SESSION_VERSION_UNSUPPORTED` | 0 | `contractVersion` が違う | 部品を上げる |
| `0x0502` | `SESSION_UNAUTHENTICATED` | 0 | 資格が違う、期限切れ、世代が古い、または利用者の証明が付いている | セッションを開き直す。続くなら登録を確かめる |
| `0x0503` | `SESSION_INVALID_ARGUMENT` | 0 | 項目が足りない、型が違う、知らない項目がある | 要求を直す |
| `0x0504` | `SESSION_FORBIDDEN` | 0 | 呼んでよい相手でない、または `key` が登録に無い | 管理者が組か鍵を登録する |
| `0x0505` | `SESSION_CLOSED` | 0 | そのセッションは終わっている | 開き直す |
| `0x0506` | `SESSION_BUSY` | 1 | 接続ごとの要求の上限 | 時間を置く |
| `0x0507` | `SESSION_UNAVAILABLE` | 1 | 登録を 5 秒より長く読めていない | 時間を置いて開き直す |

| `0x0508` | `SESSION_COMMAND_FAILED` | 操作による | `service-link.command` で動かした操作が失敗した | 診断の `code` で分ける |

内部の失敗でも `SESSION_UNAVAILABLE` を返し、そのときの `retryable` は 0 とする。

## セッション

### service-link.session.open

| 項目 | 内容 |
|---|---|
| 口 | `0x0501` |
| 認証と認可 | `serviceAuth` は `<client id>:<client secret>`。接続の相手と同じサービスの、有効な登録の資格であること |
| 副作用 | あり。前のセッションを終える。認証の記録を残す |
| 回数の上限 | 間違えた資格は、一つのサービスで 60 秒に 10 回まで。超えると、枠が明けるまで正しい資格でも `SESSION_UNAUTHENTICATED` |

要求は `key` (文字列、必須) だけ。この接続で示している鍵の指紋で、渡す資格をこの鍵に結び付ける。

| 応答 | 型 | 内容 |
|---|---|---|
| `session` | 文字列 | セッションの番号 |
| `token`、`expiresInMs` | [資格](#資格) | Cernere を呼ぶ資格。以後の要求の `serviceAuth` に使う |
| `register` | [一覧](#一覧) | 今の一覧 |

答えを受け取れなければ、もう一度開いてよい。

| 入力 | 期待結果 |
|---|---|
| 登録した鍵と、同じサービスの正しい資格 | 一覧と資格が返る |
| 登録した鍵と、ほかのサービスの正しい資格 | `SESSION_UNAUTHENTICATED` |
| 登録していない鍵 | 接続が成り立たず、要求は届かない |

### service-link.credential.issue

| 項目 | 内容 |
|---|---|
| 口 | `0x0502` |
| 認証と認可 | `serviceAuth` は Cernere 宛ての資格。`audience` を呼んでよい組が登録されていること。`cernere` はだれでもよい |
| 副作用 | なし |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `session` | 文字列 | 必須 | 今のセッションの番号 |
| `audience` | 文字列 | 必須 | 呼ぶ相手の名前。`cernere` なら、自分のセッションの資格を取り直す |

応答は[資格](#資格)。

| 入力 | 期待結果 |
|---|---|
| 組を登録した相手 | その相手宛ての資格 |
| 組の無い相手、登録に無い名前 | どちらも `SESSION_FORBIDDEN` |
| 逆向きだけを登録した相手 | `SESSION_FORBIDDEN` |

### service-link.register.wait

| 項目 | 内容 |
|---|---|
| 口 | `0x0503` |
| 認証と認可 | `serviceAuth` は Cernere 宛ての資格 |
| 副作用 | なし。セッションが続く |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `session` | 文字列 | 必須 | 今のセッションの番号 |
| `revision` | 文字列 | 必須 | 最後に受け取った一覧の版 |

一覧の版が違えば、すぐに `register` ([一覧](#一覧)) を返す。同じなら、変わるまで待ち、10 秒変わらなければ空の map を返す。
受け取ったら、すぐ次を出す。同じセッションで二つ出すと、前のものには空の map を返す。

登録の変化は、Cernere が 1 秒ごとに読む。変えてから各サービスに届くまでは、ふつう 1 秒ほどになる。

| 入力 | 期待結果 |
|---|---|
| 今の版。待つ間に、相手の鍵が失効する | その鍵の無い一覧 |
| 今の版。何も変わらない | 10 秒ほどで空の map |
| 古い版 | すぐに今の一覧 |
| 登録を読めない間 | `SESSION_UNAVAILABLE`、`retryable` は 1 |

### service-link.command

サービスが自分の資格で呼ぶ操作を動かす。処理は今の口と同じものを使うので、許可も、副作用も、結果も同じになる。

| 項目 | 内容 |
|---|---|
| 口 | `0x0504` |
| 認証と認可 | `serviceAuth` は Cernere 宛ての資格。登録が今も有効で、世代が同じことを、要求ごとに DB で確かめる。その後の許可は、各操作の定義に従う |
| 副作用 | 各操作の定義に従う |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `module`、`action` | 文字列 | 必須 | 下の表の名前。256 文字まで |
| `payload` | 文字列 | 任意 | 操作の入力を書いた JSON。省くと `{}` |

| `module` | `action` | 定義 |
|---|---|---|
| `managed_project`、`profile`、`managed_relay`、`enterprise`、`voluptas_survey` など | `/ws/project` の `action` | [ws-project.md](ws-project.md)。`payload` も同じ |
| `service` | `POST /api/auth/service/<action>` の最後の部分 | [service-authority.md](service-authority.md)。`payload` は HTTP の本文 |
| `identity` | `roster`、`passkey-export`、`face-consents`、`face-revocations`、`face-consent/policy` | [identity-data.md](identity-data.md)。`payload` は query の項目で、値はすべて文字列 |
| `identity` | `face-consent/revoke` | 同上。`payload` は HTTP の本文 |

応答は `result` だけで、操作の答えを書いた JSON の文字列。`payload` と `result` を文字列で運ぶのは、利用者のデータに小数があり、
CBOR の規則では表せないからである。答えが 1000000 bytes を超えたら断る。

失敗は `SESSION_COMMAND_FAILED` で、診断に `code` を持つ map が一つ入る。値は `/ws/project` の
[`error.code`](ws-protocol.md) と同じ。`retryable` も同じ意味で、副作用が起きていないことを保証しない。

| 診断の `code` | 条件 | 復旧 |
|---|---|---|
| `unknown_command`、`not_found` | 知らない操作。対象が無いときの `not_found` もある | 名前を直す |
| `invalid_request` | `payload` が JSON でない、または入力の形が違う | 要求を直す |
| `unauthenticated` | 登録が止められた、世代が変わった、または渡した利用者のセッションが無効 | セッションを開き直す。続くなら利用者に入り直してもらう |
| `forbidden` | 登録の宣言に、その操作の許可が無い | 管理者が宣言を足す |
| `too_large` | 答えが大きすぎる。書き込みなら、済んでいる | 範囲を絞る |
| `unavailable` | DB か Redis の障害 | 時間を置く。書き込みは、結果を読み直してから決める |

- 同時に動かすのは 6 つまでで、残りは順に待つ。先に頼んだものが先に終わるとは限らないので、順が要るときは答えを待ってから次を出す。
- 接続が切れても、受けた操作は止めない。
- 利用者が自分で呼ぶ口 (`face-consent/status` など) は、ここからは呼べない。

| 入力 | 期待結果 |
|---|---|
| `/ws/project` で通る要求 | 同じ値の `result` |
| `/ws/project` で断られる要求 | 同じ `code` と `retryable` と文言 |
| scope の無いサービスの `identity` / `roster` | `forbidden` |
| ほかのサービス宛ての資格 | `SESSION_UNAUTHENTICATED`。操作は動かない |

## 登録と失効

`/auth` の WebSocket ([ws-user.md](ws-user.md)) の操作で、管理者だけが使える。`service-link.list` のほかは、
[本人の操作の確認](passkey.md#本人の操作の確認)が要る。共通の拒否は `403 System admin required`、知らない項目があれば `400 Unknown field`。
変更は、Cernere が次に登録を読んだとき (1 秒以内) から効く。

### service-link.key.register

| 項目 | 内容 |
|---|---|
| 口 | `service_link.register_key` |
| 認証と認可 | 管理者と、操作の確認。対象は `projectKey` |
| 副作用 | あり。公開鍵を登録する。すぐに使える |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `projectKey` | 文字列 | 必須 | 有効な登録の `key` |
| `publicKeyPem` | 文字列 | 必須 | Ed25519 の公開鍵 (`BEGIN PUBLIC KEY`)。4096 文字まで。秘密鍵は受けない |

応答は `id`、`fingerprint`、`expiresAt` (400 日後)。登録する前に、作った PC の側で出した指紋と見比べる。

| status | 条件 | 復旧 |
|---|---|---|
| 400 | 公開鍵として読めない | 公開鍵だけを渡す |
| 404 | 登録が無い、止められている | `key` を確かめる |
| 409 | 同じ鍵がある (失効したものも含む)、使える鍵が 2 つある | 新しい鍵を作る。古い鍵を失効させる |

鍵の入れ替えは、新しい鍵を登録し、サービスを新しい鍵で起動し直し、古い鍵を失効させる順で行う。漏れたときは、先に失効させる。

### service-link.key.revoke

| 項目 | 内容 |
|---|---|
| 口 | `service_link.revoke_key` |
| 認証と認可 | 管理者と、操作の確認。対象は `id` |
| 副作用 | あり。元に戻せない。張ってある接続も、相手ごとに一覧が届いた所で切れる |

要求は `id` (登録で返した番号、必須) だけ。応答は `revoked: true`。二度目も同じ答えになる。無ければ 404。

### service-link.pair.allow

| 項目 | 内容 |
|---|---|
| 口 | `service_link.allow` |
| 認証と認可 | 管理者と、操作の確認。対象は `<from>:<to>` |
| 副作用 | あり。つないでよい組 (`relay_pairs`) を変える |

要求は `from`、`to` (登録の `key`、必須) と `allowed` (真偽、必須)。`from` が `to` を呼んでよいかだけを決め、逆向きは変えない。
応答は `allowed`。登録が無ければ 404、`from` と `to` が同じなら 400。

組は [サービス間の直接の接続](peer-relay.md)と共用する。前からある双方向の組は、変えるときに向きごとの二つに分ける。

### service-link.list

| 項目 | 内容 |
|---|---|
| 口 | `service_link.list` |
| 認証と認可 | 管理者 |
| 副作用 | なし |

応答は `keys` (`id`、`projectKey`、`fingerprint`、`createdAt`、`expiresAt`、`revokedAt`、`usable`) と、
`pairs` (`from`、`to`、`bidirectional`)。失効した鍵も載る。
