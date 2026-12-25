#!/bin/sh
# Сборка одного exe без внешних библиотек (MinGW-w64: Linux или MSYS2)
set -e
CXX=${CXX:-x86_64-w64-mingw32-g++-posix}
RC=${RC:-x86_64-w64-mingw32-windres}
mkdir -p build
$RC src/res/app.rc -O coff -o build/app.res
$CXX -std=c++17 -Os -s -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type -Wno-missing-field-initializers \
  -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -static -municode -mwindows -o "build/Master 16 fanctrl.exe" src/main.cpp src/ui.cpp build/app.res \
  -lgdiplus -ldwmapi -lcfgmgr32 -lwbemuuid -lole32 -loleaut32 -lshell32 -luuid -ladvapi32 -luser32 -lgdi32
ls -l "build/Master 16 fanctrl.exe"
