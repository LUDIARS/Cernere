# Windows の既存パスキーで非公開設定の更新を承認する

[Cr #226 の発行元](https://github.com/LUDIARS/Cernere/blob/e9c2a5d179337f573b1c3ca0772bd87d371b1353/native/deploy/PRIVATE_OVERRIDE.md)
と [Ex #27 の受信側](https://github.com/LUDIARS/Excubitor/blob/c586cb8dbaf702f4b2f4882ecb1ce386ece754a3/native/src/supervisor/private_override.hpp)
用の Windows x64 コンソールプログラム。USB キーは不要。既存の Linux クライアントも引き続き使用できる。
本人がサービス、キー、現在版、新値を確かめた一回だけの操作に限定する。

## 本人による準備と停止条件

- 更新済みでサポート中の Windows 11（OS のクロスデバイス認証は 23H2 以降）と
  Windows OpenSSH Client が必要。製品ファイルと MANIFEST の SHA-256、配布元の
  GitHub Actions の ZIP digest、承認された revision を別々に照合する。
  実行ファイルと同梱 DLL を本人専用の保護されたディレクトリに置く。
- 物理端末上の本人専用 Windows アカウントを使用する。AI や他者と同一アカウントの場合、
  リモートデスクトップ、録画、トランスクリプト、診断ダンプ、共有端末、クリップボードの
  履歴・同期・監視がある場合は中止する。OS 上で同じ権限の別プロセスからの隔離をこのプログラム
  単体では保証できない。平文や証明をファイル、引数、変数、チャット、標準出力に渡さない。
- 本人が既存の登録情報から、実際に使うパスキーの credential_id に対応するハッシュを独立に
  照合する。Windows Hello と iPhone の別々の登録は通常異なる ID になる。
  許可する ID は両端で一件のみ。該当する登録の確認・固定ができなければ停止する。
  メールアドレスの一致、一般ログイン、別の承認の再利用で代替できない。
- 発行側は #226 の既存 DB と署名鍵を正規に使える同一ホストの管理環境で実行する。
  現行 Cr の停止、更新、鍵生成、鍵移送、権限付与は不要。管理用の既存権限がなければ停止する。
  両端の時刻、承認済みの site・source・org・owner・kid・対象、Ex の現在版と失効情報を
  照合する。WebAuthn の origin は HTTPS の FRONTEND_URL と完全一致し、WEBAUTHN_ORIGINS
  で許可され、同一ホスト名の DNS SAN とサーバ証明書指紋を検証できること。RP はそのホスト
  または登録済みの正規の親ドメイン。ネイティブ API では呼び出すアプリが clientDataJSON を
  作るため、ここでは認証済み TLS 接続と事前固定された情報だけから組み立てる。
- Windows の LocalAppData 直下の CernerePrivateOwner に、発行元の文書で定めた12項目の
  policy.json、専用の ca.pem、端末固有の cert.pem と key.pem が事前設定済みであること。
  PEM は発行元を直接信頼する構成で各16 KiB以内。秘密鍵はこの端末で保護された既存の
  クライアント鍵を使用し、Cr 署名鍵や他端末の鍵を持ち込まない。フォルダと各ファイルは
  本人所有、許可 ACE は本人と LocalSystem のみ。再解析ポイントやファイルの複数リンクは拒否。
  認可された既存証明書と正規の設定手段がなければ停止し、ACL を緩めない。
- 既に承認された専用 OS 管理経路で OpenSSH の接続名 cernere-private-owner が発行側の
  本人専用 UID に対応し、ホスト鍵が本人確認済み、非対話の既存認証が使用可能であること。
  管理者が事前に設定した接続名のみを使用する。設定の書き換えや接続先の入力欄はない。
  SSH は端末や転送ポートを開かず、固定の /usr/bin/socat STDIO とホームからの相対パス
  .local/state/cernere-private/issuer.sock だけに TLS レコードを流す。
  既存の許可範囲で当該コマンドが利用できず、同一 UID の Unix ソケットに接続できない場合は
  停止する。SSH や公開ポート、認証情報、IAM の追加や警告の無視は行わない。

## 実行手順

1. 本人端末で次を実行する。OS WebAuthn API 6 以上が必要。local available 0 でも
   iPhone 選択の可否は判定できない。このコマンドは登録の列挙や認証を行わない。

   ```powershell
   .\cernere-private-owner.exe --check-os
   ```

2. 既存 Cr を稼働させたまま、承認済み Cr 管理環境で一回限りの発行元を起動する。
   approved_image_id は発行元を含む検証済み image ID。既存サービスの設定は変更しない。

   ```sh
   issuer_dir="$HOME/.local/state/cernere-private"
   CERNERE_IMAGE="$approved_image_id" CERNERE_ADMIN_DIR="$issuer_dir" \
     sh native/deploy/cernere-container.sh admin issue-private "$issuer_dir"
   ```

3. 70秒以内に Windows 端末から起動し、対象と版を確認して新値を非表示入力する。
   下記の変数はサービス名、キー名、現行の更新版だけ。入力値そのものは送らない。
   同時に本人専用の非記録 Ex 管理端末で対応するコマンドを準備する。

   ```powershell
   .\cernere-private-owner.exe $service $keyName $currentRevision
   ```

4. Windows セキュリティ画面で正しい RP を確認する。Windows Hello の場合は該当の
   パスキーを選び、顔・指紋・PIN などの OS 本人確認を行う。
   iPhone の場合は両機器の Bluetooth とインターネット接続を有効にして近くに置き、
   「その他の選択肢」から「iPhone、iPad、Android デバイス」相当の項目を選ぶ。
   Windows が表示した QR を本人の iPhone のカメラで読み、正しい RP の既存パスキーで
   Face ID 等の本人確認を行う。QR を他の人や AI に渡さない。候補がない、対象が違う、
   60秒の要求期限が過ぎた場合は中止し、権限や検証を緩めない。
5. 発行された証明を手元のコンソールだけで確認し、45秒以内に既存の本人専用 Ex 管理端末の
   次の非表示入力へ、証明と同じ新値を順に渡す。プログラムはクリップボードに書き込まない。
   本人だけが使える非記録の受け渡しができなければ実行しない。

   ```sh
   excubitorctl settings replace-private "$service" "$key_name" "$current_revision"
   ```

6. 保存結果、監査、更新版を確認し、端末履歴を破棄する。失敗時は版と監査を確認してから
   新しい承認を取得する。失効は発行時と Ex が保持する失効一覧で確認する。発行後の Cr 側の
   失効を即時反映する仕組みはない。再起動や切替は別の管理操作。

## 検証範囲

Windows 用に CMake でこのフォルダを構成し、Release でビルドする。Windows 公式 CI は
実 OS の WebAuthn バージョン・UV 対応照会と、RP・認証情報・clientData がない要求の拒否を
試験する。システム DLL がない場合は未検証を明記する。実機の認証成功とは区別する。
Linux ではテスト用 owner_fixture だけが仮想認証器に接続できる。#226 の隔離試験
native/tests/private_approval.py の --fixture に同バイナリ、--bin に #226 の配布版を指定する。
Windows 製品にテスト用認証器や切替スイッチは含めない。

- [Microsoft の Windows クロスデバイス認証](https://learn.microsoft.com/windows/apps/develop/security/reference)
- [WebAuthNAuthenticatorGetAssertion](https://learn.microsoft.com/windows/win32/api/webauthn/nf-webauthn-webauthnauthenticatorgetassertion) と [SDK の transport 定義](https://github.com/microsoft/webauthn/blob/master/webauthn.h)
- [iPhone に保存されたパスキーをほかの端末で使用する](https://support.apple.com/ja-jp/guide/iphone/iphf538ea8d0/ios)
- 本手順は OS 標準の近接認証。iPhone 単独のネイティブアプリでは
  [Apple の webcredentials 関連ドメイン](https://developer.apple.com/documentation/authenticationservices/supporting-passkeys)
  の承認が必要。アプリ、署名契約、公開ドメイン設定は追加しない。
