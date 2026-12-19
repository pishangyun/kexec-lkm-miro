@echo off
setlocal
set "log=%SystemDrive%\miro-pe.log"
> "%log%" echo MIRO_PE phase=start
>> "%log%" echo SystemDrive=%SystemDrive% SystemRoot=%SystemRoot% arch=%PROCESSOR_ARCHITECTURE% date=%DATE% %TIME%
>> "%log%" echo --- diskpart list disk (before wpeinit)
(echo list disk) | diskpart >> "%log%" 2>&1
>> "%log%" echo --- wpeinit
wpeinit >> "%log%" 2>&1
>> "%log%" echo --- sc query winufs / f2fsvd / storufs
sc.exe query winufs >> "%log%" 2>&1
sc.exe query f2fsvd >> "%log%" 2>&1
sc.exe query storufs >> "%log%" 2>&1
>> "%log%" echo --- pnputil connected SCSIAdapter
pnputil /enum-devices /connected /class SCSIAdapter /services /drivers >> "%log%" 2>&1
>> "%log%" echo --- diskpart list volume
(echo list volume) | diskpart >> "%log%" 2>&1
>> "%log%" echo --- dir X:\ and dir C:\
dir X:\ >> "%log%" 2>&1
dir C:\ >> "%log%" 2>&1
>> "%log%" echo --- dir winufs.sys on X:
dir X:\Windows\System32\drivers\winufs.sys >> "%log%" 2>&1
>> "%log%" echo MIRO_PE phase=done
type "%log%"
endlocal
