#!/bin/sh
# PC test of the network and model code. Needs libcurl 8.11+ (with WebSocket
# support) and "pip install websockets". Set CURL_CONFIG to pick a libcurl.
set -e
cd "$(dirname "$0")/.."
: "${CURL_CONFIG:=curl-config}"
tmp=$(mktemp -d)
cc -g -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -Isrc -Ithird_party/cJSON \
   $($CURL_CONFIG --cflags) tests/driver.c src/net.c src/model.c third_party/cJSON/cJSON.c \
   $($CURL_CONFIG --static-libs) -lpthread -o "$tmp/driver"
echo "http://127.0.0.1:18080" > "$tmp/instance.txt"
python3 tests/mock_server.py > "$tmp/server.log" 2>&1 &
server=$!
trap 'kill $server; cat "$tmp/server.log"; rm -rf "$tmp"' EXIT
sleep 1
env -u http_proxy -u HTTP_PROXY -u https_proxy -u HTTPS_PROXY -u all_proxy -u ALL_PROXY "$tmp/driver" "$tmp"
