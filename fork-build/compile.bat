@echo off
rem Общая часть: настройка (если нужно) и сборка Telegram.exe.
rem Вызывается из сборки и из обновления, окружение VS уже включено.
rem Параметр full = заново выполнить configure.
chcp 65001 >nul
setlocal EnableExtensions
set "TB=%~dp0..\.."
for %%i in ("%TB%") do set "TB=%%~fi"
call "%TB%\fork_config.bat"

cd /d "%TB%\tdesktop\Telegram"
if /i "%~1"=="full" goto :configure
if not exist "%TB%\tdesktop\out\CMakeCache.txt" goto :configure
goto :build

:configure
echo [*] Настраиваю проект...
set "PROXY="
if not "%PROXY_SECRET%"=="" set "PROXY=-D FORK_PROXY_HOST=%PROXY_HOST% -D FORK_PROXY_PORT=%PROXY_PORT% -D FORK_PROXY_SECRET=%PROXY_SECRET%"
call configure.bat x64 ^
  -D TDESKTOP_API_ID=%API_ID% ^
  -D TDESKTOP_API_HASH=%API_HASH% ^
  -D CMAKE_CONFIGURATION_TYPES=Release ^
  -D DESKTOP_APP_DISABLE_AUTOUPDATE=ON ^
  -D DESKTOP_APP_DISABLE_CRASH_REPORTS=ON ^
  %PROXY%
if errorlevel 1 exit /b 1

:build
echo [*] Собираю Telegram.exe...
if exist "%TB%\build_errors.log" del "%TB%\build_errors.log"
cmake --build ..\out --config Release --parallel -- /fl "/flp:ErrorsOnly;LogFile=%TB%\build_errors.log"
if errorlevel 1 exit /b 1

set "EXE=%TB%\tdesktop\out\Release\Telegram.exe"
if not exist "%EXE%" ( echo [!] Telegram.exe не появился. & exit /b 1 )
powershell -NoProfile -Command "$s=(New-Object -ComObject WScript.Shell).CreateShortcut([Environment]::GetFolderPath('Desktop')+'\Telegram форк.lnk');$s.TargetPath='%EXE%';$s.WorkingDirectory='%TB%\tdesktop\out\Release';$s.Save()"
exit /b 0
