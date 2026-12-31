#!/bin/sh
# 作ったコンテナだけで、画面が配れることを確かめる。Node は使わない (コンテナの中にも無い)。
# 使い捨ての Postgres と Redis を立て、終わったら消す。鍵はどれも、ここだけで使う作り物。
# 使い方: sh native/deploy/check-screens.sh <image>
set -eu
image=${1:?image}
api=${CHECK_API_PORT:-28086} web=${CHECK_WEB_PORT:-25173} pg=${CHECK_PG_PORT:-25432} redis=${CHECK_REDIS_PORT:-26379}
prefix=cernere-screens-$$
work=$(mktemp -d)
finish() {
  status=$?
  [ "$status" -eq 0 ] || docker logs "$prefix" 2>&1 | tail -n 30 >&2 || true
  docker rm -f "$prefix" "$prefix-pg" "$prefix-redis" >/dev/null 2>&1 || true
  rm -rf "$work"
  exit "$status"
}
trap finish EXIT INT TERM

if docker run --rm --entrypoint sh "$image" -c 'command -v node || command -v npm'; then
  echo 'the container must not hold Node' >&2
  exit 1
fi
docker run -d --name "$prefix-pg" -p "127.0.0.1:$pg:5432" -e POSTGRES_USER=cernere -e POSTGRES_PASSWORD=check -e POSTGRES_DB=cernere postgres:17-alpine >/dev/null
docker run -d --name "$prefix-redis" -p "127.0.0.1:$redis:6379" redis:7-alpine >/dev/null
tries=0
until docker exec "$prefix-pg" pg_isready -h 127.0.0.1 -U cernere >/dev/null 2>&1; do
  tries=$((tries + 1))
  [ "$tries" -lt 60 ] || { echo 'postgres did not start' >&2; exit 1; }
  sleep 1
done
docker run -d --name "$prefix" --network host --read-only --cap-drop ALL --security-opt no-new-privileges --tmpfs /app/logs:mode=1777 \
  -e DATABASE_URL="postgres://cernere:check@127.0.0.1:$pg/cernere" -e REDIS_URL="redis://127.0.0.1:$redis" -e JWT_SECRET=check -e CERNERE_MIGRATIONS_SKIP=glab \
  -e LISTEN_HOST=127.0.0.1 -e LISTEN_PORT="$api" -e CERNERE_WEB_PORT="$web" -e FRONTEND_URL="http://localhost:$web" \
  "$image" sh -c 'cernere-migrate /app/migrations && exec cernere-server' >/dev/null
site=http://127.0.0.1:$web
curl -sS --retry 60 --retry-delay 1 --retry-all-errors -o "$work/login" "$site/login"
grep -q 'ログイン - Cernere' "$work/login"
# 画面が指す CSS と script が、そのとおりに届く。
grep -oE '/assets/[0-9a-f]+/(css|js)/[a-z.-]+' "$work/login" | sort -u >"$work/files"
[ "$(wc -l <"$work/files")" -eq 2 ]
while read -r file; do curl -fsS -o /dev/null "$site$file"; done <"$work/files"
code() { curl -sS -o /dev/null -w '%{http_code}' "$@"; }
[ "$(code -X POST "$site/screen/")" = 401 ]
[ "$(code "$site/api/auth/me")" = 401 ]
[ "$(code "$site/api/health")" = 404 ]
[ "$(code "http://127.0.0.1:$api/api/health")" = 200 ]
echo "ok: $image serves the screens without Node"
