@echo off
setlocal
cd /d "%~dp0"

where cl.exe >nul 2>nul || (echo cl.exe not found - use the x64 Native Tools prompt & exit /b 1)
where rc.exe >nul 2>nul || (echo rc.exe not found & exit /b 1)

rem Resources
rc /nologo /fo lets_get_on_with_it.res lets_get_on_with_it.rc
if errorlevel 1 (echo RC FAILED & exit /b 1)

rem DLL and map
cl /nologo /LD /O2 /EHsc /W4 /w14459 lets_get_on_with_it.cpp ^
   lets_get_on_with_it.res ^
   /link /OUT:lets_get_on_with_it.dll /MAP:lets_get_on_with_it.map
if errorlevel 1 (echo BUILD FAILED & exit /b 1)

del /q lets_get_on_with_it.obj lets_get_on_with_it.exp ^
       lets_get_on_with_it.lib lets_get_on_with_it.res 2>nul

echo.
echo Built lets_get_on_with_it.dll
exit /b 0
