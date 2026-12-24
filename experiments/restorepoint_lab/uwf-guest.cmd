rem Only the generated launcher on the private fixture disk supplies these values.
set "RP_SYS=%SystemRoot%\System32"
if /I not "%SystemDrive%"=="C:" exit /b 71
"%RP_SYS%\reg.exe" query "HKLM\HARDWARE\DESCRIPTION\System\BIOS" /v SystemProductName | "%RP_SYS%\findstr.exe" /L /E /C:" SeedReUwf-%RP_ID%" >nul
if errorlevel 1 exit /b 71
"%RP_SYS%\findstr.exe" /L /X /C:"%RP_ID%" "%~dp0zj-data.tag" >nul
if errorlevel 1 exit /b 71
set "RP_ACTION=%~dp0"
set "RP_HOME=C:\SeedRe-UwfLab"
set "RP_LIVE=%RP_HOME%\ProtectedSample"
set "RP_POINTS=%RP_HOME%\VisiblePoints"
set "RP_POINT=%RP_POINTS%\Point01"
set "RP_KEY=HKLM\SOFTWARE\SeedRe-UwfLab"
set "RP_UWF=%RP_SYS%\uwfmgr.exe"
"%RP_SYS%\mode.com" COM1: BAUD=115200 PARITY=N DATA=8 STOP=1 >nul 2>&1
>COM1 echo RP_UWF_ENTER:%RP_PHASE%
if "%RP_PHASE%"=="feature" goto :feature
if not exist "%RP_UWF%" goto :failed
if "%RP_PHASE%"=="prepare" goto :prepare
call :exact "%RP_HOME%\fixture.id" "%RP_ID%" || goto :failed
if "%RP_PHASE%"=="capture" goto :capture
if "%RP_PHASE%"=="verify" goto :verify
goto :failed

:feature
call :logged "%RP_SYS%\dism.exe" /English /Online /Get-FeatureInfo /FeatureName:Client-UnifiedWriteFilter
if errorlevel 1 goto :failed
call :logged "%RP_SYS%\dism.exe" /English /Online /Enable-Feature /FeatureName:Client-UnifiedWriteFilter /All /NoRestart /LimitAccess
set "RP_RC=%ERRORLEVEL%"
if "%RP_RC%"=="3010" goto :done
if not "%RP_RC%"=="0" goto :failed
goto :done

:prepare
call :logged "%RP_UWF%" get-config || goto :failed
if exist "%RP_HOME%" goto :failed
mkdir "%RP_LIVE%" "%RP_POINTS%" || goto :failed
>"%RP_HOME%\fixture.id" echo %RP_ID%
>"%RP_LIVE%\state.txt" echo BASE
>"%RP_LIVE%\delete-me.txt" echo DELETE_ME_BASE
call :logged "%RP_SYS%\reg.exe" add "%RP_KEY%" /v Sample /t REG_SZ /d BASE /f || goto :failed
call :baseline || goto :failed
call :logged "%RP_UWF%" volume protect C: || goto :failed
call :logged "%RP_UWF%" overlay set-type disk || goto :failed
call :logged "%RP_UWF%" overlay set-size 2048 || goto :failed
call :logged "%RP_UWF%" file add-exclusion "%RP_POINTS%" || goto :failed
call :logged "%RP_UWF%" filter enable || goto :failed
call :logged "%RP_UWF%" get-config || goto :failed
goto :done

:capture
call :logged "%RP_UWF%" get-config || goto :failed
call :baseline || goto :failed
if exist "%RP_POINT%" goto :failed
>"%RP_LIVE%\state.txt" echo WORK
>"%RP_LIVE%\new.txt" echo NEW_ONLY
del /q "%RP_LIVE%\delete-me.txt" || goto :failed
call :logged "%RP_SYS%\reg.exe" add "%RP_KEY%" /v Sample /t REG_SZ /d WORK /f || goto :failed
call :work_files "%RP_LIVE%" || goto :failed
call :registry WORK || goto :failed
>COM1 echo RP_UWF_CURRENT:WORK
mkdir "%RP_POINT%" || goto :failed
copy /y "%RP_LIVE%\state.txt" "%RP_POINT%\state.txt" >nul || goto :failed
copy /y "%RP_LIVE%\new.txt" "%RP_POINT%\new.txt" >nul || goto :failed
copy /y "%RP_ACTION%uwf-reg.txt" "%RP_POINT%\registry.txt" >nul || goto :failed
>"%RP_POINT%\fixture.id" echo %RP_ID%
call :point || goto :failed
>COM1 echo RP_UWF_POINT_CAPTURED:WORK
call :snapshot_view
goto :done

