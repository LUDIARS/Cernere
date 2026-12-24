#!/bin/sh
# save-image.sh の出力を確かめて docker に読み込み、CERNERE_IMAGE に使う ID を出す。動いているサーバには触らない。
#   sh native/deploy/load-image.sh <フォルダ> <切り替えるコミット>
# 壊れている・コミットが違う・CPU の種類が違うものは、読み込まずに止まる。
set -eu
dir=${1:?folder} expected=${2:?commit}
docker=${CERNERE_DOCKER:-docker}
fail() { echo "error: $1" >&2; exit 1; }
field() { sed -n "s/^$1=\([0-9a-z]*\)\$/\1/p" "$dir/MANIFEST"; }

[ -f "$dir/MANIFEST" ] && [ -f "$dir/cernere-native.tar.gz" ] || fail "$dir must hold MANIFEST and cernere-native.tar.gz"
[ "$(field revision)" = "$expected" ] || fail "this image is built from $(field revision), not $expected"
[ "$(sha256sum "$dir/cernere-native.tar.gz" | cut -d' ' -f1)" = "$(field sha256)" ] || fail "cernere-native.tar.gz is damaged (SHA-256 differs from MANIFEST)"
host=$("$docker" version -f '{{.Server.Arch}}')
[ "$host" = "$(field architecture)" ] || fail "this image is for $(field architecture), but this machine is $host"

# 名前は次の読み込みで付け替わるので、以後は ID で指す。
name=$(gzip -dc "$dir/cernere-native.tar.gz" | "$docker" load | sed -n 's/^Loaded image: //p')
[ -n "$name" ] || fail "docker load did not report an image"
[ "$("$docker" image inspect -f '{{index .Config.Labels "org.opencontainers.image.revision"}}' "$name")" = "$expected" ] || fail "the loaded image does not carry the revision $expected"
echo "CERNERE_IMAGE=$("$docker" image inspect -f '{{.Id}}' "$name")"
