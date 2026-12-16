@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2017\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
set "PATH=D:\Qt\Qt5.13.2\5.13.2\msvc2017_64\bin;%~dp0third_party\ffmpeg\bin;%PATH%"
if not exist "%~dp0build\local" mkdir "%~dp0build\local"
pushd "%~dp0build\local"
qmake ..\..\MHF_GimbalQt.pro -spec win32-msvc "CONFIG+=release" "CONFIG-=debug" && nmake /nologo /s
if errorlevel 1 exit /b 1
set QT_QPA_PLATFORM=offscreen
for %%n in (0 1 2) do (
  release\MHF_GimbalQt.exe --preview page%%n.png --page %%n
  if errorlevel 1 exit /b 1
)
popd
