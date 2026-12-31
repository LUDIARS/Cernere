# Cr の起動鍵を初回だけ作る

既存の AWS 環境ではローカル生成を選ばない。Ex Vault から従来の値・鍵 ID・旧公開鍵・RP 設定を一式で引き継ぐ。パスキーは利用者の端末にある秘密鍵と DB の登録をそのまま使う。切替手順は [CUTOVER.md](CUTOVER.md) に従う。

| CERNERE_KEY_MODE | 起動条件 |
|---|---|
| 未設定 | 既存の環境変数契約を維持。ローカル生成なし。JWT_SECRET は必須 |
| vault | 既存向けの厳格な確認。JWT、暗号化鍵、PASETO 鍵対と有効な端末・回復コードが参照する鍵 ID を要求する。OIDC が有効なら明示の署名鍵または DB の現行鍵が必要。Vault の同期・更新は行わない |
| local | 空の専用 DB から新設するときだけ選ぶ。引き続き同じモードと同じディレクトリを使用。Vault の鍵との混在、OIDC 無効・外部署名鍵指定は拒否 |

両明示モードで DATABASE_URL と REDIS_URL は必須。既存環境は切替前に vault の check と既発行 token による実受入を行う。形式上正しい JWT 共有鍵や同じ ID の別の HMAC 鍵を設定値だけで識別することはできない。

## 新設時の一例

専用 PostgreSQL と Redis、LISTEN_HOST、公開 URL、WEBAUTHN_RP_ID、WEBAUTHN_ORIGINS、検証済み CERNERE_IMAGE 等を先に設定する。生成する値は環境変数に定義しない。空 DB の consumer migration は PORTING.md §2.4 に従う。既存 DB の未適用分を隠すために除外してはならない。

```sh
# サービス利用者で、信頼できる親の下に新しい専用ディレクトリを用意
export CERNERE_KEY_MODE=local
export CERNERE_KEY_DIR=/var/lib/cernere/keys
mkdir -m 700 "$CERNERE_KEY_DIR"
# 初回の管理者を本人に限定して登録する場合だけ、通常の serve より先に一度実行
sh native/deploy/cernere-container.sh migrate --owner-only-first-admin
sh native/deploy/cernere-container.sh serve
```

この例の最初の cernere-migrate で、ディレクトリロックと PostgreSQL のトランザクション用 advisory lock を取得する。新規の保存先かつ利用者テーブルのない DB の場合に限り、Lapilli の CSPRNG から 32 バイトを取得する。用途別に HMAC-SHA256 で JWT、secret-box、端末、回復、PASETO の Ed25519 seed を分離し、公開鍵は既存の OpenSSL 実装で導出する。端末機能の有効化は従来通り別設定。OIDC は既存の RSA 生成・暗号化 DB 保管を使う。サービス接続の秘密鍵は相手側のピン登録が伴うため、TLS、OAuth、外部トークン、DB 接続資格、RP ID と同様に自動生成しない。

鍵ファイル cernere-root-v1 は所有者専用 0600。ディレクトリは 0700。書き込みと fsync の後、新しい名前に限り公開する。チェックサムは偶発的破損の検出用。再起動時には DB の現行署名鍵の復号も必須。秘密は環境変数に書き戻さない。サーバーと check には読み取り専用でマウントする。共有する場合は POSIX のロック・ハードリンク・fsync を保証する永続領域が必要。異なるマシンの空のボリュームから再生成しない。

DB と鍵の暗号化バックアップを別々に保護し、一組として復元を試す。ファイルと DB は単一トランザクションでないため、初期化の異常終了で片方だけ残る場合もある。再生成や削除での復旧は禁止。元の組を復元し、check と認証継続を確認する。保存先の変更だけで既存 Vault 環境を移行する仕組みではない。

CI の native コンテナ試験 (`check-first-install.sh`) は amd64 と arm64 で隔離初期化、同時実行、再起動、パスキーと token の継続、破損と欠損の拒否を確認し、続けて既存の切替稽古を行う。PR の ARM64 成果物は head SHA と MANIFEST を照合する検証用で、本番の配布承認を兼ねない。


## 最初の管理者を登録する（新設専用）

最初に本人だけが接続できることを確認する。管理用 OS アカウント、DB、Redis、HTTPS の登録画面と API を他人や汎用エージェントが使える状態では開始しない。正規の FRONTEND_URL と WEBAUTHN_ORIGINS、RP ID を確認し、他のサーバーや移行処理を並行起動しない。既存サイトにこの手順を使わない。

1. 上の専用 migrate を、通常の初回 migration より先に実行する。明示した local または vault と、新設の空の専用 DB が必要。失敗したら起動を止め、DB や鍵を削除してやり直さない。
2. serve 後、本人が HTTPS の正規の /login を直接開く。「はじめて使う」で名前を入力し「はじめる」を押して端末でパスキーを作成する。会場・V.O.B・連携先・埋め込み画面からは開始しない。
3. 「最初の管理者を登録する」に表示された 64 桁の照合番号を、本人が同じサイトの管理端末で次のコマンドの末尾に指定する。自分で開いた画面以外から届いた番号は承認しない。番号が出なければ中止する。

```sh
sh native/deploy/cernere-container.sh admin approve-first-admin '登録画面の64桁の照合番号に置換'
```

4. 番号の表示から 2 分以内に「承認した登録を完了する」を押す。利用者の役割が admin、利用状態が active で、監査に admin.first_registration が 1 件あることを確認するまで外部からの接続を許可しない。組織の所有者権限や Ex の管理権限は付かない。

照合番号は signupId と WebAuthn の clientDataJSON・attestationObject に結び付けた SHA-256。承認の有効期間は 120 秒、登録 challenge は開始から 300 秒で一度限り。承認を上書きできない。通信障害時は登録済みかを先に確認する。未登録なら承認が失効してから、本人だけが接続できる状態で最初から登録を行う。

通常の migration と serve は初回枠を予約しない。既設の空スキーマや利用者を全削除した DB でも再予約できない。予約中は承認された直接登録だけが成功し、管理者・パスキー・セッション・監査・初回枠の消費は同一トランザクションで確定する。消費後は従来の一般登録・審査を継続する。初回設定中の古いバックアップを復元して運用を再開しない。完了後の DB と鍵を一組で保全する。

隔離試験は `python3 native/tests/first_admin.py --bin build/bin --pg /usr/lib/postgresql/16/bin --redis /usr/bin/redis-server` を一般 OS ユーザーで実行する。Python の cryptography が必要。別途 Playwright を用意し `--browser /usr/bin/chromium` を加えると、仮想認証器で登録画面から管理 CLI、完了画面までを確認する。
