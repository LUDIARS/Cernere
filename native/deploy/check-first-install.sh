#!/bin/sh
# 空の DB から、起動の鍵を初めて作るとき (FIRST_INSTALL.md) の動きを、作ったコンテナで確かめる。Node は使わない。
# 使い捨ての Postgres と Redis、ここで作る鍵と利用者だけを使う。応答・鍵・SQL は画面に出さない。
# 使い方: sh native/deploy/check-first-install.sh <image>
set -eu
image=${1:?image}
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
port=${CHECK_API_PORT:-28186} pg=${CHECK_PG_PORT:-25532} redis=${CHECK_REDIS_PORT:-26479}
prefix=cernere-fresh-$$
work=$(mktemp -d)
keys=$work/keys file=$work/keys/cernere-root-v1 output=$work/output
step=start server=
finish() {
  status=$?
  trap - EXIT INT TERM
  if [ -n "$server" ]; then
    kill "$server" 2>/dev/null || true
    wait "$server" 2>/dev/null || true
  fi
  [ "$status" -eq 0 ] || echo "failed: $step" >&2
  docker rm -f "$prefix-pg" "$prefix-redis" >/dev/null 2>&1 || true
  rm -rf "$work"
  exit "$status"
}
trap finish EXIT
trap 'exit 1' INT TERM

hex() { od -An -v -tx1 | tr -d ' \n'; }
bytes() { openssl rand "$1"; }
b64url() { openssl base64 -A | tr '+/' '-_' | tr -d '='; }
sha() { openssl dgst -sha256 -binary; }
sql() { docker exec -i "$prefix-pg" psql -U cernere -d cernere -v ON_ERROR_STOP=1 -qtA >/dev/null; }

password=$(bytes 12 | hex) redis_password=$(bytes 12 | hex)
docker run -d --name "$prefix-pg" -p "127.0.0.1:$pg:5432" -e POSTGRES_USER=cernere -e POSTGRES_PASSWORD="$password" -e POSTGRES_DB=cernere postgres:17-alpine >/dev/null
docker run -d --name "$prefix-redis" -p "127.0.0.1:$redis:6379" redis:7-alpine redis-server --requirepass "$redis_password" >/dev/null
tries=0
until docker exec "$prefix-pg" pg_isready -h 127.0.0.1 -U cernere >/dev/null 2>&1; do
  tries=$((tries + 1))
  [ "$tries" -lt 60 ] || { echo 'postgres did not start' >&2; exit 1; }
  sleep 1
done
mkdir -m 700 "$keys"
: >"$output"

origin=https://id.example.test
backend=http://127.0.0.1:$port
number=0
# この shell を、本番と同じ起動の道具に置き換える。使い方: become <動作> [足す設定...]
become() {
  action=$1
  shift
  exec env -i PATH="$PATH" HOME="${HOME:-/}" LISTEN_HOST=127.0.0.1 LISTEN_PORT="$port" CERNERE_ENV=production CERNERE_MIGRATIONS_SKIP=glab \
    DATABASE_URL="postgres://cernere:$password@127.0.0.1:$pg/cernere" REDIS_URL="redis://:$redis_password@127.0.0.1:$redis" \
    FRONTEND_URL="$origin" CERNERE_PUBLIC_URL="$origin" WEBAUTHN_RP_ID=id.example.test WEBAUTHN_ORIGINS="$origin" \
    CERNERE_DEVICE_SESSIONS_ENABLED=true CERNERE_KEY_MODE=local CERNERE_KEY_DIR="$keys" LOG_DIR="$work/logs" \
    CERNERE_IMAGE="$image" CERNERE_CONTAINER_NAME="$prefix-$number" "$@" sh "$here/cernere-container.sh" "$action" >>"$output" 2>&1
}
accepts() { step=$1 number=$((number + 1)); shift; (become "$@"); }
refuses() {
  step=$1 number=$((number + 1))
  shift
  if (become "$@"); then exit 1; fi
}

refuses 'a check before the key exists' check
refuses 'mixing with a key from the environment' migrate JWT_SECRET="$(bytes 32 | hex)"
step='nothing is written when refused'
[ ! -e "$file" ]
step='two at the same time'
number=$((number + 1)); (become migrate) & first=$!
number=$((number + 1)); (become migrate) & second=$!
wait "$first"
wait "$second"
[ "$(stat -c %a:%s "$file")" = 600:64 ]
cp "$file" "$work/saved"
unchanged() { cmp -s "$file" "$work/saved"; }
accepts 'a check after the key exists' check
unchanged
echo 'ok first install: one key from two starts, a check that writes nothing, no mixed key sources'

# 作り物の利用者と、そのパスキー (Ed25519)。
openssl genpkey -algorithm ed25519 -out "$work/passkey" 2>/dev/null
public=$(openssl pkey -in "$work/passkey" -pubout -outform DER | tail -c 32 | hex)
user=$(cat /proc/sys/kernel/random/uuid) credential=$(bytes 32 | b64url)
step='a made-up person'
sql <<SQL
INSERT INTO users (id, login, display_name, role, access_status) VALUES ('$user', 'fixture', 'Fixture', 'general', 'active');
INSERT INTO passkeys (id, user_id, credential_id, public_key) VALUES (gen_random_uuid(), '$user', '$credential', '\\xa4010103272006215820$public');
SQL

