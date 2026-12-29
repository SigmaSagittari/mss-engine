@echo off
setlocal EnableExtensions DisableDelayedExpansion
pushd "%~dp0" || exit /b 1

set "project=vs\mss.vcxproj"
set "filters=%project%.filters"
set "scratch=%TEMP%\mss-sync-vs-%RANDOM%-%RANDOM%"
if not exist "%project%" goto :failed
mkdir "%scratch%" || goto :failed
set "scratchCreated=1"

for /f "tokens=2 delims=:" %%C in ('chcp') do for %%P in (%%C) do set "savedCodePage=%%P"
chcp 65001 >nul || goto :failed

set "prefix=%CD%\code\"
set /a prefixLength=0
:countPrefix
if defined prefix (
    set "prefix=%prefix:~1%"
    set /a prefixLength+=1
    goto :countPrefix
)

dir /a:-d /b /s code > "%scratch%\absolute" || goto :failed
> "%scratch%\paths" (
    for /f "usebackq delims=" %%F in ("%scratch%\absolute") do (
        set "file=%%F"
        call :listSource
    )
)
sort /l C "%scratch%\paths" /o "%scratch%\sorted" || goto :failed
type nul > "%scratch%\folders"
for /f "usebackq delims=" %%F in ("%scratch%\sorted") do (
    set "relative=%%F"
    call :writeItems
)
sort /l C "%scratch%\folders" /o "%scratch%\sorted-folders" || goto :failed

type nul > "%scratch%\guids"
set "existingFilter="
if exist "%filters%" (
    (
        for /f "delims=" %%L in ('findstr /l /c:"<Filter Include=" /c:"<UniqueIdentifier>" "%filters%"') do (
            set "line=%%L"
            call :readGuid
        )
    ) > "%scratch%\guids"
)
> "%scratch%\url-namespace.hex" echo 6ba7b8119dad11d180b400c04fd430c8
certutil -f -decodehex "%scratch%\url-namespace.hex" "%scratch%\url-namespace" 12 >nul || goto :failed

call :findGroups || goto :failed
call :renderProject > "%scratch%\project" || goto :failed
call :renderFilters > "%scratch%\filters" || goto :failed
for %%F in (project filters) do (
    findstr /x /l /c:"</Project>" "%scratch%\%%F" >nul || goto :failed
)
fc /b "%scratch%\project" "%project%" >nul 2>&1
if errorlevel 1 (
    copy /y "%scratch%\project" "%project%" >nul || goto :failed
)
fc /b "%scratch%\filters" "%filters%" >nul 2>&1
if errorlevel 1 (
    copy /y "%scratch%\filters" "%filters%" >nul || goto :failed
)

set "counts="
for %%T in (ClCompile ClInclude None) do call :countItems %%T
echo Synced VS project:%counts%
call :cleanup
exit /b 0

