# データスキーマの統治 (Cernere 専用型・必須の区分・自動化・管理者レビュー) 設計

- 日付: 2026-12-20
- 依頼: neco「データスキーマの設計と実装時に (センシティブ等の) 区分を必須にする。データスキーマの設計を自動化し、
  管理者がスキーマをレビュー / 視認しやすい形で閲覧できるようにする実装設計を Cr に用意。データスキーマは Cr の専用型で
  各サービスに置かれる。Cr が管理しないデータはローカルキャッシュくらいで、それは永続化や共有しないデータ。」
- 背景の会話: Cernere を経由したデータ取得は AWS を往復するので遅い。Horreum (Ho) を Cernere のサービスとして登録し、
  Cernere の権限を参照して手元で整形・配る案が出た。手元に持ってよいのはセンシティブでないデータだけにするため、
  「何がセンシティブか」を Cernere が正本として持つ必要がある (§8)。
- 状態: 提案 (未実装)。決めたことは §12。残る判断は無い (§11)

## 1. 目的と範囲

1. 各サービスが永続化・共有するデータは、すべて **Cernere の専用型 (Cernere Data Schema、以下 CDS)** で宣言する。
   CDS のファイルは各サービスのリポジトリに置き、Cernere が登録済みの版と区分の正本を持つ。
2. CDS の各項目には **区分 (保護区分・キャッシュ可否・種類・権威ソース・保存先・保持)** を必ず書く。既定値は置かない。
   区分が欠けた CDS は、ビルド時の検査でも Cernere への登録でも受け付けない。
3. CDS の下書きはコード (migration・Drizzle・manifest・既存の `update_schema`) から **自動で作る**。人は区分の判断だけをする。
4. 管理者が CDS を **見て・比べて・承認できる画面** を Cernere に置く。全サービスの個人データの所在が 1 枚で見えるようにする。
5. Cernere が返すデータには、承認済みの区分から決めた **キャッシュの指示** を付ける。手元のキャッシュ (Horreum など) はそれに従うだけにする。

**Cernere が管理しないデータ = ローカルキャッシュだけ**。ここでいうローカルキャッシュは、永続化しない・他へ共有しない・寿命がある
データに限る。それ以外 (サービス自前 DB の表、オブジェクトストレージ、端末に保存するデータを含む) は CDS に載せる。

6. 区分の定義と扱いを **公開のデータポリシー** として誰でも読める形で出す (§7.1)。

範囲外: データの実際の置き場所を Cernere に寄せること。CDS は定義・区分・権限の正本で、データスキーマとデータ自体は各サービスが持つ。
保存先は項目ごとに宣言する (§12-1)。Horreum 側の実装 (Horreum の設計 v0.4 で別に書く)。

## 2. 現状 (2026-12-20 時点の main)

| 既存の仕組み | 何をしているか | 本設計との関係 |
|---|---|---|
| `managed_projects.schema_definition.user_data.columns` | 列ごとに `type`・`module`・`nullable`・`description`・`default_value` | 区分の欄が無い。CDS の `storage: cernere_project` の項目から生成する形に置き換える (§4.4) |
| `managed_project.update_schema` (project WS) | サービスが起動時に列定義を全置換で送る (Actio・Schedula の `schema-sync.ts`、GLAB の `presence-schema.ts`、Cocoiru・Imperativus) | 送る中身を CDS に変える。版と内容 hash を付ける (§5) |
| 管理者所有フィールド (`admin-owned-fields.ts`) | `data_sharing`・`identity_claims`・`service_scopes` 等はサービスが自己申告しても保存しない | 区分の上書き (`data_classes_override`) を同じ仕組みに足す (§4.3) |
| 同意の宣言 `consent` (2026-10-15 設計) | `user_data.module:<m>` ごとに目的・`visible_to` を宣言 | CDS のモジュール単位の `purpose`・`visible_to` から生成し、正本を 1 つにする (§4.5) |
| AIFormat `RULE_DATA_SCHEMA.md` §4 | 各リポの `spec/data-schema.md` に `データ名 / 種類 / 権威ソース / 保存先 / 保護要否 / 保護方法` の表を手で書く | 機械が読めない。全リポで CDS を正本にし、表は CDS から生成する形に変える (AIFormat 側の変更、§4.6・§12-4) |
| Praeforma のデータ設計 (`shared/data-design.ts`) | 項目ごとに `personalData`・`protection`・論理保存先 (`cernere_profile` / `cernere_project` / `service_db` / `local` / `object_storage`) | 設計段階の入力として CDS へ取り込む (§6.3) |
| Cernere の `user-data-cache.ts` | Cernere 内の Redis キャッシュ。書き込みのたびに無効化 | 無効化の箇所から変更通知を出す (§8) |
| Concordia の `dataClass` (2026-12-05 分散実行設計 v0.4) | AI のタスクを誰に渡してよいかの 5 段階。Nexus のランナーも同じ語彙で受け入れを決める | 保護区分の語彙をこれに揃える (§4.3) |
| 公開のデータポリシー | 無い (Cernere・LUDIARS のどのリポにも無い) | 新しく作る (§7.1) |

