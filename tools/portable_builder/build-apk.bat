@echo off
setlocal
set "DIR=%~dp0"
"%DIR%python\python.exe" "%DIR%builder\spel2_builder.py" %*
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" (
    echo.
    echo Build failed with exit code %RC%.
    pause
) else if "%~1"=="" (
    echo.
    pause
)
exit /b %RC%
