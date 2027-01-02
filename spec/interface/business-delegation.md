# Cr 業務委託の隔離契約案

Cr #232 の operator:identity は本人照会だけに使う。この文書は Cc の
`cc.business.v2` 提案を Cr の隔離実装に対応付けたもの。Cc 側の対象は
`c77fdbe5ff776a7a44774d8c09395d79c7df10f7`。通知された契約 SHA-256 は
`e6cf06d8a588f5d83f7364160c4021f92f988753518a7c6e1da1d93fc430215d`。
原文とのバイト照合と、双方の実装を接続した相互運用試験は未了。

## 初回だけ行うこと

Cr の信頼済み設定で発行元、登録済み Cc のホスト、本人 UUID、個人または組織と、
送受信サービス、公開鍵の指紋、経路、操作、データ分類、通貨、上限を固定する。
設定や登録がない場合は発行しない。組織の候補は本人が owner の場合に限定する。
個人では tenantId=userId、membershipRole=null。Cc と受領先に有向の許可が必要。

1. Cr の既存パスキー認証で /auth に接続する。サービス側は既存の
   service_connect.login と PKCE、operator.login を使う。業務用に別の
   /ws/project 接続を認証する。本人照会の許可リストや operatorToken の権限は広げない。
2. Ct の受信側は mTLS の peer_check と Cr 署名の service 資格、鍵、世代、
   接続の弱参照を検証する。接続ごとの Cr 内部の番号だけでは認可しない。
   証明の再確認は15秒以内に必要。期限超過で再確認しても旧接続世代を復活させない。
3. /auth の delegation.preview {connectionId,scope} が返す terms に含まれる本人・組織・
   対象・操作・期限・上限を本人に示す。表示アプリは未実装。Cr が作った全条件の
   SHA-256 を resource にし、既存の /api/auth/action/begin と finish で本人が
   パスキーを再提示する。action は delegation.approve、sessionId は同じ WS。
   delegation.approve {resource} と action_proof が一致して初めて同意を確定する。
   Redis の未決記録は120秒で一度限り。最長900秒かつ元認証と鍵の期限内。
   grantId が以下の consentId、consentVersion が revision に当たる。
   delegation.inspect と delegation.revoke は同じ本人が {grantId} で使える。
4. 承認範囲内では毎回のパスキー操作は不要。現候補は元の Cr WS セッションと
   本人の状態も照会するため、元セッション消失後の無人継続は許さない。
   業務資格で権限変更、本番変更、停止、鍵管理、公開、他人・別組織の操作はできない。
   対応する既存の本人再認証・個別承認経路がなければ拒否する。

## operator の業務用4操作

既存の module_request/response の payload に以下のフィールドだけを許す。
v は全て cc.business.v2。JSON の重複、型変換、未知フィールドは拒否する。
整数は 0..9007199254740991。At は UTC Unix 秒、iat/exp は UTC ISO 8601。
1単位は同意した ISO 4217 通貨の 10^-6。試験の通貨許可は JPY/USD/EUR に限定。

|action|要求|成功|
|---|---|---|
|grant|v,operatorToken,consentId,revision,binding,intent|grantRef,expiresAt|
|grant_verify|v,grantRef,binding,intent|proof|
|grant_revoke|v,operatorToken,consentId,revision|revoked=true,revision|
|grant_rebind|v,operatorToken,consentId,revision,binding,previousGeneration|generation|

- binding は generation,connectionId,senderId。初回世代は1。senderId は検証済み Ct サービスと鍵に対応する保護設定上の送信者証明参照。
- intent は requestId,scope,operation,version,task,run,attempt,resource,limitMicros。
  connectionId、consentId、grantRef は小文字 UUID。requestId、resource と委託時の
  task、run、attempt は1..256文字の英数字と - _ : . 。非委託では task、run、attempt が
  すべて null で limitMicros は0。operation/version は信頼設定の正整数。
  参照の照合では項目順を正規化し、署名時には検証者が渡した binding と intent の項目順を保つ。
  nexus:connect、nexus:read、nexus:delegate のうち同意した1つだけを許可する。
  サンプル操作番号101..103は試験専用で SFPC の割当てを変更しない。
- grant は同一 requestId と同一内容なら同じ参照を期限内に返す。異なる要求は拒否。
  初回に operator セッションのダイジェストを固定する。grant_verify は登録済みの
  同じプロジェクトだけが呼べる。参照と署名済みの要求を照合し、同意行のロック中に
  世代・失効・本人・組織・元認証・接続を再確認する。消費印の条件付き更新を
  PostgreSQL で確定した後に一度だけ返す。応答消失時も再発行しない。
- proof は既存の現行 kid の PASETO v4.public で、typ=cc.business.v2、
  iss,sub,aud,jti,iat,exp,consent,binding,intent,authEpoch,mfaRevision,
  credentialGeneration,revocationGeneration,authExpiresAt,kid を含む。
  有効期間は参照発行から30秒以内、かつ本人・同意・プロジェクト資格の期限内。
  consent は consentId,revision,issuer,userId,tenantKind,tenantId,membershipRole,
  projectKey,recipient,actor,service,peerKey,route,scopes,dataClass,currency,maxMicros,
  maxUses,expiresAt。route は site,runner,provider,profile,model,project,contract。
  実結合前の仮割当ては aud=recipient=受領サービス名、actor=許可された使用主体の登録 ID、
  service=送信サービス名、peerKey=Ct が照合した送信者 SPKI SHA-256。
  この対応、scope ごとの操作番号と版、送信者証明の参照、通貨は Cc と実結合で照合が必要。
- grant_revoke は現在の本人確認を要求する。登録・同意は削除せず失効印を残す。
  エラーは既存の /ws/project の分類を使用する。400 不正、401 無効、403 範囲外、
  409 競合、410 期限、429 制限、503 正本不通。署名済み資格の期限切れは既存の401。
  不明な結果、応答なし、未対応の版は全て拒否する。

## 再接続と責任の分界

Ct #8 の受信接続はプロセス内でのみ有効。Cr は生きた送信側の接続からだけ
ticket を発行し、最長300秒、元の同意期限以内に切る。DB に最新のダイジェストを
1件だけ保持する。旧接続停止後に同じサービス鍵で認証された新接続が prepare_resume
で券を示す。15秒以内に grant_rebind が同じ新接続と世代増分を提示した場合だけ、
券の消費と接続変更を同じ取引で確定する。新しい券は新接続で改めて取得する。
この事前確認はテスト内の Ct 受信ハンドルで実行し、未合意の公開操作は割り当てない。
Cr 再起動後は受信参照がないため再同意を要する。古い証明・券・参照は復活させない。

Cr は本人・承認の上限・同意・世代・取消・操作参照の消費を管理する。
Cc だけが予算と回数の予約、残高、決定的な要求の重複防止、証明 jti の再使用防止、
実行と精算を管理する。署名のオフライン検証だけで実行を許可しない。
Cc で実行直前に現行の Ct 接続・認可を確認し、Cr 不通時や確定不明時には停止する。
Cr の応答後の取消伝達、実行前の最終照会、Ct と別のプロジェクト WS の対応付け、
接続証明・再接続券のハンドオフ方法は実結合の受入事項。

## 検証範囲

CMake の BUILD_TESTING と CR_DELEGATION_LAB=ON の隔離試験に限定する。
live_delegation_tests は使い捨ての PostgreSQL と Redis、合成の鍵を必要とする。
tests/delegation_schema.sql は試験専用で、実環境の migration ではない。
通常版には発行・消費ハンドラを登録しない。実環境への有効化は未承認。