:verify
call :logged "%RP_UWF%" get-config || goto :failed
call :baseline || goto :failed
>COM1 echo RP_UWF_CURRENT:BASE
call :point || goto :failed
>COM1 echo RP_UWF_POINT_SURVIVED:WORK
dir "%RP_POINTS%" >COM1 2>&1
set "RP_REBUILT=%RP_HOME%\RebuiltSample"
if exist "%RP_REBUILT%" goto :failed
mkdir "%RP_REBUILT%" || goto :failed
copy /y "%RP_POINT%\state.txt" "%RP_REBUILT%\state.txt" >nul || goto :failed
copy /y "%RP_POINT%\new.txt" "%RP_REBUILT%\new.txt" >nul || goto :failed
call :work_files "%RP_REBUILT%" || goto :failed
>COM1 echo RP_UWF_REBUILT:WORK
goto :done

:snapshot_view
if not exist "%RP_SYS%\diskshadow.exe" goto :no_diskshadow
rem This optional VSS read has no writer-consistency claim.
if exist "R:\nul" goto :letter_used
call :logged "%RP_SYS%\diskshadow.exe" /s "%RP_ACTION%rp-vss.dsh"
call :exact "R:\SeedRe-UwfLab\fixture.id" "%RP_ID%" || goto :no_snapshot
call :work_files "R:\SeedRe-UwfLab\ProtectedSample"
if not errorlevel 1 goto :snapshot_work
call :exact "R:\SeedRe-UwfLab\ProtectedSample\state.txt" BASE || goto :snapshot_mixed
call :exact "R:\SeedRe-UwfLab\ProtectedSample\delete-me.txt" DELETE_ME_BASE || goto :snapshot_mixed
if exist "R:\SeedRe-UwfLab\ProtectedSample\new.txt" goto :snapshot_mixed
>COM1 echo RP_UWF_VSS:BASE
goto :snapshot_cleanup
:snapshot_work
>COM1 echo RP_UWF_VSS:WORK
goto :snapshot_cleanup
:snapshot_mixed
>COM1 echo RP_UWF_VSS:MIXED
:snapshot_cleanup
rem Existing drive letters are never reused; this one also passed the fixture token.
call :logged "%RP_SYS%\diskshadow.exe" /s "%RP_ACTION%rp-del.dsh"
if exist "R:\nul" >COM1 echo RP_UWF_VSS_CLEANUP:UNKNOWN
exit /b 0
:no_diskshadow
>COM1 echo RP_UWF_VSS:TOOL_UNAVAILABLE
exit /b 0
:letter_used
>COM1 echo RP_UWF_VSS:LETTER_ALREADY_IN_USE
exit /b 0
:no_snapshot
>COM1 echo RP_UWF_VSS:NO_VERIFIED_VIEW
exit /b 0

:exact
"%RP_SYS%\findstr.exe" /L /X /C:"%~2" "%~1" >nul 2>&1
exit /b %ERRORLEVEL%

:baseline
call :exact "%RP_LIVE%\state.txt" BASE || exit /b 1
call :exact "%RP_LIVE%\delete-me.txt" DELETE_ME_BASE || exit /b 1
if exist "%RP_LIVE%\new.txt" exit /b 1
call :registry BASE
exit /b %ERRORLEVEL%

:work_files
call :exact "%~1\state.txt" WORK || exit /b 1
call :exact "%~1\new.txt" NEW_ONLY || exit /b 1
if exist "%~1\delete-me.txt" exit /b 1
exit /b 0

:registry
"%RP_SYS%\reg.exe" query "%RP_KEY%" /v Sample >"%RP_ACTION%uwf-reg.txt" 2>&1 || exit /b 1
"%RP_SYS%\findstr.exe" /L /E /C:" %~1" "%RP_ACTION%uwf-reg.txt" >nul
exit /b %ERRORLEVEL%

:point
call :exact "%RP_POINT%\fixture.id" "%RP_ID%" || exit /b 1
call :work_files "%RP_POINT%" || exit /b 1
"%RP_SYS%\findstr.exe" /L /E /C:" WORK" "%RP_POINT%\registry.txt" >nul
exit /b %ERRORLEVEL%

:logged
>COM1 echo RP_UWF_COMMAND:%*
%* >"%RP_ACTION%uwf-cmd.txt" 2>&1
set "RP_STEP_RC=%ERRORLEVEL%"
type "%RP_ACTION%uwf-cmd.txt" >COM1
>COM1 echo RP_UWF_RC:%RP_STEP_RC%
exit /b %RP_STEP_RC%

:done
>COM1 echo RP_UWF_RESULT:%RP_PHASE%:OK
goto :restart
:failed
>COM1 echo RP_UWF_RESULT:%RP_PHASE%:FAILED
:restart
"%RP_SYS%\shutdown.exe" /r /t 0 /f
exit /b %ERRORLEVEL%
