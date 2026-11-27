@echo off
rem Opens the installer window, ready to uninstall. With arguments (-NoPrompt, -Game "...", ...)
rem it runs in this console instead (installer\psyvr_install.ps1 lists them).
if "%~1"=="" (
    start "" powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0installer\psyvr_install.ps1" -Uninstall
    exit /b 0
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0installer\psyvr_install.ps1" -Uninstall %*
exit /b %errorlevel%
