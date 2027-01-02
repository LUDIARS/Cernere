# シーンごとの IN/OUT

<!-- node ui/tools/build.mjs が作る。手で直さない -->

シーンが、どの操作に何を渡し、答えのどの欄を使うか。宣言と操作の形から作る。同じ名前の `.json` は機械が読む物、`.md` は人が読む物で、中身は同じ。

| シーン | 題 | 読む | 行う | まだ口が無い物 |
|---|---|---|---|---|
| [`access`](access.md) | 利用の許可 | 1 | 2 |  |
| [`account-delete`](account-delete.md) | テスト用のアカウントを消す | 2 | 1 |  |
| [`account-recovery`](account-recovery.md) | アカウントの回復 | 0 | 2 |  |
| [`data-stop`](data-stop.md) | データの停止 | 2 | 4 | 1 |
| [`device-add`](device-add.md) | 別の端末を追加する | 1 | 3 |  |
| [`devices`](devices.md) | パスキーと端末 | 3 | 3 |  |
| [`discord-bot`](discord-bot.md) | Discord Bot | 2 | 2 |  |
| [`enterprise`](enterprise.md) | Cloudflare の企業認証 | 1 | 0 |  |
| [`enterprise-connection`](enterprise-connection.md) | 企業のつなぎ方 1 つ | 1 | 4 |  |
| [`enterprise-new`](enterprise-new.md) | 企業のつなぎ方を足す | 1 | 1 |  |
| [`federation`](federation.md) | アカウントの連携 | 1 | 2 |  |
| [`federation-add`](federation-add.md) | 連携に端末を迎える | 1 | 2 |  |
| [`glab`](glab.md) | GLab の在籍と GitHub | 2 | 6 |  |
| [`hub-admin`](hub-admin.md) | 管理 | 0 | 0 |  |
| [`hub-login`](hub-login.md) | 端末とログイン | 0 | 0 |  |
| [`kiosks`](kiosks.md) | 会場の受付の機械 | 1 | 1 |  |
| [`linked-accounts`](linked-accounts.md) | 外のアカウントとの連携 | 1 | 2 |  |
| [`login-alerts`](login-alerts.md) | ログイン通知 | 1 | 3 |  |
| [`login-history`](login-history.md) | ログイン履歴 | 1 | 0 |  |
| [`my-data`](my-data.md) | 自分のデータ | 4 | 5 | 1 |
| [`my-service`](my-service.md) | サービスに登録したデータ | 1 | 0 | 1 |
| [`oidc-client`](oidc-client.md) | OIDC クライアント 1 つ | 1 | 4 |  |
| [`oidc-client-new`](oidc-client-new.md) | OIDC クライアントを登録する | 0 | 1 |  |
| [`oidc-clients`](oidc-clients.md) | OIDC クライアント | 2 | 0 |  |
| [`onboarding`](onboarding.md) | はじめの設定 | 5 | 9 | 1 |
| [`organization`](organization.md) | 組織 1 つ | 4 | 4 |  |
| [`organization-add-member`](organization-add-member.md) | 組織に人を入れる | 1 | 1 |  |
| [`organizations`](organizations.md) | 組織 | 1 | 1 |  |
| [`permission`](permission.md) | サービス 1 つの権限 | 2 | 3 | 2 |
| [`permissions`](permissions.md) | サービスの権限 | 1 | 0 |  |
| [`recovery-qr`](recovery-qr.md) | リカバリー QR | 1 | 2 |  |
| [`reviews`](reviews.md) | 利用者の審査 | 2 | 1 |  |
| [`security-events`](security-events.md) | 最近の出来事 | 1 | 0 |  |
| [`service`](service.md) | サービス 1 つ | 5 | 2 | 1 |
| [`service-definition`](service-definition.md) | サービスの定義 | 1 | 1 | 1 |
| [`service-login`](service-login.md) | ログインの戻り先 | 1 | 1 | 1 |
| [`service-new`](service-new.md) | サービスを登録する | 2 | 2 | 1 |
| [`service-sharing`](service-sharing.md) | データの共有 | 3 | 2 | 3 |
| [`services`](services.md) | サービスの登録 | 1 | 0 |  |
| [`workloads`](workloads.md) | 拠点の認証 | 0 | 5 | 1 |