## 3. 原則

1. **区分の正本は Cernere**。サービスは CDS で区分を提案し、Cernere の管理者が承認する。承認済みの区分だけが実行時に効く。
2. **既定値なし・fail-closed**。区分の欄が空・`undecided` の項目を含む CDS は登録できない。承認済みの CDS に載っていない既存のデータは
   **すべてロックアウト** する (§5.4)。猶予期間は置かない。
3. **印の向きは「キャッシュしてよい」**。キャッシュ可は明示した項目だけ。付け忘れは遅くなるだけで、漏れにはならない。
4. **Cernere 自身が持つ個人データは常にセンシティブ**。profile (氏名・メールなど)・identity claim・OAuth トークン・
   Volputas の回答はコードで決め打ちにし、設定で外せない。
5. **定義と実装を同じ変更単位にする**。CDS はサービスのリポジトリにあり、列を足す PR で CDS も直す。食い違いは CI で落とす (§6.2)。

## 4. 専用型 (CDS)

### 4.1 置き場所と形式

- サービスのリポジトリ直下に `cernere.data.yaml` を置く (Excubitor の `excubitor.catalog.yaml` と同じ置き方)。
- 形式は YAML。Cernere が **JSON Schema** (`contracts/cernere-data-schema.v1.json`) と、TypeScript の型・検査器・CLI を持つ
  パッケージ (`@ludiars/cernere-schema`) を公開する。C++ のサービスも同じ JSON Schema で検査する (言語に依存しない形を正本にする)。
- 1 リポジトリ = 1 ファイル。複数の managed project を持つリポジトリは `projects:` に並べる。

### 4.2 構造

```yaml
schema_version: 1
registration: cernere                 # cernere | local (§4.6、必須)
project:
  key: actio
  name: Actio
datasets:
  - name: curriculum_profile          # データの単位 (表・コレクション・KVS の鍵の族・ファイル)
    kind: user                        # master | user | log
    authority: actio                  # 権威ソース (この値を誰が決めるか)
    storage: cernere_project          # cernere_project | service_db | object_storage | device_local
    location: "module curriculum"     # storage ごとの所在 (service_db なら表名、object_storage ならバケットと接頭辞)
    retention: until_account_deletion # until_account_deletion | days:<n> | indefinite (indefinite は理由必須)
    purpose: "時間割の表示に学科を使うため"     # 同意画面に出す (§4.5)
    visible_to: [self]                # self | service_users | public (同意の §3.2 と同じ語彙)
    fields:
      - name: major
        type: text                    # 既存の 7 型 (text / integer / bigint / boolean / timestamp / json / uuid)
        module: curriculum
        nullable: true
        description: "学科・専攻"
        protection: personal-data     # §4.3 (5 段階、必須)
        cache: { allowed: false }
      - name: home_station
        type: text
        module: commute
        description: "最寄り駅"
        protection: personal-data
        tags: [location]              # §4.3 (扱いを足す印、任意)
        cache: { allowed: false }
      - name: theme
        type: text
        module: curriculum
        description: "表示テーマ"
        protection: internal
        cache: { allowed: true, max_ttl_sec: 600 }
```

- `fields[*]` の `protection` と `cache` は必須。dataset の `kind`・`authority`・`storage`・`retention`・`purpose`・`visible_to` も必須。
- dataset には任意で `protection_notes` (暗号化・保持・転送経路など、保護の方法の自由記述) を書ける。AIFormat の表の「保護方法」に当たる。
- `storage: device_local` (端末に保存し、同期しないデータ) も宣言する。ローカルキャッシュ (§1) は宣言しない。

### 4.3 保護区分の語彙

保護区分 (`protection`) は Concordia の `dataClass` と同じ 5 段階にする。データを読む AI のタスクに、CDS の区分をそのまま
`dataClass` として引き継げるようにするため (個人契約のセッションに個人データを渡さない決まりが、データの側から効く)。

