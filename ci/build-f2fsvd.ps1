param(
    [string]$Root = "",
    [string]$SdkInclude = "",
    [string]$Wdk = "",
    [string]$Out = ""
)
$ErrorActionPreference = 'Stop'
if (-not $Root) { $Root = Join-Path (Get-Location) 'winf2fs-src' }
if (-not $Out) { $Out = Join-Path (Get-Location) 'out-f2fsvd' }
if (-not $Wdk) { $Wdk = Join-Path $env:RUNNER_TEMP 'w\wdk\microsoft.windows.wdk.arm64\c' }
if (-not $SdkInclude) { $SdkInclude = Join-Path $env:RUNNER_TEMP 'w\sdkroot\Include\10.0.26100.0' }
$ver = '10.0.26100.0'
$clang = (Get-Command clang-cl.exe -ErrorAction SilentlyContinue).Source
if (-not $clang) { $clang = 'C:\Program Files\LLVM\bin\clang-cl.exe' }
$lld = (Get-Command lld-link.exe -ErrorAction SilentlyContinue).Source
if (-not $lld) { $lld = 'C:\Program Files\LLVM\bin\lld-link.exe' }
if (-not (Test-Path $clang)) { throw "clang-cl not found" }
if (-not (Test-Path $lld)) { throw "lld-link not found" }
& $clang --version | Select-Object -First 2
$inc = Join-Path $Wdk "Include\$ver"
$lib = Join-Path $Wdk "Lib\$ver\km\arm64"
if (-not (Test-Path (Join-Path $inc 'km\ntddk.h'))) { throw "WDK km headers not found at $inc" }
New-Item -ItemType Directory -Force $Out | Out-Null
$obj = Join-Path $Out 'obj'
New-Item -ItemType Directory -Force $obj | Out-Null
$sources = @()
$sources += Get-ChildItem (Join-Path $Root 'core\*.c')
$sources += Get-ChildItem (Join-Path $Root 'driver\common\*.c')
$sources += Get-Item (Join-Path $Root 'boot\bootdisk.c')
$sources += Get-ChildItem (Join-Path $Root 'boot\vd\*.c')
$cflags = @(
    '--target=aarch64-pc-windows-msvc', '/nologo', '/c', '/kernel', '/GS-', '/guard:cf',
    '/Gy', '/Gw', '/O2', '/Z7', '/W4', '/Zl', '/Zc:wchar_t',
    '-Wno-unused-parameter', '-Wno-microsoft-anon-tag', '-Wno-pragma-pack',
    '-Wno-ignored-pragma-intrinsic', '-Wno-unknown-pragmas', '-Wno-nonportable-include-path',
    '-Wno-microsoft-enum-forward-reference',
    '/D_ARM64_', '/DARM64', '/D_WIN64', '/D_KERNEL_MODE', '/DNTDDI_VERSION=0x0A000010',
    '/D_WIN32_WINNT=0x0A00', '/DPOOL_NX_OPTIN=1', '/DPOOL_ZERO_DOWN_LEVEL_SUPPORT=1',
    '/DWINF2FS_KERNEL=1',
    '-imsvc', (Join-Path $inc 'km'), '-imsvc', (Join-Path $inc 'km\crt'),
    '-imsvc', (Join-Path $inc 'shared'), '-imsvc', (Join-Path $inc 'ucrt'),
    '-imsvc', (Join-Path $SdkInclude 'shared'), '-imsvc', (Join-Path $SdkInclude 'ucrt'),
    '/I' + (Join-Path $Root 'core'), '/I' + (Join-Path $Root 'driver\common'),
    '/I' + (Join-Path $Root 'boot'), '/I' + (Join-Path $Root 'boot\vd')
)
$objs = @()
foreach ($s in $sources) {
    $o = Join-Path $obj ($s.BaseName + '.obj')
    Write-Host "CC $($s.Name)"
    & $clang @cflags $s.FullName "/Fo$o"
    if ($LASTEXITCODE) { throw "compile failed: $($s.Name)" }
    $objs += $o
}
foreach ($l in 'ntoskrnl.lib', 'hal.lib', 'libcntpr.lib', 'BufferOverflowFastFailK.lib') {
    $p = Join-Path $lib $l
    if (-not (Test-Path $p)) { Write-Warning "missing lib $p" }
}
$outSys = Join-Path $Out 'f2fsvd.sys'
New-Item -ItemType Directory -Force $Out | Out-Null
Write-Host "LINK using $lld"
& $lld --version 2>&1 | Select-Object -First 2
# Run the linker from the output directory with relative output names; this avoids
# path/argument quirks when the runner workspace is long.
Push-Location $Out
try {
    $link = @(
        '/nologo', '/machine:arm64', '/driver', '/kernel', '/subsystem:native,10.0',
        '/entry:DriverEntry', '/nodefaultlib', '/dynamicbase', '/nxcompat', '/tsaware:no',
        '/guard:cf', '/opt:ref,icf', '/merge:.edata=.rdata', '/debug', '/release',
        '/section:.text,PRE', '/section:.rdata,PR', '/section:.data,PRW', '/section:.pdata,PR',
        '/pdb:f2fsvd.pdb', '/out:f2fsvd.sys'
    ) + $objs + @(
        (Join-Path $lib 'ntoskrnl.lib'), (Join-Path $lib 'hal.lib'),
        (Join-Path $lib 'libcntpr.lib'), (Join-Path $lib 'BufferOverflowFastFailK.lib')
    )
    Write-Host ("ARGS " + ($link -join ' '))
    & $lld @link
    if ($LASTEXITCODE) { throw 'link failed' }
} finally {
    Pop-Location
}
$f = Get-Item $outSys
"f2fsvd.sys: $($f.Length) bytes sha256=$((Get-FileHash $f.FullName -Algorithm SHA256).Hash.ToLower())"
