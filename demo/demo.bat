@echo off
rem demo.bat - a short guided tour of Phoenix (Windows). Run from the repository
rem folder after building phoenix.exe with build.bat.
if not exist phoenix.exe (
    echo Build first: run build.bat
    pause
    exit /b 1
)
if not exist demo\out mkdir demo\out

echo.
echo == 1/7  Classic Huffman, exactly like the exam answer
pause
phoenix explain "A11 B12 C13 D14 E24"

echo.
echo == 2/7  Compress a whole novel
pause
phoenix compress samples\alice29.txt -o demo\out\alice.phx -f

echo.
echo == 3/7  Why it beats classic Huffman
pause
phoenix explain samples\alice29.txt

echo.
echo == 4/7  It finds structure by itself: a bitmap image
pause
phoenix compress samples\sky.bmp -o demo\out\sky.phx -f
phoenix info demo\out\sky.phx

echo.
echo == 5/7  Destroy 2000 bytes of the compressed novel
pause
phoenix damage demo\out\alice.phx -o demo\out\alice-damaged.phx --burst 2000 --seed 42 -f
phoenix test demo\out\alice-damaged.phx

echo.
echo == 6/7  ...and get the novel back, byte for byte
pause
phoenix decompress demo\out\alice-damaged.phx -o demo\out\alice-restored.txt -f
fc /b samples\alice29.txt demo\out\alice-restored.txt >nul && echo Restored file is identical to the original.

echo.
echo == 7/7  Bit-cost heatmap
pause
phoenix heatmap samples\alice29.txt --bytes 700
phoenix heatmap samples\alice29.txt --html demo\out\heatmap.html
echo Open demo\out\heatmap.html in a browser for the full page.
pause