:listSource
setlocal EnableDelayedExpansion
set "path=\!file:~%prefixLength%!"
if not "!path:\.git\=!"=="!path!" exit /b 0
if not "!path:\__pycache__\=!"=="!path!" exit /b 0
for %%F in ("!file!") do (
    for %%E in (.pyc .pyo .o .obj .exe .dll .lib .pdb) do if /i "%%~xF"=="%%E" exit /b 0
    for %%N in (.gitattributes .gitignore .gitkeep .DS_Store) do if "%%~nxF"=="%%N" exit /b 0
)
if /i "!path!"=="\ui\web\mss.js" exit /b 0
if /i "!path!"=="\ui\web\mss.wasm" exit /b 0
set "path=!path:~1!"
echo(!path:\=/!
exit /b 0

:writeItems
setlocal DisableDelayedExpansion
set "relative=%relative:/=\%"
for %%F in ("code\%relative%") do (
    set "directory=%%~dpF"
    set "extension=%%~xF"
)
setlocal EnableDelayedExpansion
set "tag=None"
if /i "!extension!"==".h" set "tag=ClInclude"
if /i "!extension!"==".cpp" (
    if "!relative!"=="main.cpp" set "tag=ClCompile"
    for /f "tokens=1 delims=\" %%D in ("!relative!") do (
        for %%R in (algo core game ui) do if "%%D"=="%%R" set "tag=ClCompile"
    )
)
set "item=..\code\!relative:&=&amp;!"
set "folder=!directory:~%prefixLength%,-1!"
set "folderXml=!folder:&=&amp;!"
>> "%scratch%\!tag!.project" echo(    ^<!tag! Include="!item!" /^>
if not defined folder (
    >> "%scratch%\!tag!.filters" echo(    ^<!tag! Include="!item!" /^>
    exit /b 0
)
(
    echo(    ^<!tag! Include="!item!"^>
    echo(      ^<Filter^>!folderXml!^</Filter^>
    echo(    ^</!tag!^>
) >> "%scratch%\!tag!.filters"
setlocal DisableDelayedExpansion
:parents
if not defined folder exit /b 0
setlocal EnableDelayedExpansion
>> "%scratch%\folders" echo(!folder!
endlocal
for %%D in ("code\%folder%") do set "directory=%%~dpD"
setlocal EnableDelayedExpansion
set "parent=!directory:~%prefixLength%,-1!"
endlocal & set "folder=%parent%"
goto :parents

:readGuid
setlocal EnableDelayedExpansion
if not "!line:<Filter Include=!"=="!line!" (
    for /f tokens^=2^ delims^=^" %%F in ("!line!") do (
        endlocal
        set "existingFilter=%%F"
        exit /b 0
    )
)
if defined existingFilter if not "!line:<UniqueIdentifier>=!"=="!line!" (
    set "guid=!line:*<UniqueIdentifier>=!"
    set "guid=!guid:</UniqueIdentifier>=!"
    for /f %%G in ("!guid!") do echo(!existingFilter!^|%%G
)
exit /b 0

:findGroups
setlocal EnableDelayedExpansion
set "start="
set "fileGroup="
set "anchor="
set "targets="
type nul > "%scratch%\groups"
for /f "tokens=1,* delims=:" %%A in ('findstr /n /l /c:"<ItemGroup" /c:"</ItemGroup>" /c:"<ClCompile Include=" /c:"<ClInclude Include=" /c:"<None Include=" /c:"<ItemDefinitionGroup>" /c:"Microsoft.Cpp.targets" "%project%"') do (
    set "line=%%B"
    if not "!line:<ItemGroup=!"=="!line!" (
        set "start=%%A"
        set "fileGroup="
        if not "!line:ProjectConfigurations=!"=="!line!" set "start="
    )
    if defined start (
        if not "!line:<ClCompile Include=!"=="!line!" set "fileGroup=1"
        if not "!line:<ClInclude Include=!"=="!line!" set "fileGroup=1"
        if not "!line:<None Include=!"=="!line!" set "fileGroup=1"
    )
    if not "!line:</ItemGroup>=!"=="!line!" (
        if defined fileGroup >> "%scratch%\groups" echo !start! %%A
        set "start="
        set "fileGroup="
    )
    if not defined anchor if not "!line:<ItemDefinitionGroup>=!"=="!line!" set "anchor=%%A"
    if not "!line:Microsoft.Cpp.targets=!"=="!line!" set "targets=%%A"
)
if not defined anchor set "anchor=!targets!"
if not defined anchor exit /b 1
endlocal & set "anchor=%anchor%"
exit /b 0

:renderProject
setlocal DisableDelayedExpansion
set "omit="
for /f "usebackq tokens=1,2" %%A in ("%scratch%\groups") do set "groupEnd_%%A=%%B"
for /f "delims=" %%L in ('findstr /n "^" "%project%"') do (
    set "numbered=%%L"
    call :writeProjectLine
)
exit /b 0

:writeProjectLine
setlocal EnableDelayedExpansion
for /f "tokens=1 delims=:" %%N in ("!numbered!") do (
    if defined groupEnd_%%N set "omit=!groupEnd_%%N!"
    if "%%N"=="%anchor%" for %%T in (ClCompile ClInclude None) do if exist "%scratch%\%%T.project" (
        echo(  ^<ItemGroup^>
        type "%scratch%\%%T.project"
        echo(  ^</ItemGroup^>
    )
    if not defined omit echo(!numbered:*:=!
    if "%%N"=="!omit!" set "omit="
)
endlocal & set "omit=%omit%"
exit /b 0

:renderFilters
setlocal DisableDelayedExpansion
set "previous="
echo(^<?xml version="1.0" encoding="utf-8"?^>
echo(^<Project xmlns="http://schemas.microsoft.com/developer/msbuild/2003" ToolsVersion="4.0"^>
echo(  ^<ItemGroup^>
for /f "usebackq delims=" %%F in ("%scratch%\sorted-folders") do (
    set "folder=%%F"
    call :writeFilter
    if errorlevel 1 exit /b 1
)
echo(  ^</ItemGroup^>
echo(  ^<ItemGroup^>
for %%T in (ClCompile ClInclude None) do if exist "%scratch%\%%T.filters" type "%scratch%\%%T.filters"
echo(  ^</ItemGroup^>
echo(^</Project^>
exit /b 0

:writeFilter
setlocal EnableDelayedExpansion
if "!folder!"=="!previous!" exit /b 0
set "name=!folder:&=&amp;!"
set "guid="
findstr /b /l /c:"!name!|" "%scratch%\guids" > "%scratch%\matching-guid"
for /f "usebackq tokens=2 delims=|" %%G in ("%scratch%\matching-guid") do set "guid=%%G"
if not defined guid (
    call :makeGuid
    if errorlevel 1 exit /b 1
)
echo(    ^<Filter Include="!name!"^>
echo(      ^<UniqueIdentifier^>!guid!^</UniqueIdentifier^>
echo(    ^</Filter^>
endlocal & set "previous=%folder%"
exit /b 0

:makeGuid
rem Keep the UUIDv5 namespace and input used by the previous synchronizer.
< nul > "%scratch%\guid-name" set /p "=mss-engine/filter/!folder!"
copy /b "%scratch%\url-namespace"+"%scratch%\guid-name" "%scratch%\guid-input" >nul || exit /b 1
certutil -hashfile "%scratch%\guid-input" SHA1 > "%scratch%\guid-hash" || exit /b 1
set "hash="
for /f "usebackq skip=1 delims=" %%H in ("%scratch%\guid-hash") do if not defined hash set "hash=%%H"
for %%C in (A B C D E F) do set "hash=!hash:%%C=%%C!"
set /a "variant=0x!hash:~16,1! & 3"
set "variants=89AB"
for %%V in (!variant!) do set "guid={!hash:~0,8!-!hash:~8,4!-5!hash:~13,3!-!variants:~%%V,1!!hash:~17,3!-!hash:~20,12!}"
exit /b 0

:countItems
set "count=0"
if exist "%scratch%\%~1.project" for /f %%N in ('find /c /v "" ^< "%scratch%\%~1.project"') do set "count=%%N"
set "counts=%counts% %~1=%count%"
exit /b 0

:failed
echo VS project sync failed. 1>&2
call :cleanup
pause
exit /b 1

:cleanup
if defined savedCodePage chcp %savedCodePage% >nul
if defined scratchCreated (
    del /q "%scratch%\*" >nul 2>&1
    rd "%scratch%"
)
popd
exit /b 0
