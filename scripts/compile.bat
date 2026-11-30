@echo off
rem builds the compiler (cpc.exe). requires any c++14 compiler; nothing else.
rem usage: compile.bat            (clang++)
rem        set CXX=g++ ^& compile.bat
setlocal
if "%CXX%"=="" set CXX=clang++
%CXX% -std=c++14 -O2 -Wall -Wno-unused-function -D_CRT_SECURE_NO_WARNINGS -o cpc.exe main.cpp || exit /b 1
echo built cpc.exe
echo try:   cpc examples\hello.cp -o hello.exe ^&^& hello
