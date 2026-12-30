# Concordia 初回 org 設定用の本人認可

対象は [Ex #7 の初回 bind](https://github.com/LUDIARS/Excubitor/blob/5db37ae1e53536986f8f472ea87d46b911350164/spec/feature/service-settings.md)
のみ。Cr の C++ 版に追加した。旧 Node 版にこの発行口は無い。通常の Cr ログインと以下の操作は
同じ承認済み C++ 環境で行う。Cc 親子の Bearer 接続に Cr は介在しない。

## 有効化前の確認

1. [切替条件](CUTOVER.md) と実行版を確認する。現在の署名鍵・RP ID・パスキーを引き継ぎ、
   新しい鍵の生成や Vault の一括同期は行わない。Cr の既存 PASETO 現行公開鍵と
   Ex の暗号化設定の runtimeIssuer.keys を本人管理下で照合する。
2. Cr に全体の owner ロールは無い。承認済み対応を運用者が Cr 起動設定に単一組で指定する。
   CERNERE_EX_SETTINGS_OWNER_ID は本人の既存ユーザー UUID、CERNERE_EX_SETTINGS_ORG_ID は
   本人が直接 owner を務める既存の承認済み組織 UUID、CERNERE_EX_SETTINGS_SITE は Ex settingsSite と
   完全一致する英小文字・数字・ハイフンの 1～96 字。本人は active で直接かつ実効 admin、
   連携の従アカウントは不可。該当する正式な対応が無ければ有効化しない。権限を追加しない。
   3 変数とも未設定なら 404。一部だけ、鍵なし、HTTPS の FRONTEND_URL が正規 origin でない、
   WEBAUTHN_ORIGINS に含まれない場合は起動拒否。コンテナの check を先に通す。
3. 本人が Ex の EXCUBITOR_SETTINGS=1、監督下の backend、settingsPolicy.concordia の
   subjects.owner に vault:manage、allow.owner["bind-concordia-mode"] に CONCORDIA_MODE、
   現行公開鍵と失効一覧・時計を確認する。runtimeIssuer.validUntil は現在より後で 300 秒以内。
   native concordia は停止中で起動希望・予約・処理中の操作なし。親の既存 binding、override、
   project 紐付けや catalog の競合があれば中止する。旧 writer と併用しない。
4. 本人専用の信頼できる画面で、固定対象を明示確認し、短命の認可を表示・記録せず
   Ex ローカル管理入口へ渡せることが必要。この PR は発行 API のみ。画面・中継や失効反映の
   正規手段が未整備ならそこで止める。CLI やチャットへの貼付け、AI や Cc への委任は禁止。

## 認可の契約

Cr のパスキーで通常ログインし、同じユーザー Bearer と FRONTEND_URL の Origin で
`POST /api/auth/action/concordia-bind-<phase>` を使う。JSON 本文のみ。応答は no-store。
認可、パスキー応答、セッションはメモリ内だけで扱い、URL・ログ・再送キューに入れない。

| phase | 本文 | 結果 |
|---|---|---|
| begin | `{}` | ceremonyId、options、固定 target。本人が拠点と初回 org 設定を確認し、最上位の Cr 画面で navigator.credentials.get を実行 |
| finish | ceremonyId、response | 同じセッションの 60 秒の challenge を一度消費。本人の未失効パスキーで UP・UV、署名、origin、RP ID、カウンタ、本人権限を再検査。token、jti、expiresAt を返す |
| status | jti | jti と active。Cr の登録・期限・epoch・MFA 版・パスキーを確認。Ex での使用済み判定は含まない |
| revoke | jti | Cr の登録を削除し jti と active=false を返す。Ex 側にも失効を反映する |

発行は PASETO v4.public、iss=cernere、aud=excubitor、kind=settings、sub=owner、
scope=["vault:manage"]、service=concordia、site=承認済み拠点、action=bind-concordia-mode、
key=CONCORDIA_MODE、valueSha256=改行なしの org の SHA-256 小文字 hex。
jti はランダム UUID。iat から最長 120 秒でログイン期限を超えない。汎用 settings・describe は対象外。

Ex はオフライン検証を行う。Cr の revoke だけで既発行の署名が Ex で即時無効になることはない。
本人管理の既存経路で失効した jti を runtimeIssuer.revoked に追記し、従来の失効を保持して
反映を確認する。更新不能なら使用を止め、期限切れまで保護する。実行直前に Cr の status が
active=true で、失効一覧と有効期限が確認できた場合に限り、本人が Ex ローカルの
`POST /api/v1/settings` に短命の Authorization Bearer と
`{"service":"concordia","op":"bind-concordia-mode"}` だけを渡す。Ex の監査で jti の再利用を拒否する。
成功は 200 かつ saved=true、bound=true。失敗・結果不明なら再送せず監査と状態を確認する。
初回設定後は Cr の上記 3 変数をまとめて外す。発行口の停止だけでは既存の認可は失効しない。
