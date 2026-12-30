# Concordia 初回設定の本人画面

[Cr #215 の発行 API](https://github.com/LUDIARS/Cernere/blob/8c59a4a173f704fe207228815c737bcd2ccddee7/native/deploy/CONCORDIA_BIND.md)
を使う送信側の候補。既定は無効。旧 Node 版に発行 API は無い。Cc 親子間の認証には使用しない。

## 受け手が整うまで有効化しない

[Ex #9](https://github.com/LUDIARS/Excubitor/blob/7cab6069ac91908fb973ce0feaefac540f777e54/spec/feature/service-settings.md#L113)
の /ui/vault は describe を要求する。専用認可は describe に使えない。Ex の HTTP ループバック
管理 API は同一オリジンのブラウザーだけを受け付ける。Cr から直接 fetch できず、ポップアップを
開いて認可を受領する実装も無い。既存の CORS・ブラウザー検査を変えない。

本候補で試験した受け手は隔離環境の模擬画面だけ。以下の条件は受け渡しの提案であり、
現在の Ex に適用できる配備指示ではない。本人専用の受領経路と TLS の信頼元を両サービスで
独立に確認し、Ex による操作の受理と失効の反映を検証するまで本番ビルドでは変数を指定しない。
中継先の任意指定、Origin の書換え、汎用プロキシ、HTTP への降格、貼り付けによる代替は禁止。

- ビルド時に VITE_CONCORDIA_OWNER_SITE と VITE_CONCORDIA_OWNER_ORIGIN の両方が必要。
  前者は承認済みの固定拠点、後者は受け手専用の正規の HTTPS ループバック origin
  （127.0.0.1 と固定ポート）。専用 origin に他の画面や信頼できないスクリプトを同居させない。
- 受け手が正規の Cr /settings/concordia-approval をトップレベルの別ウィンドウで開く。
  URL に宛先、対象や認可を含めない。必要なら既存の /login でパスキー認証する。
- Cr は固定 origin の opener に cernere.concordia.connect と要求 id、site、専用 MessagePort を渡す。
  受け手は event.origin が固定 Cr origin、event.source が自分の開いた画面、site が固定拠点
  と一致する場合に限り、ポートで type=ready と同じ id、site を返す。未確認なら発行しない。
- 本人が拠点・設定値・宛先を確認し「パスキーで初回設定を許可」を選ぶ。Cr が署名対象を
  照合し、本人の UV、発行、同じ jti の active=true を確認して、当該ポートだけへ
  type=cernere.concordia.grant、id、site、op、token を一度渡す。id は各要求で更新する。
- 受け手は site、順序、固定 op を再検査し、Ex の本人用入口で service=concordia の
  当該操作だけを実行する。専用の短命認可はメモリ内に限り、Authorization ヘッダーだけに使う。
  port に type=result、同じ id、site、op と実際の status、result を返す。認可を表示・保存・
  転送・記録しない。事前認可の 200 と authorized=true の確認後のみ次へ進む。
- 本人が「パスキーで org を保存」を選び、別の UV と別の認可で同じ手順を行う。
  200 と saved=true、bound=true が必要。返答不一致・15秒以内に応答無し・結果不明では
  再送せず監査記録で確認する。Cr の取消しは Ex に即時反映されない。再承認の要否を本人が確認する。

## 受入試験

frontend で Node 24 の `node --test tests/concordia-approval.test.mjs` を実行する。
送付先、固定対象、応答の照合を検査する。ブラウザーでは使い捨て PostgreSQL と Redis、
合成鍵の C++ 版 Cr、仮想認証器、隔離した受け手を使用する。2段の成功に加えて、直接アクセス、
異なる拠点、異なる応答 id、組織の owner 権限喪失、URL・画面・ブラウザー保存領域に
settings 認可が残らないことを確認する。模擬画面での成功は実 Ex の配備・保管の受入に含めない。
