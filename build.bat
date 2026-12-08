@echo off
setlocal

rem ============================================================
rem ESP-IDF Build Script for Windows
rem ============================================================

rem Optional: set IDF_PATH before running, or edit the default below.
set "IDF_PATH=D:\ESP32\IDF\tool_v544\.espressif\v5.4.4\esp-idf"
echo [WARNING] Please check that the ESP-IDF path is correct:
echo           %IDF_PATH%
pause

if "%IDF_PATH%"=="" exit 1

set "PROJECT_DIR=%~dp0"

echo ========================================
echo  ESP-IDF Build for Windows
echo ========================================
echo IDF_PATH     : %IDF_PATH%
echo PROJECT_DIR  : %PROJECT_DIR%
echo ========================================

if not exist "%IDF_PATH%\export.bat" (
    echo [ERROR] ESP-IDF not found
    pause
    exit /b 1
)

call "%IDF_PATH%\install.bat"
call "%IDF_PATH%\export.bat"
cd /d "%PROJECT_DIR%"

echo [INFO] Building project...

idf.py fullclean
rem idf.py set-target esp32c3
idf.py build

if errorlevel 1 (
    echo [ERROR] Build failed.
    exit /b %errorlevel%
)

echo ========================================
echo  Build completed successfully!
echo ========================================
pause
exit /b 0
