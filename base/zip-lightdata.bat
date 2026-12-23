@echo off
setlocal enabledelayedexpansion
set "filename=01_rbdoom_gi.smf"
set "manifest=%TEMP%\rbdoom_gi_manifest.txt"
if not defined SMFPACK (
	if exist "..\build\tools\smfpack\Release\smfpack.exe" (
		set "SMFPACK=..\build\tools\smfpack\Release\smfpack.exe"
	) else (
		set "SMFPACK=smfpack.exe"
	)
)
del /q "%manifest%" 2>nul

for /f "delims=" %%F in ('dir /b /s /a-d generated\images\env\maps 2^>nul') do (
	set "rel=%%F"
	set "rel=!rel:%CD%\=!"
	echo !rel! | findstr /i "testmaps" >nul
	if errorlevel 1 >>"%manifest%" echo !rel!
)
for %%F in (generated\maps\game\*.blightgrid maps\game\*.lightgrid) do if exist "%%F" >>"%manifest%" echo %%F

"%SMFPACK%" pack "%filename%" . "@%manifest%" --release
set "rc=%ERRORLEVEL%"
del /q "%manifest%" 2>nul
if not "%rc%"=="0" exit /b %rc%
pause
