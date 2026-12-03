# frontend の Vite セキュリティ更新

関連タスクは `actio:e7bedcd2-ad72-483f-a8f9-39df5ba3631c`。

CVE-2026-140097 に対応するため、frontend の Vite ロックを 8.2.2 から公開 npm レジストリにある 8.2.6 に更新する。告知上の下限 8.2.5 はレジストリから取得できず、8.2.6 は同じマイナー系列で `^8.0.8` と `@vitejs/plugin-react` の peer `^8.0.0` を満たす。Rolldown 1.2.18 と同版を要求されるプラットフォーム別 binding 15 件、Rolldown が固定指定する `@oxc-project/types` 0.156.0 を併せて解決する。

C-42 verifyViteLock(lock): frontend の親レンジを維持し、公開済みの Vite 8.2.6 と、その要求を満たす Rolldown および必須の推移依存をロックする

`augur plan` の契約先行方針をロック境界に適用する。オフライン検証器は親レンジ、Vite の公開配布メタデータ、Rolldown と必須の推移依存を検証する。server の登録済み Vitest スイートで、更新後の受理、旧 Vite・旧 binding の拒否、親レンジの変更・integrity の欠落・binding の置換の拒否を確認する。単体テストの実行は Revisor に委ねる。
