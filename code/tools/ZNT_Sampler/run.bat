@echo off
setlocal
set "code=%~dp0..\.."
if exist D:\codeenvset\mingw64\bin\g++.exe set "PATH=D:\codeenvset\mingw64\bin;%PATH%"
set "dest=%code%\..\..\ZNT_results\run-%RANDOM%-%RANDOM%"
mkdir "%dest%" || exit /b 1
cd /d "%dest%" || exit /b 1
echo Output: %CD%
powershell.exe -NoProfile -Command "$src = (Get-ChildItem -Recurse -File -Filter *.cpp -Path (Join-Path $env:code core),(Join-Path $env:code game),(Join-Path $env:code algo),(Join-Path $env:code tools/ZNT_Sampler)).FullName; g++ -std=c++20 -O2 -Wall -Wextra -I $env:code $src -o sampler.exe; exit $LASTEXITCODE" || exit /b 1
sampler.exe %*
set "status=%errorlevel%"
if "%~1"=="" pause
exit /b %status%
