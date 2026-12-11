@echo off
rem Installs the screen recorder plugin into an existing Veyon installation.
rem Right-click this file and choose "Run as administrator". Close Veyon Master first.
rem
rem Usage: install.cmd ["Veyon installation directory"]
setlocal

set "VEYON_DIR=%ProgramFiles%\Veyon"
if not "%~1"=="" set "VEYON_DIR=%~1"

rem the plugin lies next to this script (release package) or in the dist folder (source tree)
set "PLUGIN_DLL=%~dp0screenrecorder.dll"
if not exist "%PLUGIN_DLL%" set "PLUGIN_DLL=%~dp0dist\screenrecorder.dll"

if not exist "%VEYON_DIR%\veyon-core.dll" goto :noveyon
if not exist "%PLUGIN_DLL%" goto :nodll

copy /Y "%PLUGIN_DLL%" "%VEYON_DIR%\plugins\screenrecorder.dll" >nul
if errorlevel 1 goto :copyfailed
echo Plugin copied to "%VEYON_DIR%\plugins".

if not exist "%~dp0ffmpeg.exe" goto :checkffmpeg
copy /Y "%~dp0ffmpeg.exe" "%VEYON_DIR%\ffmpeg.exe" >nul
if errorlevel 1 goto :copyfailed
echo FFmpeg copied to "%VEYON_DIR%".

:checkffmpeg
if exist "%VEYON_DIR%\ffmpeg.exe" goto :done
echo.
echo NOTE: ffmpeg.exe has not been found in "%VEYON_DIR%".
echo Recording needs the free FFmpeg program - see README.md, section Installation.

:done
echo.
echo Finished. Start Veyon Master - the toolbar has a new "Screen recording" button.
goto :end

:noveyon
echo Veyon has not been found in "%VEYON_DIR%".
echo If it is installed elsewhere, pass the directory:  install.cmd "D:\Programs\Veyon"
goto :end

:nodll
echo screenrecorder.dll has not been found next to this script.
goto :end

:copyfailed
echo.
echo Copying failed. Please make sure that
echo   - this script is run as administrator (right-click - "Run as administrator"),
echo   - Veyon Master is closed,
echo   - when updating the plugin: the Veyon Service is stopped (veyon-cli service stop).

:end
echo.
pause
endlocal
