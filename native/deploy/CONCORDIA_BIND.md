# Concordia 初回 org 設定用の本人認可

[Ex #9 の正式仕様](https://github.com/LUDIARS/Excubitor/blob/7cab6069ac91908fb973ce0feaefac540f777e54/spec/feature/service-settings.md#L113)
に従い、初回設定の事前認可と bind を別々に発行する。旧 Node 版には両方の発行口が無い。
Cr ログインと以下の操作は承認済み C++ 環境で行う。Cc 親子の Bearer 接続に Cr は介在しない。

## 有効化前の確認

1. [切替条件](CUTOVER.md) と実行版を確認する。既存の署名鍵・RP ID・パスキーを引き継ぎ、
   新しい鍵の生成や Vault の一括同期は行わない。本人が正規の配備管理経路で Cr の対象拠点と
   現行公開鍵を独立に照合する。サービス応答から自動登録しない。
2. 本人が Ex supervisor の保護された起動設定 EXCUBITOR_CONCORDIA_POLICY_PIN と、
   Cr の保護された起動設定 CERNERE_EX_SETTINGS_PIN に同じ承認済み JSON を固定する。
   site（小文字英数字・ハイフンの 1～96 字）、kid（1～128 バイト）、public_key（Ed25519
   公開鍵32バイトの標準 Base64）の3フィールドだけ。Cr の既存 PASETO 現行鍵との一致が必須。
   Ex の設定を Cc や Cr のプロセスに転送しない。秘密鍵・接続鍵・URL は指定しない。
3. Cr に全体の owner ロールは無い。運用者が CERNERE_EX_SETTINGS_OWNER_ID に本人の既存
   ユーザー UUID、CERNERE_EX_SETTINGS_ORG_ID に本人が直接 owner を務める承認済み組織 UUID
   を固定する。本人は active で直接かつ実効 admin、連携の従アカウントは不可。
   正式な対応が無ければ有効化しない。権限を追加しない。上記 Cr の3変数が全て未設定なら 404。
   一部だけ、鍵不一致、HTTPS の FRONTEND_URL が正規 origin でない、WEBAUTHN_ORIGINS に
   含まれない場合は起動拒否。配備対象のコンテナで先に以下を実行し、DB・Redis の疎通、
   migration の未適用なしを確認する。本人権限の確認は発行時に行う。

   ```sh
   CERNERE_IMAGE="${APPROVED_IMAGE_ID:?}" sh native/deploy/cernere-container.sh check
   ```

4. 本人が Ex の EXCUBITOR_SETTINGS=1、監督下のループバック専用 backend、既存 master、
   時刻同期を確認する。native concordia は停止中で起動希望・予約・処理中の操作なし。
   既存の汎用発行元や異なる設定、親の既存 binding、override、project 紐付け、catalog の競合が
   あれば中止する。親のローカル設定が優先されるため、必要な HQ 項目が欠けないか確認する。
5. 本人専用の信頼できる画面で固定対象を明示確認し、認可を表示・記録せず Ex のローカル管理
   入口へ渡せることが必要。Cr の側の画面は `/settings/concordia-approval` で、C++ 版は
   `CERNERE_WEB_PORT` と `CERNERE_OWNER_RECEIVER`（受け手の https の 127.0.0.1 のアドレス）を設定したときだけ使える。
   受け手とのやり取りは [CONCORDIA_APPROVAL.md](../../frontend/CONCORDIA_APPROVAL.md) のとおり。
   受け手が未整備ならそこで止める。CLI やチャットへの貼付け、AI や Cc への委任は禁止。

## 二度の本人操作

Cr のパスキーで通常ログインし、同じユーザー Bearer と FRONTEND_URL の Origin で次の順に操作する。
各行で新しい begin と finish が必要。応答は no-store。認可、パスキー応答、セッションは
メモリ内だけで扱い、URL・ログ・再送キューに入れない。

| 順序 | Cr の POST パス | Ex ローカルの POST /api/v1/settings 本文 | Ex 成功条件 |
|---|---|---|---|
| 1 | `/api/auth/action/concordia-authorize-<phase>` | `{"service":"concordia","op":"authorize-concordia-mode"}` | 200、authorized=true。Vault と起動状態は変わらない |
| 2 | `/api/auth/action/concordia-bind-<phase>` | `{"service":"concordia","op":"bind-concordia-mode"}` | 200、saved=true、bound=true。自動起動しない |

| phase | JSON 本文 | 結果 |
|---|---|---|
| begin | `{}` | ceremonyId、options、固定 target。拠点・操作・初回 org 設定を確認して最上位の Cr 画面で navigator.credentials.get を実行 |
| finish | ceremonyId、response | 60 秒の操作別 challenge を一度消費。同じセッションで本人の未失効パスキーによる UP・UV、署名、origin、RP ID、カウンタ、本人権限を再検査。token、jti、expiresAt を返す |
| status | jti | jti と active。Cr の登録・期限・epoch・MFA 版・パスキーを確認。Ex での受理・使用済み判定は含まない |
| revoke | jti | 同じ操作の既発行 jti を Cr で取り消す。Ex への反映は新規の事前認可が必要 |

各段で status が active=true の場合に限り、本人が対応する Ex 操作にその短命の Bearer を
Authorization ヘッダーで一度渡す。Ex の監査で jti の再利用を拒否する。Cr は Ex の受理を
判定できない。段1の成功を確認するまで段2へ進まない。失敗・結果不明なら再送せず監査と状態を確認する。

## 署名と失効

両方とも PASETO v4.public、iss=cernere、aud=excubitor、kind=settings、sub=owner、
scope=["vault:manage"]、service=concordia、site と kid は固定、action は各行の op、
key=CONCORDIA_MODE、valueSha256=改行なしの org の SHA-256 小文字 hex。
jti は別々のランダム UUID。iat から最長120秒でログイン期限を超えない。
事前認可だけに runtimeIssuer を署名対象として含める。keys は固定の kid と public_key だけを
持つ1件、validUntil は exp、revoked は既存の失効一覧。bind は事前認可の期限を超えない。
汎用 settings、describe、公開範囲変更、鍵交換は対象外。

既存 PostgreSQL の security_events に発行と取消しを追記し、本人行のロック下で照合する。
署名済みトークン・秘密鍵・認証応答は保存しない。失効履歴を削除しない。128件を超えた場合、
鍵の変更、発行時刻や有効期限の後退は拒否する。自動復旧や失効一覧の切捨てはしない。
Ex はオフライン検証を行う。Cr の revoke だけで既発行認可が Ex で即時無効になることはない。
取消し後や期限切れ時は段1から再承認し、失効情報の反映を確認する。更新不能なら使用を止め、
期限切れまで保護する。初回設定後は Cr の3変数をまとめて外す。発行口の停止だけでは失効しない。
