# 本人端末から既存の非公開 override を一件更新する

[Ex #27 の受信契約](https://github.com/LUDIARS/Excubitor/blob/c586cb8dbaf702f4b2f4882ecb1ce386ece754a3/native/src/supervisor/private_override.hpp)
だけに使う。管理者の Linux 端末と Cr 配備ホストの間で一回限りの操作を行う。
常設サーバ、WebUI、HTTP、MCP、チェーン操作、一般の Bearer 認可は追加しない。
Cr サービスの更新も起動も発行の前提にしない。

## 事前条件

1. 本人が管理する隔離 OS が両端に必要。AI、端末共有、履歴収集、セッション録画、
   画面転送、クリップボード同期、他プロセスによる同じ UID の利用がある環境では使わない。
   本人が既に許可された Unix ソケット転送だけを使用する。両端の転送プロセスはそれぞれ
   コマンドと同一 UID が必要。OS 管理者と署名プロセス自体は信頼境界内にある。
2. Cr ホストで既存の正規管理ランチャーが管理コマンドに対しても、同じ DB、既存の
   RP と署名設定を供給できること。local では従来の CERNERE_KEY_DIR を読み取り専用で
   マウントし、起動時の既存鍵検査と現行 OIDC 鍵の復号を通す。vault では当該管理コマンドに
   従来から認可された同一ホスト上の保護された注入だけを使う。プロセスからの抽出、
   端末への鍵転送、鍵の複製・新規作成は行わない。サービスだけが鍵を使える場合、
   legacy、既存 DB 非互換、鍵参照不整合の場合はここで中止する。移行処理は実行しない。
3. [既存の本人・組織・公開鍵の固定方法](CONCORDIA_BIND.md)に従い、
   CERNERE_EX_SETTINGS_OWNER_ID、CERNERE_EX_SETTINGS_ORG_ID、CERNERE_EX_SETTINGS_PIN が
   本人の独立照合を経て管理コマンドに設定済みであること。本人は active な直接の admin
   かつ指定組織の直接の owner であること。従アカウント、他人のパスキー、既発行の別目的の
   証明は使えない。発行のために本番サーバの設定や権限を変更しない。
4. 本人端末で固定版の cernere-private-owner と OS 配布の /usr/bin/fido2-assert
   （fido2-tools）を使う。既にこの RP に登録した USB FIDO2 認証器で PIN・本人確認と
   物理的なプレゼンスを必要とする。ブラウザ専用の同期パスキーは対象外。
   別 CPU の端末では同じ承認済みソースから cmake --build build --target cernere-private-owner
   で作り、共有ライブラリも含めて照合する。署名設定を端末に渡さない。
5. Ex は承認済みの #27 相当を先に用意し、EXCUBITOR_RESTRICTED=1、EXCUBITOR_SETTINGS=1 と
   EXCUBITOR_PRIVATE_OVERRIDE_PIN を独立に確認する。既存のローカル binding と override が
   対象キーを一意に指し、対象サービスが native、設定が secret で、現在版が判明していること。
   公開値、共有、project、初回登録、認証用トークン、権限変更は対象外。古い失効情報、
   不一致や不明な条件は保護設定を外さず解消まで停止する。

## 両端の準備

それぞれの本人専用絶対ディレクトリ（0700、リンク不可）に policy.json、ca.pem、
cert.pem、key.pem（本人所有、0600、通常ファイル）を置く。鍵は各端で個別に保管し、
証明書は専用の信頼された発行元、適切な用途、有効期間、独立に照合した指紋を要求する。
失効した端末・証明書は直ちに許可リストから外して操作を止める。オンラインの OCSP 問合せは行わない。

policy.json は次の12項目を両端で別々に固定する。入力要求から設定を補わない。

| 項目 | 条件 |
|---|---|
| site, source, owner, org, kid, public_key, allow | Ex の7項目と一致。source は HQ 識別子。allow はサービス名から個別キーへの対応表。末尾が _IMAGE のキーは image-id、他の許可された必須秘密は secret。ワイルドカード不可 |
| origin, rp | 既存の正規 HTTPS FRONTEND_URL と WEBAUTHN_RP_ID。既定ポート、完全一致の DNS SAN、RP と同じ名前かそのサブドメイン。自己申告 Origin やワイルドカード不可 |
| serverSha256, clientSha256 | サーバと本人端末の異なる TLS リーフ証明書の DER に対する SHA-256、小文字16進64字 |
| credentialSha256 | 登録済み credential_id の保存文字列（base64url）の UTF-8 に対する同形式のハッシュ。既存の正規管理情報から本人が照合する |

## 本人操作の順序

1. 既存の配布検証手順で承認済み管理用 image の revision、SHA-256、CPU、image ID を照合する。
   現行サービスの Vault、稼働 image、プロセスには触れず、管理用の今回の一回だけ image ID を指定する。
   既存ランチャーの管理環境で以下を実行する。変数は照合した非秘密の ID と専用ディレクトリだけ。

   ```sh
   CERNERE_IMAGE="$approved_image_id" CERNERE_ADMIN_DIR="$issuer_dir" \
     sh native/deploy/cernere-container.sh admin issue-private "$issuer_dir"
   ```

2. 既存の承認済み OS 経路で本人端末の専用ディレクトリの issuer.sock と、
   発行側の issuer.sock をバイト転送で結ぶ。外部待受や TLS 終端を増やさない。
   発行側は最初の接続だけを受け付け、待ち時間は70秒。本人端末で対象と現在版を確認する。

   ```sh
   cernere-private-owner "$owner_dir" /dev/hidrawN "$service" "$key_name" "$current_revision"
   ```

3. 新しい値は本人だけが非表示のプロンプトに入力する。image-id は sha256: に続く小文字16進64字。
   入力値は発行元に送らず端末内で SHA-256 にする。対象と RP を確認し、認証器の PIN 確認と
   タッチを行う。TLS 1.3 相互認証の exporter、nonce、JTI、署名対象と用途を含む challenge
   は一接続一回、60秒以内。発行直前に DB 上の本人権限、パスキー、カウンタ、認証世代、
   MFA 改訂、policy を再照合し、カウンタと監査のコミット後に署名済み証明を返す。
4. 証明は本人端末の制御 TTY だけに表示される。保存、転送、チャットへの貼付けをしない。
   45秒以内に同じ本人が Ex の承認済み非記録の管理端末で以下を実行し、専用の非表示入力へ
   証明と同じ新しい値を順に入力する。値や証明をコマンド、環境変数、ファイルに渡さない。

   ```sh
   excubitorctl settings replace-private "$service" "$key_name" "$current_revision"
   ```

5. 監査と版だけで成否を確認し、端末のスクロール履歴を含めて破棄する。再起動・切替は
   別の承認操作。失敗時は未保存と決めつけず監査・版を再確認する。期限、対象、値、版、
   失効情報の不一致や再送は拒否される。発行後の Cr 側変更はオフライン証明に即時反映されない。
   Ex が保持する失効一覧と45秒の上限が適用される。オンライン即時失効が必要なら実行しない。

## 隔離試験

PostgreSQL のローカル実行環境、Python cryptography、テスト有効の Linux build を使用する。
試験は専用一時領域だけに DB と鍵を作る。実鍵、実接続先、既設 DB は指定できない。

```sh
python3 -B native/tests/private_approval.py --bin build/bin --fixture build/private_owner_fixture --pg "$pg_bin"
python3 -B native/tests/private_approval.py --bin build/bin --fixture build/private_owner_fixture --pg "$pg_bin" --local
```

Ex 接続は固定 #27 の導入済みネイティブバイナリと試験用モジュールを
`--ex "$ex_bin" --ex-tests "$ex_tests"` で追加する。テスト専用実行ファイルだけが仮想認証器を使う。
製品クライアントには切替機能がない。実機の PIN・タッチ、端末の分離、証明書の信頼、
ソケット転送、実際の管理権限は本人による別途検収が必要。
