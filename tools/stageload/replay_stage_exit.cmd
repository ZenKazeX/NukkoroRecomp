@echo off
rem Regression run of the stage-exit fault (docs/distance-streaming/stageload/README.md, "Stage exit").
rem usage: replay_stage_exit.cmd <ShadowTheHedgehog.exe> <out folder (must not exist)> [--far-world]
rem The recording (stage 402, left through the pause menu) and the card it was recorded with are copied into the out
rem folder first, so neither source is written: set STAGE_EXIT_REC / STAGE_EXIT_SAVE to override their locations.
rem Run it through the machine coordinator (.coord\coord.ps1 run -Kind game-run). Pass = exit code 0 and no
rem "Stop reason: execution fault" in stdout.log; the state report is <out>\state.json.
if "%STAGE_EXIT_REC%"=="" set STAGE_EXIT_REC=H:\NukkoroGit-ds-int\.build\crash-exit\rec1
if "%STAGE_EXIT_SAVE%"=="" set STAGE_EXIT_SAVE=H:\NukkoroGit-ds-int\.build\step7\save-data
set EXE=%~1
set D=%~2
if exist "%D%" (echo %D% exists & exit /b 2)
mkdir "%D%"
xcopy /E /I /Q "%STAGE_EXIT_REC%" "%D%\rec" >nul
xcopy /E /I /Q "%STAGE_EXIT_SAVE%" "%D%\save" >nul
cd /d "%D%"
"%EXE%" --game-data H:/ShadowTheHedgehogDiskGC_Extract/game --replay "%D%\rec" --save-file "%D%\save\8P-GUPP-SHADOWTHEHEDGEHOG.gci" --headless --budget-ms 420000 --state-report "%D%\state.json" %3 > "%D%\stdout.log" 2> "%D%\stderr.log"
set RC=%errorlevel%
findstr /C:"Stop reason" "%D%\stdout.log"
findstr /C:"guest_call" "%D%\stderr.log"
echo replay exit %RC%
exit /b %RC%