| 値 | 定義 | 例 |
|---|---|---|
| `public` | 既に公開されているもの、公開してよいと本人が選んだもの | 公開を選んだ自己紹介、施設一覧などのマスタ |
| `internal` | 組織の中で共有してよく、個人・顧客の情報や秘密を含まないもの | 表示テーマ、機能フラグ、集計値 |
| `confidential` | 組織の非公開情報 | 未公開の企画、秘密を含む設定、業務の自由記述 |
| `customer-data` | 顧客・取引先から預かったデータ | 受託案件の資料、預かった顧客の記録・ログ |
| `personal-data` | 個人を識別できる情報 | 学籍番号、学科、所属、連絡先、本人のメモ |

- 順序は `public` < `internal` < `confidential` < `customer-data` < `personal-data`。複数に当たるときは上位を採る
  (例: 学校から預かった生徒の名簿は `customer-data` かつ `personal-data` なので `personal-data`)。
- `undecided` (未判定) は `scan` の下書き (§6.1) と、ロックアウト中の既存列 (§5.4) にだけ現れる。登録時には拒否する。

区分の高さだけでは扱いが決まらないものに、印 (`tags`) を足す。

| 印 | 足す扱い |
|---|---|
| `location` | 位置情報。転送は Tailscale などの閉じた経路に限る (AIFormat `RULE_DATA_SCHEMA.md` §3)。`retention` に日数の上限を必須にする |
| `credential` | 認証情報・トークン・鍵。`storage: cernere_project` に置けない (Cernere の専用の保管を使う)。`personal-data` か `confidential` と組み合わせる |
| `child` | 子どものデータ。保護者の同意の経路 (MemoriaForChild など) を必須にする |

区分ごとの決まり (検査器と実行時の両方で強制する):

| 区分 | キャッシュ | ログ・エラー | 他サービスへの共有 (`data_sharing`) | AI のタスク (`dataClass`) |
|---|---|---|---|---|
| `public` / `internal` | 指定すれば可 | 出してよい | 管理者の許可で可 | 制限なし |
| `confidential` | 不可 (検査器が `cache.allowed: true` を拒否) | 出さない | 管理者の許可で可 | 組織契約のセッションだけ |
| `customer-data` | 不可 | 出さない | 預かり元の範囲だけ (管理者の許可で、預かり元の顧客に関わるサービスに限る) | 組織契約のセッションだけ |
| `personal-data` | 不可 | 出さない | 管理者の許可と本人の同意で可 | 組織契約のセッションだけ |

- 管理者は `schema_definition.data_classes_override` (管理者所有) で項目ごとの区分を **強める側にだけ** 上書きできる。
  弱める変更は CDS の改訂と承認 (§5) を通す。

### 4.4 既存の `user_data.columns` との関係

- `storage: cernere_project` の dataset の `fields` から、今の `user_data.columns` (列名は `<module>:<name>` の今の規則のまま) を生成する。
  `project_data_<slug>` の表と DDL の扱い (列は足すが消さない・論理削除) は変えない。
- 区分は `schema_definition.data_classes` (列名 → `{protection, cache}`) に保存する。DDL には出さない。

### 4.5 同意の宣言との関係

- `consent.permissions` の `user_data.module:<m>` の `purpose` と `visible_to` は、そのモジュールを含む dataset から生成する。
  サービスが別に手で書いた値と食い違えば登録を拒否する。
- 同意画面の項目ごとの説明に保護区分を添える (例: 「学籍番号 — 個人の属性。このサービスだけが読みます」)。

### 4.6 対象のリポジトリ (書式は全リポ、登録はつながるサービスだけ)

AIFormat の `RULE_DATA_SCHEMA.md` を CDS に揃え、**LUDIARS の全リポジトリ** が `cernere.data.yaml` を持つ (2026-12-21 の決定)。
Cernere への登録・承認・ロックアウトは、**Cernere につながるサービス** (managed project を持つもの) だけに掛ける。

ファイルの最上位に `registration` を必ず書く (既定値なし)。

| `registration` | 対象 | 登録・承認 (§5) | ロックアウト (§5.4) | 検査 (§6.2) | 公開のデータポリシー (§7.1) |
|---|---|---|---|---|---|
| `cernere` | managed project を持つサービス。`project:` (複数なら `projects:`) に project key を書く | する | 掛かる | 1〜4 の全て | 区分の約束に含まれる |
| `local` | Cernere につながらないリポ (ローカルアプリ・ゲーム・ツール・ライブラリ)。`project:` / `projects:` を書かない (書けば検査で落とす) | しない | 無し | 1〜3 と、下の「つながっていないこと」 | 含まれない。`render` で作った `spec/data/data-schema.md` を各リポが公開する |

