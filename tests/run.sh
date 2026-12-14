#!/bin/sh
# PC test of the network and model code. Needs libcurl 8.11+ (with WebSocket
# support) and "pip install websockets". Set CURL_CONFIG to pick a libcurl.
set -e
cd "$(dirname "$0")/.."
: "${CURL_CONFIG:=curl-config}"
tmp=$(mktemp -d)
cc -g -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -Isrc -Ithird_party/cJSON \
   $($CURL_CONFIG --cflags) tests/driver.c src/net.c src/model.c src/when.c third_party/cJSON/cJSON.c \
   $($CURL_CONFIG --static-libs) -lpthread -o "$tmp/driver"
cc -g -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -Isrc -Ithird_party/cJSON \
   tests/model_test.c src/model.c src/when.c third_party/cJSON/cJSON.c -lpthread -o "$tmp/model_test"
ASAN_OPTIONS=detect_leaks=0 "$tmp/model_test"
cc -g -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -Isrc tests/when_test.c src/when.c -o "$tmp/when_test"
"$tmp/when_test"
cc -g -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -Isrc tests/gesture_test.c src/gesture.c -o "$tmp/gesture_test"
"$tmp/gesture_test"
cc -g -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -Isrc -Ithird_party/libpng \
   -DPNG_ARM_NEON_OPT=0 $($CURL_CONFIG --cflags) tests/images_test.c src/images.c \
   third_party/libpng/*.c $($CURL_CONFIG --static-libs) -lz -lm -lpthread -o "$tmp/images_test"
env -u http_proxy -u HTTP_PROXY -u all_proxy -u ALL_PROXY "$tmp/images_test"
cc -g -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -D_GNU_SOURCE -Isrc -Ithird_party/libpng \
   -DPNG_ARM_NEON_OPT=0 $($CURL_CONFIG --cflags) tests/photo_test.c src/photo.c src/images.c \
   third_party/libpng/*.c $($CURL_CONFIG --static-libs) -ljpeg -lz -lm -lpthread -o "$tmp/photo_test"
ASAN_OPTIONS=detect_leaks=0 "$tmp/photo_test"
cc -g -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -Isrc $($CURL_CONFIG --cflags) \
   tests/save_test.c src/save.c $($CURL_CONFIG --static-libs) -lpthread -o "$tmp/save_test"
env -u http_proxy -u HTTP_PROXY -u all_proxy -u ALL_PROXY ASAN_OPTIONS=detect_leaks=0 "$tmp/save_test"
echo "http://127.0.0.1:18080" > "$tmp/instance.txt"
python3 tests/mock_server.py > "$tmp/server.log" 2>&1 &
server=$!
trap 'kill $server; cat "$tmp/server.log"; rm -rf "$tmp"' EXIT
sleep 1
env -u http_proxy -u HTTP_PROXY -u https_proxy -u HTTPS_PROXY -u all_proxy -u ALL_PROXY "$tmp/driver" "$tmp"
