@echo off
rem Builds the op parity probe into <worktree>\.build\op_parity (cl + FXC + DXC from the Windows SDK; a few seconds).
call "G:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
set O=%~dp0..\..\.build\op_parity
if not exist "%O%" mkdir "%O%"
set SDK=C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64
"%SDK%\fxc.exe" /nologo /T cs_5_0 /E CSOp /O3 /WX /Gis /D SHADOW_D3D11=1 /Fo "%O%\op_parity_11.cso" "%~dp0op_parity.hlsl" || exit /b 1
"%SDK%\dxc.exe" -nologo -T cs_6_6 -E CSOp -O3 -WX -HV 2021 -Gis -D SHADOW_DXIL=1 -Fo "%O%\op_parity_12.cso" "%~dp0op_parity.hlsl" || exit /b 1
"%SDK%\fxc.exe" /nologo /T vs_5_0 /E VSFull /O3 /WX /Fo "%O%\pattern_vs_11.cso" "%~dp0sample_pattern.hlsl" >nul || exit /b 1
"%SDK%\fxc.exe" /nologo /T ps_5_0 /E PSPattern /O3 /WX /Fo "%O%\pattern_ps_11.cso" "%~dp0sample_pattern.hlsl" >nul || exit /b 1
"%SDK%\dxc.exe" -nologo -T vs_6_6 -E VSFull -O3 -WX -HV 2021 -D SHADOW_DXIL=1 -Fo "%O%\pattern_vs_12.cso" "%~dp0sample_pattern.hlsl" || exit /b 1
"%SDK%\dxc.exe" -nologo -T ps_6_6 -E PSPattern -O3 -WX -HV 2021 -D SHADOW_DXIL=1 -Fo "%O%\pattern_ps_12.cso" "%~dp0sample_pattern.hlsl" || exit /b 1
"%SDK%\fxc.exe" /nologo /T vs_5_0 /E VSInterp /O3 /WX /Fo "%O%\interp_vs_11.cso" "%~dp0sample_pattern.hlsl" >nul || exit /b 1
"%SDK%\fxc.exe" /nologo /T ps_5_0 /E PSInterp /O3 /WX /Fo "%O%\interp_ps_11.cso" "%~dp0sample_pattern.hlsl" >nul || exit /b 1
"%SDK%\dxc.exe" -nologo -T vs_6_6 -E VSInterp -O3 -WX -HV 2021 -D SHADOW_DXIL=1 -Fo "%O%\interp_vs_12.cso" "%~dp0sample_pattern.hlsl" || exit /b 1
"%SDK%\dxc.exe" -nologo -T ps_6_6 -E PSInterp -O3 -WX -HV 2021 -D SHADOW_DXIL=1 -Fo "%O%\interp_ps_12.cso" "%~dp0sample_pattern.hlsl" || exit /b 1
cl /nologo /std:c++20 /EHsc /O2 /W3 /Fe"%O%\op_parity.exe" /Fo"%O%\\" "%~dp0op_parity.cpp" d3d11.lib d3d12.lib dxgi.lib || exit /b 1
echo built %O%\op_parity.exe
