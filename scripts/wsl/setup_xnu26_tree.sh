#!/usr/bin/env bash
set -euo pipefail

DIR="/root/k90-port/xnu26-pkr110"
K90="/root/k90-port/hackios-xnu-kernel"
BASE="ac9718fb1af618d5ce8678d0dc6e8a58f252216f"

if [ -d "$DIR" ]; then
    echo "$DIR already exists"
    exit 0
fi

git clone --no-checkout /root/xnu-12377-hakios "$DIR"
cd "$DIR"
git checkout -b pkr110 "$BASE"
[ "$(git rev-parse HEAD)" = "$BASE" ]
echo 'BUILD/' >> .git/info/exclude

while IFS= read -r piece; do
    git apply --whitespace=nowarn "$K90/xnu26/patches/$piece"
done < "$K90/xnu26/patches/series"

(cd "$K90/xnu/files" && find . -type f -o -type l) | sed 's|^\./||' |
while IFS= read -r f; do
    mkdir -p "$(dirname "$f")"
    cp -P -p "$K90/xnu/files/$f" "$f"
done

[ -d "$K90/xnu26/files" ] && cp -R -P -p "$K90/xnu26/files/." .

echo "SUCCESS: $DIR prepared with xnu-12377.121.6 + $(wc -l < "$K90/xnu26/patches/series") K90 patches + overlay files"
