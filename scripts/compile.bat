@echo off
rem builds the compiler (cpc.exe). requires any c++14 compiler; nothing else.
rem uses %CXX% if set, else the first one found: clang++, g++, cl (on PATH, or
rem a visual studio install with the c++ tools, found through vswhere)
rem usage: compile.bat
rem        set CXX=g++ ^& compile.bat
setlocal
if /i "%CXX%"=="cl" goto findcl
if not "%CXX%"=="" goto gnu
for %%c in (clang++ g++) do where %%c > nul 2> nul && (set "CXX=%%c" & goto gnu)
:findcl
where cl > nul 2> nul && goto msvc
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto none
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS goto none
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" > nul 2> nul || goto none

:msvc
rem /MT: the C runtime linked in statically, as clang++ does by default
cl /nologo /std:c++14 /O2 /EHsc /MT /D_CRT_SECURE_NO_WARNINGS /Fo"%TEMP%\cpc_main.obj" /Fe:cpc.exe main.cpp || exit /b 1
set "CXX=cl"
goto done

:gnu
%CXX% -std=c++14 -O2 -Wall -Wno-unused-function -D_CRT_SECURE_NO_WARNINGS -o cpc.exe main.cpp || exit /b 1
goto done

:none
echo no c++ compiler found: install LLVM (clang++), MinGW (g++) or Visual Studio's C++ tools, or set CXX
exit /b 1

:done
echo built cpc.exe with %CXX%
echo try:   cpc examples\hello.cp -o hello.exe ^&^& hello
