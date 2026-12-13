@echo off
chcp 65001 >nul
setlocal EnableExtensions EnableDelayedExpansion
title Сборка форка Telegram
rem Первый запуск: ставит всё нужное, качает код и собирает Telegram.exe.

rem ===== Папка сборки (нужно ~50 ГБ) =====
if exist D:\ (set "TB=D:\TBuild") else (set "TB=C:\TBuild")
set "REPO=https://github.com/cpok66/tdesktop.git"
set "BRANCH=dev"

echo.
echo  Форк Telegram: первая сборка
echo  Папка: %TB%
echo  Займёт 1-2 часа. Компьютер не выключай и не усыпляй.
echo.

if not exist "%TB%" mkdir "%TB%"
if not exist "%TB%\ThirdParty" mkdir "%TB%\ThirdParty"
if not exist "%TB%\Libraries" mkdir "%TB%\Libraries"

rem ===== Настройки: api_id, api_hash, прокси =====
if exist "%TB%\fork_config.bat" (
  echo [i] Настройки уже есть, беру из %TB%\fork_config.bat
) else (
  echo Нужны api_id и api_hash с сайта my.telegram.org ^(API development tools^).
  set /p "API_ID=api_id: "
  set /p "API_HASH=api_hash: "
  echo.
  echo Встроенный прокси на твоём сервере. Просто Enter = оставить как есть.
  set "PROXY_HOST=31-77-124-214.sslip.io"
  set "PROXY_PORT=8443"
  set "PROXY_SECRET="
  set /p "PROXY_HOST=Адрес прокси [31-77-124-214.sslip.io]: "
  set /p "PROXY_PORT=Порт прокси [8443]: "
  set /p "PROXY_SECRET=Секрет прокси (Enter = без встроенного прокси): "
  (
    echo set "API_ID=!API_ID!"
    echo set "API_HASH=!API_HASH!"
    echo set "PROXY_HOST=!PROXY_HOST!"
    echo set "PROXY_PORT=!PROXY_PORT!"
    echo set "PROXY_SECRET=!PROXY_SECRET!"
  ) > "%TB%\fork_config.bat"
)
call "%TB%\fork_config.bat"
if "%API_ID%"=="" ( echo [!] Не указан api_id. Удали %TB%\fork_config.bat и запусти снова. & goto :fail )

rem ===== Git и Python =====
where git >nul 2>nul || (
  echo [*] Ставлю Git...
  winget install -e --id Git.Git --accept-source-agreements --accept-package-agreements || goto :fail
  set "PATH=%ProgramFiles%\Git\cmd;%PATH%"
)
where python >nul 2>nul || (
  echo [*] Ставлю Python 3.10...
  winget install -e --id Python.Python.3.10 --scope user --override "/quiet InstallAllUsers=0 PrependPath=1" --accept-source-agreements --accept-package-agreements || goto :fail
  set "PATH=%LOCALAPPDATA%\Programs\Python\Python310;%LOCALAPPDATA%\Programs\Python\Python310\Scripts;%PATH%"
)

rem ===== Visual Studio с C++ =====
call :find_vs
if not defined VCVARS (
  echo [*] Ставлю Visual Studio 2026 Community с C++ ^(~15 ГБ, 20-40 минут^).
  echo     Windows спросит разрешение - нажми "Да".
  curl -L -o "%TEMP%\vs_community.exe" https://aka.ms/vs/18/stable/vs_community.exe || goto :fail
  "%TEMP%\vs_community.exe" --passive --wait --norestart ^
    --add Microsoft.VisualStudio.Workload.NativeDesktop --includeRecommended ^
    --add Microsoft.VisualStudio.Component.Windows11SDK.26100 ^
    --add Microsoft.VisualStudio.Component.VC.14.44.17.14.x86.x64
  call :find_vs
)
if not defined VCVARS ( echo [!] Visual Studio не нашлась. & goto :fail )

call "%VCVARS%" -vcvars_ver=14.44 >nul
if errorlevel 1 (
  echo [!] Нет набора инструментов MSVC 14.44.
  echo     Открой Visual Studio Installer - Изменить - Отдельные компоненты,
  echo     найди "v14.44" и поставь галочку на x64/x86, потом запусти этот файл снова.
  goto :fail
)

rem ===== Код форка =====
cd /d "%TB%"
if not exist "%TB%\tdesktop\.git" (
  echo [*] Качаю код форка...
  git clone --recursive -b %BRANCH% %REPO% tdesktop || goto :fail
) else (
  echo [i] Код уже скачан, обновляю...
  git -C tdesktop pull || goto :fail
  git -C tdesktop submodule update --init --recursive || goto :fail
)
copy /y "%TB%\tdesktop\fork-build\обновить_форк.bat" "%TB%\обновить_форк.bat" >nul

rem ===== Библиотеки (самое долгое, один раз) =====
echo [*] Собираю библиотеки ^(около часа^)...
set SKIP_DUMPSYMS=1
call "%TB%\tdesktop\Telegram\build\prepare\win.bat" silent || goto :fail

rem ===== Сам Telegram =====
call "%TB%\tdesktop\fork-build\compile.bat" full || goto :fail

echo.
echo  ГОТОВО. Ярлык "Telegram форк" на рабочем столе.
echo  Дальше для обновлений запускай %TB%\обновить_форк.bat
echo.
pause
exit /b 0

:find_vs
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" exit /b 0
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
  if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
)
exit /b 0

:fail
echo.
echo  [!] Что-то пошло не так. Сделай скрин этого окна и кинь мне.
pause
exit /b 1