- `local` のリポでも、保護区分・キャッシュ可否・種類・権威ソース・保存先・保持は同じ必須の欄で書く。語彙・検査器・`render` は同じ物を使う。
  端末に保存するデータ (ゲームのセーブなど) は `storage: device_local` で宣言する。
- `local` のリポは `storage: cernere_project` の項目を持てない (検査で落とす)。
- **つながっていないこと**: `scan` が Cernere の SDK・`update_schema`・project credentials の使用を見つけたのに `registration: local` なら、
  検査で落とす。つながるサービスが `local` と名乗って承認を逃れることを防ぐ。
- 後で Cernere につながるリポは、`registration: cernere` に変えて `project:` を足し、§5 の提案に回す。初回の判断はスコア 100 (§5.2) なので、
  必ず人が承認する。ファイルの書き直しは要らない。
- ライブラリ (Lapilli など、自分ではデータを持たないもの) は `registration: local` で `datasets: []` とし、「データを持たない」ことを宣言する。
  空のファイルを置くことで、宣言漏れと区別する。

## 5. 登録と承認

### 5.1 流れ

```
サービスの PR                     Cernere の管理画面                  サービスの起動
cernere.data.yaml を直す
  └ CI: cernere-schema check  ─┐
  └ CI: cernere-schema propose ─┼→ 提案 (内容 hash・差分・スコア) → 閾値以下は自動 / 超えたら管理者が承認・却下
                                │                                    │
                                └────────────────────────────── update_schema (CDS + hash)
                                                                   承認済みの hash なら即有効
```

- `cernere-schema propose` は、CDS の内容と内容 hash、リポジトリとコミットを Cernere に送り、**提案** として保存する。
  提案を送るのは Revisor で、**提案専用の資格情報** を 1 つだけ持つ (§12-5)。この資格情報は管理者所有の scope `schema.propose` だけを持ち、
  利用者のデータは読めない。漏れてもできるのは提案を出すことだけで、承認はできない (§5.2・§7)。
  - Cernere は「リポジトリ → project key」の対応表 (`managed_projects` に管理者所有の `source_repos`) を持ち、提案のリポジトリが
    CDS の `project.key` を名乗ってよいかを確かめる。他のリポジトリの名前での提案は断る。
  - 資格情報は Excubitor の Vault で Revisor にだけ紐付ける。サービスの project credential は Revisor に渡さない。
  - Cernere に届かないとき (AWS 側の障害など) は、CI は警告だけ出す。承認は起動時の `update_schema` の承認待ちで行う。
- 管理者は画面 (§7) で差分を見て承認・却下する。承認は内容 hash に紐づく。
- サービスは起動時に今までどおり `update_schema` を呼び、CDS と内容 hash を送る。
  - 承認済みの hash: そのまま有効にする (今の挙動と同じ速さ)。
  - 未承認の hash: §5.2 のスコアが自動承認の閾値以下なら自動で有効にし、承認の記録を「自動」として残す。
    閾値を超えれば **前の承認済みの版を有効なまま** にし、新しい項目の読み書きは `schema_pending_review` で断る。

### 5.2 差分のリスクスコア (Revisor の merge-risk と同じ方式)

Revisor の `merge-risk` (Revisor `spec/feature/merge-risk.md`) と同じ方式で採点する。

- **決定的**で、加点の要因をすべて列挙する。管理者は数字ではなく内訳を見て反対できる。内訳は差分の画面 (§7) に出す。
- 0〜100。帯は Revisor と同じ `low` ≤20 / `moderate` ≤45 / `high` ≤75 / `critical`。
- 自動承認の閾値 `autoApproveRiskThreshold` (0〜100、既定 15。Revisor の `autoMergeRiskThreshold` と同じ既定) **以下を自動承認** する。
  `autoApproveEnabled` は管理者の判断で既定を有効にした (§12-3)。
- 判定は **読み取り時** に行う。スコアは提案の登録時に保存し、閾値は保存しない。閾値を動かすと、再採点なしに承認待ちの一覧と
  自動承認の対象がすぐ変わる。

