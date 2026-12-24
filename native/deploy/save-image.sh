#!/bin/sh
# image を、届けるための 1 つのフォルダに書き出す (CI が使う)。
#   sh native/deploy/save-image.sh <image> <コミット> <出力フォルダ>
# できるもの: cernere-native.tar.gz と、その SHA-256・コミット・CPU の種類を書いた MANIFEST。受け取る側は load-image.sh。
set -eu
image=${1:?image} revision=${2:?commit} out=${3:?output folder}
mkdir -p "$out"
architecture=$(docker image inspect -f '{{.Architecture}}' "$image")
docker save "$image" | gzip -9 > "$out/cernere-native.tar.gz"
{
  echo "revision=$revision"
  echo "architecture=$architecture"
  echo "sha256=$(sha256sum "$out/cernere-native.tar.gz" | cut -d' ' -f1)"
} > "$out/MANIFEST"
cat "$out/MANIFEST"
