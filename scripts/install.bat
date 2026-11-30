@echo off
rem builds cpc.exe and puts the project folder on your user PATH. run from the
rem project folder. cpc.exe stays where it is, so lib/ is found next to it and
rem a rebuild updates the installed one (the same as install.sh's symlink - a
rem windows symlink would not do: cpc looks for lib/ next to the link).
rem without a working c++ compiler it installs scripts\data\windows_build.bin, a
rem prebuilt cpc.exe with the C runtime linked in statically (needs only
rem kernel32). to refresh it after changing the compiler:
rem   clang++ -std=c++14 -O2 -D_CRT_SECURE_NO_WARNINGS -fms-runtime-lib=static -o cpc.exe main.cpp
rem   copy /y cpc.exe scripts\data\windows_build.bin
rem usage: scripts\install.bat            (no admin rights needed)
rem        set CXX=g++ ^& scripts\install.bat
setlocal
if not exist main.cpp goto wrongdir
if not exist lib\ goto wrongdir
set "ROOT=%CD%"
call scripts\compile.bat > nul 2> nul && goto built
echo could not build cpc.exe from source: installing the prebuilt scripts\data\windows_build.bin
copy /y scripts\data\windows_build.bin cpc.exe > nul || exit /b 1
:built
rem not setx: it truncates PATH at 1024 chars and folds the system PATH into the user one
powershell -NoProfile -Command ^
  "$p = [Environment]::GetEnvironmentVariable('Path', 'User'); $d = $env:ROOT;" ^
  "if ((\"$p\" -split ';') -contains $d) { 'already on PATH: ' + $d; exit }" ^
  "[Environment]::SetEnvironmentVariable('Path', (@($p, $d) -ne '' -ne $null) -join ';', 'User');" ^
  "'added to your user PATH: ' + $d + '  (open a new terminal to use cpc)'" || exit /b 1
echo installed %ROOT%\cpc.exe
exit /b 0
:wrongdir
echo run from the project folder: scripts\install.bat
exit /b 1
