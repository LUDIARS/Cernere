#!/bin/sh
# C++ 版の Cernere をコンテナで動かす。Excubitor が起動する 1 つのプロセスとして振る舞う (前面で動き、SIGTERM で止まる)。
#
#   CERNERE_IMAGE=<image の ID か digest> sh native/deploy/cernere-container.sh serve    migration を流してから起動する
#   CERNERE_IMAGE=... sh native/deploy/cernere-container.sh check                       設定の点検だけ (DB にも Redis にも書かず、要求も受けない)
#   CERNERE_IMAGE=... sh native/deploy/cernere-container.sh migrate                     migration だけ
#   CERNERE_IMAGE=... sh native/deploy/cernere-container.sh admin <cernere-admin の引数>
#
# - 設定は呼び出し元の環境変数から、下の一覧の名前だけを渡す。値は引数に出さない (ps で読めない)。
# - Postgres / Redis は同じ機械の loopback なので、ネットワークはホストのものを使う。
# - CERNERE_SMTP_HOST は使わない。check が、SES へ移し忘れた設定を知らせるために見る。
# - 呼び出した利用者の権限で動き、書けるのは記録のフォルダだけ。CERNERE_SERVICE_LINK_KEY があるときは、
#   同じ機械のサービスとつなぐ口のフォルダも書ける。場所はコンテナの外のサービスが探す所と同じで、
#   XDG_RUNTIME_DIR があればその下の celeritas、無ければ /tmp/celeritas-<uid>。
set -eu

NAMES="
NODE_ENV APP_ENV CERNERE_ENV APP_NAME EXCUBITOR_SERVICE_VERSION CERNERE_VERSION LOG_AUTH_FILE
LISTEN_HOST LISTEN_PORT FRONTEND_URL CERNERE_PUBLIC_URL CERNERE_TRUSTED_PROXIES
DATABASE_URL REDIS_URL REDIS_DB CERNERE_MIGRATIONS_SKIP
JWT_SECRET CERNERE_SECRET_KEY CERNERE_KEY_MODE CERNERE_KEY_DIR
CERNERE_PASETO_KID CERNERE_PASETO_SECRET_KEY CERNERE_PASETO_PUBLIC_KEY CERNERE_PASETO_PREVIOUS_PUBLIC_KEYS
CERNERE_OIDC_MODE CERNERE_OIDC_ISSUER CERNERE_OIDC_KID CERNERE_OIDC_PRIVATE_KEY CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS CERNERE_MCP_DCR_ALLOWED_HOSTS
CERNERE_AUTH_SESSION_KEY CERNERE_AUTH_SESSION_KEY_ID CERNERE_DEVICE_SESSIONS_ENABLED
CERNERE_RECOVERY_CODE_KEY CERNERE_RECOVERY_CODE_KEY_ID CERNERE_HQ_TEST_ACCOUNT_DELETION
WEBAUTHN_RP_ID WEBAUTHN_RP_NAME WEBAUTHN_ORIGINS CERNERE_WEBAUTHN_LEGACY_FRAME_POLICY
GITHUB_CLIENT_ID GITHUB_CLIENT_SECRET GITHUB_REDIRECT_URI
GOOGLE_CLIENT_ID GOOGLE_CLIENT_SECRET GOOGLE_REDIRECT_URI GOOGLE_OIDC_HOSTED_DOMAINS
DISCORD_CLIENT_ID DISCORD_CLIENT_SECRET DISCORD_REDIRECT_URI CERNERE_DISCORD_ALERT_BOT_TOKEN
CERNERE_GLAB_ORGANIZATION_ID CERNERE_GLAB_GITHUB_ORG CERNERE_GLAB_GITHUB_STUDENT_TEAM CERNERE_GLAB_GITHUB_ALUMNI_TEAM
CERNERE_GLAB_GITHUB_APP_ID CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY CERNERE_GLAB_GITHUB_INSTALLATION_ID CERNERE_GLAB_GITHUB_WEBHOOK_SECRET
CERNERE_TLS_CERT_FILE CERNERE_TLS_KEY_FILE CERNERE_WORKLOAD_TLS_PORT
CERNERE_EX_SETTINGS_OWNER_ID CERNERE_EX_SETTINGS_ORG_ID CERNERE_EX_SETTINGS_PIN
CERNERE_CONNECT_CONCORDIA_PIN
CERNERE_DELEGATION_POLICY
CERNERE_WEB_PORT CERNERE_OWNER_RECEIVER CERNERE_CONNECT_DOMAIN
CERNERE_SERVICE_LINK_KEY CERNERE_SERVICE_LINK_PORT CERNERE_SERVICE_LINK_HOST
EXCUBITOR_URL EXCUBITOR_PORT EXCUBITOR_AGENT_TOKEN EXCUBITOR_AGENT_TOKEN_PATH
"
# 中身を読むファイル。同じ場所に読み取り専用で見せる。
FILES="CERNERE_TLS_CERT_FILE CERNERE_TLS_KEY_FILE EXCUBITOR_AGENT_TOKEN_PATH"