# ask <経路> [本文のファイル] [token]: 200 でなければ失敗。答えは $work/answer に入る。
ask() {
  set -- "$1" "${2:-}" "${3:-}"
  : >"$work/headers"
  [ -z "$3" ] || printf 'Authorization: Bearer %s\n' "$3" >"$work/headers"
  if [ -n "$2" ]; then set -- "$1" --data-binary "@$2"; else set -- "$1"; fi
  path=$1
  shift
  code=$(curl -sS -m 5 -o "$work/answer" -w '%{http_code}' -H "Origin: $origin" -H 'Content-Type: application/json' -H "@$work/headers" "$@" "$backend$path")
  [ "$code" = 200 ]
}
value() { jq -er "$1" "$work/answer"; }
login() { # login <パスキーの使用回数>: access と refresh に入れる
  echo '{}' >"$work/body"
  ask /api/auth/passkey/login-begin "$work/body"
  owner=$(value .challengeOwner)
  jq -cj --arg origin "$origin" '{type: "webauthn.get", challenge: .options.challenge, origin: $origin, crossOrigin: false}' "$work/answer" >"$work/client"
  { printf id.example.test | sha; printf '\035\000\000\000'; printf "\\$(printf %03o "$1")"; } >"$work/auth"
  { cat "$work/auth"; sha <"$work/client"; } >"$work/signed"
  openssl pkeyutl -sign -rawin -inkey "$work/passkey" -in "$work/signed" -out "$work/signature"
  jq -cn --arg owner "$owner" --arg id "$credential" --arg client "$(b64url <"$work/client")" --arg auth "$(b64url <"$work/auth")" --arg signature "$(b64url <"$work/signature")" \
    '{challengeOwner: $owner, response: {id: $id, rawId: $id, type: "public-key", clientExtensionResults: {},
      response: {clientDataJSON: $client, authenticatorData: $auth, signature: $signature}}}' >"$work/body"
  ask /api/auth/passkey/login-finish "$work/body"
  access=$(value .accessToken) refresh=$(value .refreshToken)
}
published() { # 公開している鍵
  ask /.well-known/openid-configuration
  jwks=$(value .jwks_uri)
  ask "/${jwks#*://*/}"
  jq -S . "$work/answer"
  ask /.well-known/cernere-public-key
  jq -S . "$work/answer"
}

for turn in 1 2; do
  step="start $turn" number=$((number + 1))
  (become serve) &
  server=$!
  tries=0
  until curl -fsS -m 2 -o /dev/null "$backend/health" 2>/dev/null; do
    tries=$((tries + 1))
    [ "$tries" -lt 300 ] && kill -0 "$server" 2>/dev/null || exit 1
    sleep 0.1
  done
  step="published keys $turn"
  published >"$work/published-$turn"
  if [ "$turn" = 2 ]; then
    cmp -s "$work/published-1" "$work/published-2"
    step='the session from before the restart'
    ask /api/auth/me '' "$access"
    jq -cn --arg refresh "$refresh" '{refreshToken: $refresh}' >"$work/body"
    ask /api/auth/refresh "$work/body"
    ask /api/auth/me '' "$(value .accessToken)"
  fi
  step="passkey login $turn"
  login "$turn"
  ask /api/auth/me '' "$access"
  step="stop $turn"
  kill "$server"
  wait "$server"
  server=
done
unchanged
echo 'ok first install: restart, passkey, access and refresh, the same published keys'

chmod 644 "$file"
refuses 'a key others can read' check
chmod 600 "$file"
mv "$file" "$file.saved"
refuses 'a missing key' migrate
step='a missing key is not made again'
[ ! -e "$file" ]
ln -s "$file.saved" "$file"
refuses 'a link in place of the key' check
rm "$file"
bytes 1 >"$work/short"
bytes 64 >"$work/noise"
{ bytes 32 >"$work/root"; cat "$work/root"; sha <"$work/root"; } >"$work/foreign"
for kind in short noise foreign; do
  cp "$work/$kind" "$file"
  chmod 600 "$file"
  refuses "migrate with a $kind key" migrate
  refuses "check with a $kind key" check
  step="the $kind key is left as it was"
  cmp -s "$file" "$work/$kind"
done
mv "$file.saved" "$file"
accepts 'the key is back' check
echo "INSERT INTO user_recovery_codes (id, user_id, secret_digest, key_id, generation) VALUES ('fixture-id', '$user', 'unused', 'unrelated', 0)" | sql
refuses 'a recovery code from another key' check
echo 'UPDATE user_recovery_codes SET revoked_at = now()' | sql
accepts 'the other key is no longer used' check
echo 'UPDATE oidc_signing_keys SET is_current = false WHERE is_current' | sql
refuses 'check without a signing key' check
refuses 'migrate without a signing key' migrate
unchanged

step='a secret in the output'
root=$work/saved-root
head -c 32 "$work/saved" >"$root"
printf '%s\n' "$(hex <"$root")" "$(openssl base64 -A <"$root")" "$access" "$refresh" 'PRIVATE KEY' "$password" "$redis_password" >"$work/secrets"
if grep -qF -f "$work/secrets" "$output"; then exit 1; fi
echo 'ok first install: missing, permissions, link, damage, another root, missing signing key, and nothing secret in the output'
