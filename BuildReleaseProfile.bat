@echo off
rem One-click release profile: ThinLTO, full PDB, AIO folder and package, with
rem DevBench, NvPerf and SPIR-V debug info off, and Tracy on demand.
setlocal
call "%~dp0BuildRelease.bat" Release
set "exit_code=%ERRORLEVEL%"
endlocal & exit /b %exit_code%
