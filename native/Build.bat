@echo off
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto missing
for /f "tokens=*" %%i in ('"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do set "VCDIR=%%i"
if not defined VCDIR goto missing
call "%VCDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "CMT=%VCDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake"
set "PATH=%CMT%\CMake\bin;%CMT%\Ninja;%PATH%"
if not defined VC_BUILD_DIR set "VC_BUILD_DIR=..\build\native-x64"
set "NOUT=%VC_BUILD_DIR%"
if not defined VC_DEPS if exist "..\..\..\.runtime\native-deps" set "VC_DEPS=%~dp0..\..\..\.runtime\native-deps"
if not defined VC_DEPS set "VC_DEPS=%~dp0..\.runtime\native-deps"
set "VCPY=-DPython3_FIND_STRATEGY=LOCATION"
if exist "..\..\..\.venv\Scripts\python.exe" set "VCPY=-DPython3_EXECUTABLE=%~dp0..\..\..\.venv\Scripts\python.exe"
cmake -S . -B "%NOUT%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TRY_COMPILE_CONFIGURATION=Release "-DVC_DEPS=%VC_DEPS%" -DVC_GUI=ON -DVC_RENDER_TEST=OFF -DBUILD_TESTING=ON "%VCPY%" %* || exit /b 1
cmake --build "%NOUT%" --parallel 6 || exit /b 1
ctest --test-dir "%NOUT%" --output-on-failure || exit /b 1
exit /b 0
:missing
echo Visual Studio x64 C++ Build Tools with CMake and Ninja required.
exit /b 1
