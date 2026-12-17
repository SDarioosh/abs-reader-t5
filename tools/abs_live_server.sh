#!/bin/sh
# Starts a throwaway Audiobookshelf container with one EPUB, for tools/abs_live_test.
#
#   tools/abs_live_server.sh up     start it (data in $ABS_DATA, default /tmp/abs-live-data)
#   tools/abs_live_server.sh down   stop it and delete $ABS_DATA
#
# The root user and password are made up for this local container only (override with
# ABS_USER / ABS_PASSWORD). Needs docker, curl and python3.
set -eu

NAME=${ABS_CONTAINER:-abs-test}
PORT=${ABS_PORT:-13378}
DATA=${ABS_DATA:-/tmp/abs-live-data}
USER_NAME=${ABS_USER:-root}
PASSWORD=${ABS_PASSWORD:-t5-live-test-pw}
IMAGE=${ABS_IMAGE:-advplyr/audiobookshelf:latest}
HERE=$(cd "$(dirname "$0")" && pwd)
B=http://localhost:$PORT

json() { python3 -I -c "import sys,json; print(json.load(sys.stdin)$1)"; }

case "${1:-}" in
up)
    mkdir -p "$DATA/config" "$DATA/metadata" "$DATA/books/Test Author/Lantern Test Book"
    python3 -I "$HERE/abs_live_epub.py" "$DATA/books/Test Author/Lantern Test Book/book.epub"
    docker run -d --name "$NAME" -p "$PORT:80" -v "$DATA/config:/config" \
        -v "$DATA/metadata:/metadata" -v "$DATA/books:/books" "$IMAGE" >/dev/null
    i=0
    until curl -sf "$B/status" >/dev/null; do
        i=$((i + 1)); [ $i -lt 60 ] || { echo "server didn't start" >&2; exit 1; }; sleep 1
    done
    if curl -s "$B/status" | json '["isInit"]' | grep -q False; then
        curl -sf -X POST "$B/init" -H 'Content-Type: application/json' \
            -d "{\"newRoot\":{\"username\":\"$USER_NAME\",\"password\":\"$PASSWORD\"}}" >/dev/null
    fi
    T=$(curl -sf -X POST "$B/login" -H 'Content-Type: application/json' -H 'x-return-tokens: true' \
        -d "{\"username\":\"$USER_NAME\",\"password\":\"$PASSWORD\"}" | json '["user"]["accessToken"]')
    # The live test logs in several times per run; the default limit is 10 logins per 10 min.
    curl -sf -X PATCH "$B/api/settings" -H "Authorization: Bearer $T" \
        -H 'Content-Type: application/json' -d '{"rateLimitLoginRequests":0}' >/dev/null
    LID=$(curl -sf -X POST "$B/api/libraries" -H "Authorization: Bearer $T" -H 'Content-Type: application/json' \
        -d '{"name":"Books","folders":[{"fullPath":"/books"}],"mediaType":"book"}' | json '["id"]')
    curl -sf -X POST "$B/api/libraries/$LID/scan" -H "Authorization: Bearer $T" >/dev/null
    sleep 3
    echo "ABS at $B, user $USER_NAME, library $LID"
    echo "run: build/tools/abs_live_test $B $USER_NAME '$PASSWORD'"
    ;;
down)
    docker rm -f "$NAME" >/dev/null 2>&1 || true
    # The container writes as root: delete through it so no root-owned files are left behind.
    if [ -d "$DATA" ]; then
        docker run --rm -v "$DATA:/d" --entrypoint sh "$IMAGE" -c 'rm -rf /d/*' >/dev/null 2>&1 || true
        rm -rf "$DATA"
    fi
    ;;
*)
    echo "usage: $0 up|down" >&2; exit 2 ;;
esac
