@echo off
rem Configure and build (release, clang-cl, ninja). Needs the lifted sources, see ..\..\README.md.
rem Set FFMPEG_INCLUDE_DIR to a folder with the FFmpeg headers (libavcodec\, libavutil\). JOBS: parallel jobs, 12 by default.
setlocal
if not defined FFMPEG_INCLUDE_DIR (echo FFMPEG_INCLUDE_DIR is not set. & exit /b 1)
if not defined JOBS set JOBS=12
set VSWHERE="%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`%VSWHERE% -latest -products * -property installationPath`) do set VS=%%i
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=%~dp0..\..\ext;%ProgramFiles%\LLVM\bin;%PATH%
cd /d %~dp0
if not exist build\build.ninja cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DPS3RECOMP_DIR=%~dp0..\ps3recomp -DPS3RECOMP_FFMPEG_RUNTIME=ON -DPS3RECOMP_FFMPEG_INCLUDE_DIR="%FFMPEG_INCLUDE_DIR%" %* || exit /b 1
start /b /wait /belownormal ninja -C build -j %JOBS% srwog2 || exit /b 1
clang-cl /nologo /O2 /D_CRT_SECURE_NO_WARNINGS launcher.c /Fobuild\launcher.obj /Febuild\Play.exe /link /SUBSYSTEM:WINDOWS user32.lib shell32.lib
exit /b %ERRORLEVEL%
