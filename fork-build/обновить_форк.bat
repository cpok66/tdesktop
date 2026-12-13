@echo off
chcp 65001 >nul
setlocal EnableExtensions
title Обновление форка Telegram
rem Скачивает новые правки форка и пересобирает Telegram.exe (обычно 2-5 минут).
set "TB=%~dp0"
set "TB=%TB:~0,-1%"

if not exist "%TB%\tdesktop\.git" ( echo [!] Сначала запусти собрать_форк.bat & pause & exit /b 1 )

rem Закрываем только форк, обычный Telegram не трогаем.
powershell -NoProfile -Command "Get-Process Telegram -ErrorAction SilentlyContinue | Where-Object { $_.Path -like '%TB%\tdesktop\out\*' } | ForEach-Object { $_.CloseMainWindow() | Out-Null; Start-Sleep 3; if (!$_.HasExited) { $_.Kill() } }"

set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS ( echo [!] Visual Studio не найдена. & goto :fail )
call "%VCVARS%" -vcvars_ver=14.44 >nul || goto :fail

cd /d "%TB%\tdesktop"
for /f %%h in ('git hash-object Telegram\build\prepare\prepare.py') do set "OLD=%%h"
echo [*] Скачиваю обновления...
git pull || goto :fail
git submodule update --init --recursive || goto :fail
for /f %%h in ('git hash-object Telegram\build\prepare\prepare.py') do set "NEW=%%h"
copy /y "%TB%\tdesktop\fork-build\обновить_форк.bat" "%TB%\обновить_форк.bat.new" >nul

if not "%OLD%"=="%NEW%" (
  echo [*] Обновились библиотеки Telegram, пересобираю их ^(может занять час^)...
  set SKIP_DUMPSYMS=1
  call "%TB%\tdesktop\Telegram\build\prepare\win.bat" silent || goto :fail
  call "%TB%\tdesktop\fork-build\compile.bat" full || goto :fail
) else (
  call "%TB%\tdesktop\fork-build\compile.bat" || goto :fail
)

echo.
echo  ГОТОВО. Открывай "Telegram форк" с рабочего стола.
echo.
pause
rem Подменяем этот файл новой версией в самом конце.
move /y "%TB%\обновить_форк.bat.new" "%TB%\обновить_форк.bat" >nul & exit /b 0

:fail
echo.
echo  [!] Что-то пошло не так. Сделай скрин этого окна и кинь мне.
pause
exit /b 1
