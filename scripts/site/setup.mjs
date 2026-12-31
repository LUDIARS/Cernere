// Excubitor の拠点導入 (bootstrap) が呼ぶ入口。引数なし・非対話。
// Cernere はコンテナで動くので、入れる依存もビルドも無い。使うコンテナが読み込んであることだけを見る
// (取り方は native/deploy/CUTOVER.md)。migration は起動のときに cernere-container.sh が流す。
// Excubitor は入口を Node で起動する (Excubitor spec/feature/service-bootstrap.md) ので、この拡張子を残している。
import { spawnSync } from "node:child_process";

const image = process.env.CERNERE_IMAGE;
if (!image) {
  console.error("[site-setup] CERNERE_IMAGE が無い (拠点の設定で渡す)");
  process.exit(1);
}
const { status } = spawnSync(process.env.CERNERE_DOCKER || "docker", ["image", "inspect", "--format", "{{.Id}}", image], { stdio: "inherit" });
process.exit(status ?? 1);