| 要因 | 点 |
|---|---|
| CDS の検査で弾く矛盾 (`credential` を `cernere_project` に置く、`confidential` 以上にキャッシュ可、など) | 100 (そもそも登録を拒否する) |
| `undecided` からの初回の判定 (移行) | 100 (区分を決める行為そのものなので必ず人が見る) |
| 保護区分を弱める変更 | 60/件 |
| `personal-data` / `customer-data` の項目の追加 | 30/件 (上限 60) |
| `confidential` の項目の追加 | 15/件 (上限 45) |
| 印 `location` / `credential` / `child` の追加 (項目の追加・既存項目への付与とも) | 20/件 (上限 40) |
| `visible_to` を広げる変更 | 30 (`public` へ広げるなら 45) |
| `cache.allowed` を `true` にする変更 | 25/件 |
| `storage` の変更 | 25/件 |
| `retention` を延ばす変更 | 15/件 (`indefinite` へは 30) |
| `max_ttl_sec` を延ばす変更 | 8/件 |
| `purpose` の文言の変更 (同意画面に出る) | 5/件 (上限 10) |
| `public` / `internal` で `cache.allowed: false` の項目の追加 | 2/件 (上限 6) |
| `description` の変更、項目の論理削除、区分を強める変更 | 0 |

- 既定の閾値 15 で自動承認になるのは、説明の変更・論理削除・区分を強める変更・キャッシュしない `public` / `internal` の項目の
  少しの追加・目的の小さな言い換えまで。個人データ・顧客データの追加、区分を弱める変更、公開範囲を広げる変更は必ず人が見る。
- `data_sharing` に関わる変更は今も管理者所有で、管理画面でだけ変える。採点の対象外。
- 採点の実装は Cernere に置く (TS 版と C++ 版で同じ fixture を通す)。要因の表を変えるときは、この節と実装を同じ PR で直す。
- 提案が Revisor の local PR から来た場合 (§5.1)、スコアと内訳を Revisor にも返す。Revisor 側で、閾値を超えた未承認の差分を
  マージリスクの要因として扱うかは Revisor の設計で決める。

### 5.3 保存する表 (migration で足す)

| 表 | 中身 |
|---|---|
| `data_schema_versions` | project key・版番号・内容 hash・CDS 本文 (JSONB)・出どころ (リポジトリ・コミット)・状態 (proposed / approved / rejected / active / superseded)・作成日時 |
| `data_schema_reviews` | 版・判断 (approve / reject / auto)・判断した人 (Cernere の利用者 ID、自動なら null)・理由・日時。追記のみ。自動承認のときは判定に使った閾値も残す |

`managed_projects.schema_definition` には、有効な版から生成した `user_data`・`data_classes`・`consent` を今までどおり保存する
(読む側の経路を変えないため)。

### 5.4 ロックアウト (承認済みの CDS に載っていないデータ)

施行 (§10 の S3 の配備) の時点で、承認済みの CDS に載っていない既存のデータを **すべてロックアウト** する。猶予期間は置かない (§12-6)。
施行の時点では承認済みの CDS がまだ無いので、Cernere が預かる各サービスのデータ (`project_data_<slug>` の全列) はいったんすべてロックされる。

| | 扱い |
|---|---|
| 止めるもの | サービスからの読み書き。`get_user_data`・`list_user_data`・`set_user_data`・利用者を列挙する検索・`data_sharing` 経由の読み書きは、ロック中の列について `schema_undeclared` で断る。ロック中の列にはキャッシュの指示 (§8) も付けない |
| 止めないもの | 本人の権利。アカウントの削除 (行ごと消える)・データの削除の依頼・同意の取り消し (opt-out) はロック中でも効く。Cernere 自身のデータ (profile・identity claim など) はロックの対象外 |
| データ | 消さない。列も残す (migration の `DROP` 禁止と同じ)。ロックは読み書きの口で止めるだけ |
| 解除 | その列を含む CDS が承認されて有効になった時点で、その列だけ外れる。`undecided` からの初回の判定はスコア 100 (§5.2) なので必ず人が承認する |
| 見え方 | 管理画面の一覧に、プロジェクトごとのロック中の列の数を出す。サービスにはエラーの `code` と、どの列がロック中かを返す |

- 施行の時点で、Cernere 経由のデータの読み書きは、利用サービス (Actio・Schedula・GLAB・Cocoiru・Imperativus ほか) の CDS が承認されるまで止まる。
  これは受け入れたうえでの決定 (§12-6)。止まる時間を短くするため、`scan` などの道具 (S2) を先に出し、各サービスが CDS の下書きと区分を
  施行の前に用意して、施行の直後に `propose_schema` で出せるようにする。
