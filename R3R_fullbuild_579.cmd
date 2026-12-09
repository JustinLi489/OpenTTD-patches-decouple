@echo off
rem R3R (round 579): FULL rebuild of the internal test tree (build\, probes ON).
rem Sandbox blocks reg.exe, so vcvars64 cannot import the Windows SDK.
rem INCLUDE/LIB are supplied by hand instead (proven 2026-12-08).
set "VC=D:\VISUAL STUDIO\MAIN PACK\VC\Tools\MSVC\14.51.36231"
set "SDK=C:\Program Files (x86)\Windows Kits\10"
set "INCLUDE=%VC%\include;%SDK%\Include\10.0.26100.0\ucrt;%SDK%\Include\10.0.26100.0\um;%SDK%\Include\10.0.26100.0\shared;%SDK%\Include\10.0.26100.0\winrt;%SDK%\Include\10.0.26100.0\cppwinrt"
set "LIB=%VC%\lib\x64;%SDK%\Lib\10.0.26100.0\ucrt\x64;%SDK%\Lib\10.0.26100.0\um\x64"
set "PATH=%VC%\bin\Hostx64\x64;D:\gcc new\mingw64\bin;%PATH%"
cd /d "D:\sourcecode of JGRPP"
"D:\gcc new\mingw64\bin\ninja.exe" -C build -j6 openttd.exe
