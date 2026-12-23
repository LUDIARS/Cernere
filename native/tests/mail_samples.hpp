#pragma once
inline constexpr char sample_alert_subject[] = "[Cernere] ログイン通知の確認番号";
inline constexpr char sample_alert_body[] = "Cernere のログイン通知をこの宛先に設定しようとしています。\n\n確認番号: 012345\n\nCernere の設定画面にこの番号を入力すると、通知が届くようになります (10 分で無効になります)。\n心当たりがなければ、このメッセージは無視してください。";
inline constexpr char sample_mfa_subject[] = "【Cernere】本人確認コード";
inline constexpr char sample_mfa_body[] = "Cernere の本人確認コードは 012345 です。\n有効期限は認証開始から5分、入力は5回までです。\n心当たりがない場合は入力・共有しないでください。";
