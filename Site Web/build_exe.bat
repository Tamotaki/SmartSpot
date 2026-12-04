@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

echo ============================================================
echo   Construction de SmartSpot.exe (portable tout-en-un)
echo ============================================================

python -m pip install --upgrade pip
if errorlevel 1 goto :error

python -m pip install -r requirements.txt pyinstaller
if errorlevel 1 goto :error

if not exist "cloudflared.exe" (
    echo [INFO] Telechargement de cloudflared-windows-amd64.exe...
    curl.exe -L -o cloudflared.exe https://github.com/cloudflare/cloudflared/releases/latest/download/cloudflared-windows-amd64.exe
    if errorlevel 1 goto :error
)

python -m PyInstaller --noconfirm --onefile --console --name SmartSpot ^
    --add-data "templates;templates" ^
    --add-data "static;static" ^
    --add-binary "cloudflared.exe;." ^
    --hidden-import=serial.tools.list_ports ^
    launcher.py
if errorlevel 1 goto :error

echo.
echo ============================================================
echo   [OK] Executable genere : dist\SmartSpot.exe
echo ============================================================
pause
exit /b 0

:error
echo.
echo [ERREUR] La generation de SmartSpot.exe a echoue.
pause
exit /b 1
