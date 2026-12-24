@echo off
setlocal
set "HERE=%~dp0"
set "ROOT=%HERE%..\..\.."
set "MINGW=D:\Prog\ProgIDE\mingw64"
if not exist "%MINGW%\bin\x86_64-w64-mingw32-g++.exe" (
  echo mingw64 not found at %MINGW%
  exit /b 1
)
if not exist "%ROOT%\build\libapp.a" (
  echo build\libapp.a missing; run "mingw32-make ... check" first
  exit /b 1
)
set "PATH=%MINGW%\bin;%PATH%"
"%MINGW%\bin\x86_64-w64-mingw32-g++.exe" -O2 -std=c++17 -D_WIN32_WINNT=0x0601 -DUNICODE -D_UNICODE -I"%ROOT%\third_party\wimlib" -I"%ROOT%\src" "%HERE%cold_stage_probe.cpp" "%ROOT%\build\libapp.a" -o "%ROOT%\build\cold_stage_probe.exe" -static -mconsole -s -municode -L"%ROOT%\third_party\wimlib" -l:libwim-15.dll -ladvapi32 -lole32 -loleaut32 -lwbemuuid -lshell32 -luuid -lgdi32 -lntdll -lversion -lbcrypt
exit /b %ERRORLEVEL%