- サービス自前 DB (`storage: service_db`) など、Cernere が口を持たない保存先は、Cernere では止められない。そこは CI の検査 (§6.2 の宣言漏れ)
  で止め、Horreum が関所になった DB では Horreum が CDS に無い表・列の読み書きを断る (Horreum の設計 v0.4)。

## 6. 自動化

### 6.1 下書きの生成 (`cernere-schema scan`)

コードから dataset と項目を集めて、CDS の下書きを作る。区分は `undecided` にし、候補を注記で添える。

| 入力 | 取り出すもの |
|---|---|
| `migrations/*.sql` (PostgreSQL) | `CREATE TABLE` / `ALTER TABLE ADD COLUMN` から表と列と型。構文木で読む (C++ 版は Horreum と同じ libpg_query、TS 版は `pg-query-parser` 相当の同じ文法) |
| Drizzle の schema (`*.ts`) | 表と列と型 |
| モジュールの manifest (`userData`、Actio・Schedula) | `cernere_project` の項目 |
| 既存の `update_schema` の送信内容 | `cernere_project` の項目 |
| `spec/data/data-schema.md` / `spec/data-schema.md` (AIFormat の手書きの表) | 種類・権威ソース・保存先・保護要否 |
| Praeforma のデータ設計 (書き出し) | `personalData`・`protection`・論理保存先 |

区分の候補 (判断は人がする。候補だけでは `undecided` を外さない):

| 手がかり | 候補 |
|---|---|
| 列名に `email` / `phone` / `tel` / `address` / `birth` / `name` / `student_id` | `personal-data` |
| 列名に `lat` / `lng` / `latitude` / `location` / `gps` | `personal-data` + 印 `location` |
| 列名に `token` / `secret` / `password` / `key` (`_id` で終わるものを除く) | 印 `credential` (区分は `confidential` 以上) |
| 列名に `customer` / `client` / `tenant`、受託案件のリポジトリ | `customer-data` |
| 型が `json` / 自由記述の `text` (`note` / `memo` / `body` / `content`) | `confidential` |
| 手書きの表で保護要否が「要」 | `confidential` 以上 |

### 6.2 CI の検査 (`cernere-schema check`)

各サービスの CI (Revisor の検査) で次を落とす。

1. CDS が JSON Schema に合わない。`undecided` が残っている。
2. **食い違い**: `scan` で見つかった永続の表・列が CDS に無い (宣言漏れ)、または CDS にあってコードに無い。
3. 保護区分とキャッシュ指定の矛盾 (§4.3 の表)。
4. 自動承認の閾値を超え、まだ承認されていない差分がある (Cernere に問い合わせて分かる場合だけ。Cernere に届かない CI では警告に留める)。
   `registration: local` のリポではこの項目を調べない (Cernere に問い合わせない)。代わりに §4.6 の「つながっていないこと」を調べる。

### 6.3 仕様書の生成 (`cernere-schema render`)

CDS から AIFormat の表 (`spec/data/data-schema.md`。AIFormat の `FORMAT_SPEC.md` の `data/`) と、管理画面と同じ見た目の Markdown を生成する。手書きの表と CDS の二重管理をやめる。

## 7. 管理者の画面

`frontend/src/pages/admin/` に「データスキーマ」を足す (system admin だけ)。

| 画面 | 中身 |
|---|---|
| 一覧 | サービスごとに 有効な版・提案中の版・未判定の項目数・閾値を超えた未承認の差分 (スコアと帯)・CI の食い違いの有無 |
| サービスの詳細 | dataset ごとの項目の表。保護区分・キャッシュ・保存先・保持・`visible_to`・共有先 (`data_sharing`) を色の付いた札で出す。「個人データだけ」「キャッシュ可だけ」で絞れる |
| 差分 | 2 つの版の比較。足した・消した・区分が変わった項目を並べ、リスクスコアと加点の内訳 (§5.2) を出し、点の高い差分を赤で先頭に出す。承認 / 却下 (理由必須) |
| データの地図 | 全サービス横断で「どの個人データがどこにあるか」。保護区分 × 保存先の表と、`data_sharing` の矢印。区分ごとの項目数 |
| 履歴 | 版と判断 (人・自動) の記録。自動承認は判定に使った閾値も出す |
| 設定 | 自動承認の有効・無効と閾値 (`autoApproveRiskThreshold`)。変えると承認待ちの一覧がすぐ並び替わる (§5.2) |

