@echo off
setlocal
set "code=%~dp0..\.."
set "algo=%code%\algo\thrp_engine"
if exist D:\codeenvset\mingw64\bin\g++.exe set "PATH=D:\codeenvset\mingw64\bin;%PATH%"
set "dest=%code%\..\..\ZNT_results\run-%RANDOM%-%RANDOM%"
mkdir "%dest%" || exit /b 1
cd /d "%dest%" || exit /b 1
echo Output: %CD%
g++ -std=c++20 -O3 -flto -march=x86-64 -mpopcnt -Wall -Wextra -Werror -pedantic -I"%code%" "%~dp0main.cpp" "%algo%\dom\dom.cpp" "%algo%\board.cpp" "%algo%\effboard_finder\eff_opening.cpp" "%algo%\effboard_finder\splitting\splitting.cpp" -o sampler.exe || exit /b 1
sampler.exe %*
set "status=%errorlevel%"
if "%~1"=="" pause
exit /b %status%