if [ "${1:-}" = "--names" ]; then # 一覧が実装と合っているかの確認用 (check-env-names.sh)
  echo $NAMES | tr ' ' '\n'
  exit 0
fi

: "${CERNERE_IMAGE:?set CERNERE_IMAGE to the image ID or digest}"
command=${1:-serve}
[ $# -eq 0 ] || shift
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
name=${CERNERE_CONTAINER_NAME:-cernere-native}
docker=${CERNERE_DOCKER:-docker}

# 記録は Node 版と同じ場所に続けて書く (相対パスは Node 版の作業フォルダ server/ から)。
logs=$root/server/logs
mkdir -p "$logs"

launch=
# run <名前> <コマンド...>: 前から順に、オプション・image・コマンドになるように組み立てる。
run() {
  container=$1
  executable=$2
  shift
  set -- "$CERNERE_IMAGE" "$@"
  for key in VESTIGIUM_LOGS_DIR LOG_DIR; do
    eval "dir=\${$key:-}"
    [ -n "$dir" ] || continue
    dir=$(cd "$root/server" && mkdir -p "$dir" && cd "$dir" && pwd)
    set -- --mount "type=bind,src=$dir,dst=/app/$key" -e "$key=/app/$key" "$@"
  done
  for key in $NAMES; do
    if [ "$key" = CERNERE_KEY_DIR ] && [ "${CERNERE_KEY_MODE:-}" = local ]; then continue; fi
    eval "is_set=\${$key+yes}"
    [ "$is_set" != yes ] || set -- -e "$key" "$@"
  done
  if [ "${CERNERE_KEY_MODE:-}" = local ]; then
    dir=${CERNERE_KEY_DIR:?set a dedicated absolute key directory}
    case $dir in *','*|*/|*/../*|*/..) exit 64 ;; /*) ;; *) exit 64 ;; esac
    [ -d "$dir" ] && [ ! -L "$dir" ] && [ "$(stat -c %u:%a "$dir")" = "$(id -u):700" ] || exit 64
    access=,readonly
    if [ "$executable" = cernere-migrate ]; then access=; fi
    set -- --mount "type=bind,src=$dir,dst=/run/cernere-keys$access" -e CERNERE_KEY_DIR=/run/cernere-keys "$@"
  fi
  for key in $FILES; do
    eval "file=\${$key:-}"
    [ -z "$file" ] || [ ! -e "$file" ] || set -- --mount "type=bind,src=$file,dst=$file,readonly" "$@"
  done
  if [ "$command" = admin ] && [ -n "${CERNERE_ADMIN_DIR:-}" ]; then # 定義のファイルなどを読み書きするフォルダ
    set -- --mount "type=bind,src=$CERNERE_ADMIN_DIR,dst=$CERNERE_ADMIN_DIR" "$@"
  fi
  if [ -n "${CERNERE_SERVICE_LINK_KEY:-}" ] && { [ "$command" = serve ] || [ "$command" = check ]; }; then
    case ${XDG_RUNTIME_DIR:-} in
      /*) link=$XDG_RUNTIME_DIR/celeritas ;;
      *) link=/tmp/celeritas-$(id -u) ;;
    esac
    [ -e "$link" ] || mkdir -m 700 "$link"
    if [ -L "$link" ] || [ ! -d "$link" ] || [ ! -O "$link" ]; then
      echo "$link must be a folder that belongs to $(id -un)" >&2
      exit 1
    fi
    # 見せるのはこのフォルダだけ。XDG_RUNTIME_DIR のほかの中身は見せない。
    set -- --mount "type=bind,src=$link,dst=/run/cernere/celeritas" -e XDG_RUNTIME_DIR=/run/cernere "$@"
  fi
  $launch "$docker" run --rm --name "$container" --network host --read-only --cap-drop ALL --security-opt no-new-privileges \
    --user "$(id -u):$(id -g)" --mount "type=bind,src=$logs,dst=/app/logs" "$@"
}

case $command in
  serve)
    # 前の docker クライアントが強制終了されると、コンテナだけ残ってポートを塞ぐ。
    "$docker" stop --time 20 "$name" >/dev/null 2>&1 || true
    run "$name-migrate" cernere-migrate /app/migrations
    launch=exec # この sh を docker に置き換える。届いた SIGTERM は docker がコンテナへ伝える
    run "$name" cernere-server
    ;;
  check) run "$name-check" cernere-server --check ;;
  migrate)
    case "$#:${1:-}" in
      0:) run "$name-migrate" cernere-migrate /app/migrations ;;
      1:--owner-only-first-admin) run "$name-migrate" cernere-migrate --owner-only-first-admin /app/migrations ;;
      *) exit 64 ;;
    esac ;;
  admin) run "$name-admin-$$" cernere-admin "$@" ;;
  *) echo "usage: $0 serve | check | migrate | admin <arguments>" >&2; exit 64 ;;
esac