API (管理者だけ、HTTP。既存の admin の口と同じ認可):

| メソッド | パス | 内容 |
|---|---|---|
| GET | `/api/admin/data-schemas` | 一覧 |
| GET | `/api/admin/data-schemas/:projectKey` | 有効な版と提案中の版 |
| GET | `/api/admin/data-schemas/:projectKey/diff?from=&to=` | 差分とリスクスコアの内訳 |
| POST | `/api/admin/data-schemas/:projectKey/versions/:version/approve` / `reject` | 承認 / 却下 (理由)。人だけ: パスキーの使い捨て証明 (action proof) を求める。CI・AI の資格情報では呼べない |
| GET / PUT | `/api/admin/data-schemas/settings` | 自動承認の設定 |
| GET | `/api/admin/data-map` | 横断の地図 |

サービスの口 (project credential): `managed_project.propose_schema` (§5.1)、`managed_project.update_schema` に `cds` と `content_hash` を足す。

### 7.1 公開のデータポリシー

保護区分 (§4.3) の定義と扱いは、**公開情報** として誰でも読める形で出す (2026-12-20 の決定)。顧客データ (`customer-data`) を
区分に持つことも、ここに書く。

- 置き場所: Cernere の frontend に、ログイン無しで開ける `/data-policy` を足す。同意画面 (サービスの初回ログイン)・ログイン画面の
  足元・`/data-optout` からリンクする。
- 書くこと:
  1. 5 つの保護区分 (`public` / `internal` / `confidential` / `customer-data` / `personal-data`) の定義と例。
     顧客データは「顧客・取引先から預かったデータ」で、預かり元の範囲を超えて共有しないこと。
  2. 印 (`location` / `credential` / `child`) と、それぞれに足す扱い。
  3. 区分ごとの扱い (§4.3 の表): キャッシュ・ログ・他サービスへの共有・AI の処理への渡し方。
  4. 個人データの正本は Cernere で、各サービスは区分を宣言したうえでだけデータを持つこと。宣言は管理者が確かめること (§5)。
  5. 利用者ができること: 同意の取り消し (opt-out)・データの削除の依頼・どのサービスが何を読むかの確認 (`/access` の権限画面)。
- 出さないこと: サービスごとの具体的な列・表の名前、内部のホスト名・ポート・経路、承認の閾値の値。ポリシーは区分と扱いの約束だけを書き、
  個々のサービスの構成は出さない。
- 正本を 1 つにする: 区分の定義と扱いの表は、検査器 (`@ludiars/cernere-schema`) と同じ定義モジュールから生成して表示する。
  文章で書き写さないので、区分を変えるとポリシーの表も同じ PR で変わる。前文などの文章は frontend に置く。
- 版: ポリシーには版と改訂日を出す。区分や扱いを変えたら版を上げ、改訂履歴を同じページに残す。

## 8. 実行時の使い方 (キャッシュの指示)

- `get_user_data` / `list_user_data` / `data_sharing` の読み取りの応答に、列ごとのキャッシュの指示を付ける。

```json
{ "data": { "curriculum:major": "情報", "curriculum:theme": "dark" },
  "cache": { "curriculum:theme": { "max_ttl_sec": 600 } } }
```

  `cache` に載っていない列はキャッシュ不可。profile・identity claim・OAuth トークン・Volputas の回答には付けない (§3-4)。
- 権限の状態 (`get_user_permissions` の granted / denied / undecided) は、データを絞る判定に要るので、
  短い寿命 (既定 60 秒) でのキャッシュを許す。opt-out・同意・スキーマ・資格情報の失効は、Cernere から変更通知として押す。
  押しが届かない間は寿命で切れる。
- 変更通知は `user-data-cache.ts` の無効化の箇所 (`setUserData`・`setModuleOptout`・`deleteUserColumns`) と、
  同意・opt-out・スキーマの有効化から出す。届け先は、サービスとして登録した Horreum (下記) など、購読を許されたサービス。
- Horreum は Cernere の managed project `horreum` として登録し、他のサービスの代わりに読む権限を管理者所有の
  `service_scopes` (例 `cernere.delegate.read`) で与える。Horreum の機密列 (Horreum 設計 4.6) は CDS の保護区分から決める。
  Horreum 側の設計は Horreum の設計 v0.4 第 12 章に書いた。
