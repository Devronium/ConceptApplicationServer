@echo off
rem Builds conceptc.exe with MinGW-w64 gcc (or set CC=clang / zig cc).
if "%CC%"=="" set CC=gcc
%CC% -O2 -o tools\embed.exe tools\embed.c || exit /b 1
tools\embed.exe conceptc_rt.h rt_embed.h || exit /b 1
tools\embed.exe conceptc_native.h native_embed.h NATIVE_LINES || exit /b 1
tools\embed.exe conceptc_builtin.con builtin_embed.h BUILTIN_LINES || exit /b 1
tools\embed.exe conceptc_regex.h regex_embed.h REGEX_LINES || exit /b 1
tools\embed.exe conceptc_async.h async_embed.h ASYNC_LINES || exit /b 1
%CC% -O2 -o conceptc.exe conceptc.c || exit /b 1
echo conceptc.exe built
