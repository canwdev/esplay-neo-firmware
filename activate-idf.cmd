@echo off
rem Start a CMD window with the ESP-IDF environment loaded.
setlocal
set "PYTHON_DIR=C:\Program Files\Python314"
set "IDF_PATH=D:\Projects\tools\esp-idf-v5.5.4"
set "IDF_TOOLS_PATH=%USERPROFILE%\.espressif"
set "PATH=%PYTHON_DIR%;%PYTHON_DIR%\Scripts;%PATH%"

if not exist "%IDF_PATH%\export.bat" (
  echo [ERROR] ESP-IDF not found: %IDF_PATH%
  pause
  exit /b 1
)

call "%IDF_PATH%\export.bat"
if errorlevel 1 (
  echo [ERROR] ESP-IDF export failed.
  pause
  exit /b 1
)

echo.
echo ESP-IDF environment ready. Project: D:\Projects\dev-hardware\esplay-neo-firmware\launcher
cmd /k
