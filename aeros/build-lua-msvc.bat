@echo off
if not exist bin\lua mkdir bin\lua
del /Q bin\lua\*.obj >nul 2>&1
echo [Lua 5.4.7] Compiling C99 core library...
for %%f in (lapi lauxlib lbaselib lcode lcorolib lctype ldblib ldebug ldo ldump lfunc lgc linit liolib llex lmathlib lmem loadlib lobject lopcodes loslib lparser lstate lstring lstrlib ltable ltablib ltm lundump lutf8lib lvm lzio) do (
    cl /nologo /c /MD /O2 /TC /I"..\libs\lua" "..\libs\lua\%%f.c" /Fo:bin\lua\%%f.obj
    if errorlevel 1 exit /b 1
)
lib /nologo /OUT:bin\lua54.lib bin\lua\*.obj
if errorlevel 1 exit /b 1
echo [Lua 5.4.7] Built bin\lua54.lib
