@echo off
setlocal
cd /d "%~dp0"
if not defined VC_BUILD_DIR set "VC_BUILD_DIR=..\build\native-x64"
if not exist "%VC_BUILD_DIR%\VoiceChangerNative.exe" (
    call Build.bat || exit /b 1
)
start "" "%VC_BUILD_DIR%\VoiceChangerNative.exe" %*