- Horreum の代理読み取りのために、Cernere に次の受け口を足す (Horreum 設計 12.12、段 S5):
  - 代理の読み取り: `get_user_data` / `list_user_data` / `get_user_permissions` を `horreum` が「サービス X の代理」として呼べる。
    `cernere.delegate.read` とサービス X の「Horreum 経由を許す」の両方を確かめ、サービス X として権限を判定する
  - まとめ読み (複数の利用者・複数の列を 1 回で)
  - managed project の管理者所有の設定に「Horreum 経由の読み取りを許す」を足す (`admin-owned-fields.ts`)
  - 変更通知に単調に増える番号を付ける (Horreum は番号の飛びで全て捨てる)。公開鍵の入れ替え・資格情報の失効も通知する
  - project token の検証用の公開鍵と鍵 ID の配布
  - 承認済みの CDS (データの地図) を `horreum` が読める口 (`service_db` の機密列とロックアウトに使う)
  - Horreum が送る列ごとの読まれた件数 (値・利用者 ID を含まない) を受け、データの地図に出す

## 9. C++ 版 (native)

- 検査器は JSON Schema を正本にし、TS 版と C++ 版で同じ fixture (正常・各種の誤り・差分のリスクスコアと内訳) を通す。
- C++ 版の `update_schema` / `propose_schema` と応答のキャッシュの指示は、段階 3 以降 (PORTING.md §5) の `/ws/project` の移植に含める。

## 10. 段階

| 段 | 内容 |
|---|---|
| S1 | CDS の JSON Schema・TS の型と検査器 (`@ludiars/cernere-schema`)・保護区分とキャッシュの矛盾検査・fixture・公開のデータポリシー (§7.1) |
| S2 | `scan` / `check` / `render` の CLI、各サービスの CI への組み込み手順、Praeforma の書き出しの取り込み。各サービスはここで CDS の下書きを作り、区分を埋めておく (ロックアウトの前に用意できるようにする)。AIFormat の `RULE_DATA_SCHEMA.md` を CDS に揃え、Cernere につながらないリポも `registration: local` の CDS を置く (§4.6、ロックアウトは無い) |
| S3 | **施行 (ロックアウトの開始)**。次を 1 回の配備で出す: `data_schema_versions` / `data_schema_reviews` の migration、`update_schema` が CDS だけを受ける (従来形式は拒否)、`data_classes` の保存、既存列のロックアウト (§5.4)、`propose_schema`・差分のリスクスコア (§5.2)・自動承認と設定・承認 / 却下、管理画面 (一覧・詳細・差分・履歴・データの地図・設定) |
| S4 | 利用サービス (Actio・Schedula・GLAB・Cocoiru・Imperativus ほか) の CDS の登録と承認 (各リポの PR)。承認された版からロックが外れる |
| S5 | 応答のキャッシュの指示・権限の状態の寿命・変更通知・Horreum を代わりに読む主体として登録する scope |

## 11. 人の判断が要ること (残り)

無し (4 は 2026-12-21 に決めた。§12)。

## 12. 決めたこと

| 日付 | 決定 |
|---|---|
| 2026-12-20 | 1. CDS は定義・区分・権限の正本を Cernere が持つ形でよい。データスキーマ (CDS のファイル) とデータ自体は各サービスが持つ |
| 2026-12-20 | 2. 保護区分は Concordia の `dataClass` と同じ 5 段階 (`customer-data` を含む) と、印 `location` / `credential` / `child` にする (§4.3)。区分の定義と扱いは公開のデータポリシーに公開情報として書く (§7.1) |
| 2026-12-20 | 3. 差分の承認は B (閾値以下は自動、超えたら人)。線引きは Revisor の merge-risk と同じスコアの方式 (§5.2) にする。承認者は当面 system admin だけ。承認は人だけ (パスキーの使い捨て証明) |
| 2026-12-21 | 4. AIFormat の `RULE_DATA_SCHEMA.md` を CDS に揃える。書式 (`cernere.data.yaml` を正本、`spec/data/data-schema.md` は生成物) は LUDIARS の全リポ、Cernere への登録・承認・ロックアウトは Cernere につながるサービスだけ (§4.6)。AIFormat 側は別の PR |
| 2026-12-20 | 5. CI から提案を送る資格情報は (b) Revisor に提案専用の資格情報を 1 つ持たせる (§5.1)。リポジトリごとにリスクが変わる場面が無いので、リポジトリごとの資格情報は持たない |
| 2026-12-20 | 6. 施行に猶予は置かない。施行 (S3 の配備) の時点で、承認済みの CDS に載っていない既存のデータをすべてロックアウトする (§5.4) |
