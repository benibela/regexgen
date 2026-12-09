#!/bin/bash
DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
source "$DIR/../../../manageUtils.sh"

mirroredProject regexgen

BASE=$HGROOT/programs/data/regexgen

case "$1" in
mirror)
  syncHg
;;
compile)
  g++ -O2 -static -o regexgen regexgen.cpp
;;
compile-windows)
  # needs the packages g++-mingw-w64-x86-64 and g++-mingw-w64-i686
  x86_64-w64-mingw32-g++ -O2 -static -s -o regexgen.exe regexgen.cpp
  i686-w64-mingw32-g++ -O2 -static -s -o regexgen32.exe regexgen.cpp
;;
test)
  OUT=$(mktemp)
  trap 'rm -f "$OUT"' EXIT
  TOTAL=0
  FAILED=0
  for IN in regexgen.test*.in; do
    TOTAL=$((TOTAL+1))
    ./regexgen < "$IN" > "$OUT"
    if diff "$OUT" "${IN%.in}.out"; then
      echo "ok:     $IN"
    else
      echo "FAILED: $IN"
      FAILED=$((FAILED+1))
    fi
  done
  if [ $FAILED -eq 0 ]; then
    echo "All $TOTAL tests succeeded"
  else
    echo "$FAILED of $TOTAL tests FAILED"
    exit 1
  fi
;;
esac