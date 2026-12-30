#!/bin/sh
# cernere-container.sh が渡す環境変数の一覧に、C++ 版が読む名前の漏れが無いかを確かめる。
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
listed=$(sh "$here/cernere-container.sh" --names)
# 環境変数ではない大文字の語、OAuth の設定の組み立て元、コンテナの中では使わない pg_dump の道具の設定、
# フォルダとして見せる記録の場所、チェーンの失敗を表す名前 (chain_service.cpp)。
# CONCORDIA_MODE は Ex に束縛する claim の固定名。Cr の環境変数ではない。
ignored='^(CONCORDIA_MODE|DEVICE_CREDENTIAL_[A-Z]+|DEVICE_ROTATION_CONFLICT|PASSKEY_REQUIRED|LOG_DIR|CERNERE_PG_[A-Z_]+|EXCUBITOR_SERVICE_CONFIG_JSON|VESTIGIUM_LOGS_DIR|INVALID_REQUEST|NOT_FOUND|RATE_LIMITED)$'
missing=0
for name in $(grep -rhoE '"[A-Z][A-Z0-9]*(_[A-Z0-9]+)+"' "$here/../src" | tr -d '"' | sort -u | grep -vE "$ignored"); do
  echo "$listed" | grep -qx "$name" || { echo "not passed to the container: $name" >&2; missing=1; }
done
exit $missing
