#!/bin/sh
# Cross-compile MicMonitor.exe on Linux with mingw-w64 (Ubuntu: apt install g++-mingw-w64-x86-64-posix)
set -e
cd "$(dirname "$0")"
CXX=${CXX:-x86_64-w64-mingw32-g++-posix}
WINDRES=${WINDRES:-x86_64-w64-mingw32-windres}
mkdir -p build dist
$WINDRES -I res res/app.rc -O coff -o build/app.res.o
$CXX -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
  -municode -mwindows -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -D_WIN32_WINNT=0x0A00 \
  src/main.cpp src/engine.cpp build/app.res.o -o dist/MicMonitor.exe \
  -static -static-libgcc -static-libstdc++ \
  -lole32 -luuid -lavrt -lcomctl32 -lshell32 -luser32 -lgdi32 -ladvapi32
x86_64-w64-mingw32-strip dist/MicMonitor.exe
ls -l dist/MicMonitor.exe
