#!/bin/sh
# Builds the firmware UI for this computer and runs it against simulated hardware.
# Run `pio run -e x4pro` once first: it downloads ArduinoJson.
set -e
cd "$(dirname "$0")"
OUT="${1:-$(mktemp -d)}"
UI=../vendor/freeink-sdk/libs/ui/FreeInkUI
LUA=../lib/lua/src
SAN="${SAN-}"   # off; SAN=-fsanitize=address,undefined is very slow
export X4_STORE_DIR="$OUT/store"
rm -rf "$OUT/store" "$OUT/sd"
python3 ../../store/publish.py apps   # needs the signing key
python3 fake_firmware.py
python3 make_epubs.py "$OUT/epubs"
BOOK=../vendor/freeink-sdk/libs/book/FreeInkBook
FONT=../vendor/freeink-sdk/libs/font/FreeInkFont
BOOKINC="-I$BOOK/include -I$BOOK/third_party/expat -I$BOOK/third_party/miniz -I$BOOK/third_party/libunibreak -I$BOOK/third_party/pngle -I$BOOK/third_party/tjpgd -I$BOOK/third_party/stb -I$FONT/include -I$FONT/third_party/stb"
for f in $BOOK/src/vendor/*.c; do cc -std=c99 -g -O1 $SAN $BOOKINC -c "$f" -o "$OUT/book_$(basename "$f" .c).o"; done
BOOKSRC="$BOOK/src/FreeInkBook.cpp $BOOK/src/epub/*.cpp $BOOK/src/text/*.cpp $BOOK/src/css/*.cpp $BOOK/src/layout/*.cpp $BOOK/src/cache/*.cpp $BOOK/src/render/*.cpp $FONT/src/TtfFont.cpp"
for f in $LUA/*.c; do cc -g -O1 $SAN -c "$f" -o "$OUT/lua_$(basename "$f" .c).o"; done
c++ -std=gnu++20 -g -O1 $SAN -Wall -Istubs -I../src -I$UI/include -I$LUA \
  -I../.pio/libdeps/x4pro/ArduinoJson/src $BOOKINC \
  sim.cpp crypto_host.cpp ../src/pager.cpp ../src/protocol.cpp ../src/text.cpp ../src/bundle.cpp ../src/luaapp.cpp ../src/keyboard.cpp ../src/relay.cpp ../src/dashboard.cpp ../src/reader.cpp ../src/notes.cpp $BOOKSRC \
  $UI/src/FreeInkUI.cpp "$OUT"/lua_*.o "$OUT"/book_*.o -l:libcrypto.so.3 -pthread -o "$OUT/sim"
"$OUT/sim" "$OUT"
echo "Screens are in $OUT"
