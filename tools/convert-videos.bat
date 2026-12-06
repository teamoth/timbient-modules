@echo off
rem Timbient Modules: turns your videos into clips for the STAGE module (MPEG-1 .mpg, small, no sound), and puts them in
rem the Timbient Modules folder in your Videos folder, where STAGE looks for them.
rem
rem It needs FFmpeg, a free converter. To install it, open PowerShell and type:  winget install Gyan.FFmpeg
rem To use this: drag your videos (or a folder of them) onto this file.
setlocal
where ffmpeg >nul 2>nul
if errorlevel 1 (
  echo FFmpeg isn't installed. Open PowerShell and type:  winget install Gyan.FFmpeg
  echo then close PowerShell and try again.
  pause
  exit /b 1
)
for /f "usebackq delims=" %%D in (`powershell -NoProfile -Command "[Environment]::GetFolderPath('MyVideos')"`) do set "VID=%%D"
if "%VID%"=="" set "VID=%USERPROFILE%\Videos"
set "OUT=%VID%\Timbient Modules"
if not exist "%OUT%" mkdir "%OUT%"
if "%~1"=="" (
  echo Drag your videos, or a folder of them, onto this file.
  pause
  exit /b 1
)
:next
if "%~1"=="" goto done
if exist "%~1\*" (
  for %%F in ("%~1\*.mp4" "%~1\*.mov" "%~1\*.m4v" "%~1\*.avi" "%~1\*.mkv" "%~1\*.webm" "%~1\*.mts" "%~1\*.mpg" "%~1\*.mpeg" "%~1\*.wmv" "%~1\*.3gp") do call :one "%%~fF"
) else (
  call :one "%~f1"
)
shift
goto next
:one
echo Converting %~n1 ...
rem 320 pixels wide is plenty (STAGE draws it as big pixels), 25 frames a second, no sound
ffmpeg -nostdin -loglevel error -y -i "%~1" -an -vf "scale=320:-2:flags=area,fps=25" -c:v mpeg1video -q:v 4 -f mpeg "%OUT%\%~n1.mpg"
if errorlevel 1 (echo   couldn't convert %~1) else (echo   made %OUT%\%~n1.mpg)
exit /b
:done
echo.
echo Done. The clips are in %OUT%
pause
