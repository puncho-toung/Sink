@echo off
setlocal enabledelayedexpansion
set "filename=01_rbdoom_core.smf"
set "manifest=%TEMP%\rbdoom_core_manifest.txt"
if not defined SMFPACK (
	if exist "..\build\tools\smfpack\Release\smfpack.exe" (
		set "SMFPACK=..\build\tools\smfpack\Release\smfpack.exe"
	) else (
		set "SMFPACK=smfpack.exe"
	)
)
del /q "%manifest%" 2>nul

for /f "delims=" %%F in ('dir /b /s /a-d generated 2^>nul') do (
	set "rel=%%F"
	set "rel=!rel:%CD%\=!"
	echo !rel! | findstr /i /b "generated\images\env\ generated\maps\ generated\collision\ generated\rendermodels\" >nul
	if errorlevel 1 >>"%manifest%" echo !rel!
)
for %%F in (maps\game\*_extra_ents.map) do if exist "%%F" >>"%manifest%" echo %%F
for /f "delims=" %%F in ('dir /b /s /a-d renderprogs2 2^>nul') do (
	set "rel=%%F"
	set "rel=!rel:%CD%\=!"
	>>"%manifest%" echo !rel!
)
for %%F in (*.cfg) do if exist "%%F" >>"%manifest%" echo %%F
for %%F in (def\_rbdoom_*.def def\_tb_*.def def\misc.def) do if exist "%%F" >>"%manifest%" echo %%F

"%SMFPACK%" pack "%filename%" . "@%manifest%" --release
set "rc=%ERRORLEVEL%"
del /q "%manifest%" 2>nul
if not "%rc%"=="0" exit /b %rc%
pause
