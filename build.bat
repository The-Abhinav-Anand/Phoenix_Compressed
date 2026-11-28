@echo off
rem Build Phoenix on Windows with MinGW-w64 gcc (MSYS2, Code::Blocks, Dev-C++ ...)
rem Usage: double-click this file, or run "build.bat" in a terminal.

where gcc >nul 2>nul
if errorlevel 1 (
    echo gcc was not found. Install MinGW-w64 ^(for example from https://www.msys2.org^)
    echo and add its "bin" folder to PATH, or build with Visual Studio:
    echo     cl /O2 /D_CRT_SECURE_NO_WARNINGS src\*.c /Fe:phoenix.exe
    pause
    exit /b 1
)

gcc -std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -o phoenix.exe src\util.c src\crc32.c src\huffman.c src\context.c src\block.c src\heal.c src\container.c src\explain.c src\main.c -lm
if errorlevel 1 (
    echo Build failed.
    pause
    exit /b 1
)
echo.
echo Built phoenix.exe  -  double-click it for the menu, or run "phoenix help".
pause
