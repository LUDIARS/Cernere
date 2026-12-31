#!/bin/sh
# ブラウザで人の手順をなぞる試験を、まとめて走らせる。サーバは、公開のときと同じ https のアドレスで起動し、ブラウザの要求は試験が届ける。
#   CR_JOURNEY_DATABASE_URL  試験専用の DB (migration はここで当てる)
#   CR_JOURNEY_REDIS_URL     試験専用の Redis の DB
#   CR_BROWSER               ブラウザ。無ければ、いつもの置き場所
# 使い方: sh native/tests/journeys.sh <build の場所> [試験の名前の一部]
# CR_JOURNEY_SUITES で、走らせる組 (login_journeys screen_journeys) を選べる。
# 鍵は、どれもここだけで使う作り物。
set -eu
build=$(cd "${1:?build directory}" && pwd)
only=${2:-}
here=$(cd "$(dirname "$0")" && pwd)
: "${CR_JOURNEY_DATABASE_URL:?}" "${CR_JOURNEY_REDIS_URL:?}"
work=$(mktemp -d)
api_port=${CR_JOURNEY_API_PORT:-18187} web_port=${CR_JOURNEY_WEB_PORT:-15274}
export CR_JOURNEY_SITE=https://id.example.test CR_JOURNEY_BACKEND=http://127.0.0.1:$web_port
export CR_JOURNEY_OWNER=00000000-0000-4000-8000-0000000000c1 CR_JOURNEY_ORGANIZATION=00000000-0000-4000-8000-0000000000c2 CR_JOURNEY_RECEIVER=https://127.0.0.1:9443
public_key=ebVWLo/mVPlAeLES6KmLp5AfhTrmlb7X4OORC60ElmQ=

cd "$here/.."
# この shell を、設定を渡したコマンドに置き換える (止めるときに、そのまま届く)。
become() {
	exec env DATABASE_URL="$CR_JOURNEY_DATABASE_URL" REDIS_URL="$CR_JOURNEY_REDIS_URL" LISTEN_HOST=127.0.0.1 LISTEN_PORT="$api_port" \
		CERNERE_WEB_PORT="$web_port" CERNERE_OWNER_RECEIVER="$CR_JOURNEY_RECEIVER" CERNERE_TRUSTED_PROXIES=127.0.0.1,::1 \
		FRONTEND_URL="$CR_JOURNEY_SITE" CERNERE_PUBLIC_URL="$CR_JOURNEY_SITE" WEBAUTHN_ORIGINS="$CR_JOURNEY_SITE" WEBAUTHN_RP_ID=id.example.test \
		JWT_SECRET=journey-jwt-secret CERNERE_DEVICE_SESSIONS_ENABLED=true CERNERE_MIGRATIONS_SKIP=glab \
		CERNERE_AUTH_SESSION_KEY=BwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwc CERNERE_AUTH_SESSION_KEY_ID=journey \
		CERNERE_SECRET_KEY=1111111111111111111111111111111111111111111111111111111111111111 \
		CERNERE_RECOVERY_CODE_KEY=Ixafo6D7gPxS5D1BzC7ZpjamkHw-QWcWWgdLk9H46ro CERNERE_RECOVERY_CODE_KEY_ID=journey \
		CERNERE_PASETO_SECRET_KEY=AQIDBAUGBwgJCgsMDQ4PEBESExQVFhcYGRobHB0eHyA= CERNERE_PASETO_PUBLIC_KEY=$public_key \
		CERNERE_EX_SETTINGS_OWNER_ID=$CR_JOURNEY_OWNER CERNERE_EX_SETTINGS_ORG_ID=$CR_JOURNEY_ORGANIZATION CERNERE_GLAB_ORGANIZATION_ID=$CR_JOURNEY_ORGANIZATION \
		CERNERE_EX_SETTINGS_PIN="{\"site\":\"journey-site\",\"kid\":\"v1\",\"public_key\":\"$public_key\"}" \
		VESTIGIUM_DIR="$work/vestigium" "$@"
}
(become "$build/bin/cernere-migrate" "$here/../../migrations") >"$work/server.log" 2>&1 || {
	cat "$work/server.log" >&2
	exit 1
}
become "$build/bin/cernere-server" >"$work/server.log" 2>&1 &
server=$!
finish() {
	status=$?
	kill "$server" 2>/dev/null || true
	wait "$server" 2>/dev/null || true
	[ "$status" -eq 0 ] || tail -n 30 "$work/server.log" >&2
	rm -rf "$work"
	exit "$status"
}
trap finish EXIT INT TERM
tries=0
until grep -q 'browser on' "$work/server.log"; do
	tries=$((tries + 1))
	if [ "$tries" -gt 100 ] || ! kill -0 "$server" 2>/dev/null; then
		echo 'the server did not start' >&2
		exit 1
	fi
	sleep 0.2
done
failed=0
for suite in ${CR_JOURNEY_SUITES:-login_journeys screen_journeys}; do
	"$build/${suite}_tests" ${only:+"$only"} || failed=1
done
exit "$failed"
