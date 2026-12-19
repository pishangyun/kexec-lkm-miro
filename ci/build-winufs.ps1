param(
    [string]$Root = "",
    [string]$Wdk = "",
    [string]$SdkInclude = "",
    [string]$Out = ""
)
$ErrorActionPreference = 'Stop'
if (-not $Root) { $Root = Join-Path (Get-Location) 'winufs-src' }
if (-not $Out) { $Out = Join-Path (Get-Location) 'out-winufs' }
if (-not $Wdk) { $Wdk = Join-Path $env:RUNNER_TEMP 'w\wdk\microsoft.windows.wdk.arm64\c' }
if (-not $SdkInclude) { $SdkInclude = Join-Path $env:RUNNER_TEMP 'w\sdkroot\Include\10.0.26100.0' }
$ver = '10.0.26100.0'
$clang = (Get-Command clang.exe -ErrorAction SilentlyContinue).Source
if (-not $clang) { $clang = 'C:\Program Files\LLVM\bin\clang.exe' }
$lld = (Get-Command lld-link.exe -ErrorAction SilentlyContinue).Source
if (-not $lld) { $lld = 'C:\Program Files\LLVM\bin\lld-link.exe' }
if (-not (Test-Path $clang)) { throw 'clang not found' }
if (-not (Test-Path $lld)) { throw 'lld-link not found' }
& $clang --version | Select-Object -First 2
$inc = Join-Path $Wdk "Include\$ver"
$lib = Join-Path $Wdk "Lib\$ver\km\arm64"
if (-not (Test-Path (Join-Path $inc 'km\ntddk.h'))) { throw "WDK km headers not found at $inc" }
New-Item -ItemType Directory -Force $Out | Out-Null
$obj = Join-Path $Out 'obj'
New-Item -ItemType Directory -Force $obj | Out-Null
$srcDir = Join-Path $Root 'src'
$sources = Get-ChildItem (Join-Path $srcDir '*.c')
# clang driver (not clang-cl): uke_ufs_smc.c contains GNU-style register asm for the SMC conduit,
# which is why upstream's Makefile uses the clang driver; build.py's stale MSVC file list cannot link it.
$cflags = @(
    '--target=aarch64-pc-windows-msvc', '-fms-extensions', '-fms-compatibility', '-ffreestanding',
    '-O2', '-fno-stack-protector',
    '-Wno-unused-parameter', '-Wno-microsoft-anon-tag', '-Wno-pragma-pack', '-Wno-ignored-pragma-intrinsic',
    '-Wno-unknown-pragmas', '-Wno-nonportable-include-path', '-Wno-microsoft-enum-forward-reference',
    '-isystem', (Join-Path $inc 'km'), '-isystem', (Join-Path $inc 'shared'),
    '-isystem', (Join-Path $inc 'km\crt'), '-isystem', (Join-Path $SdkInclude 'shared'),
    '-I', $srcDir, '-D_ARM64_', '-DARM64', '-DUKE_KERNEL_BUILD=1',
    '-DNTDDI_VERSION=0x0A00000C', '-D_WIN32_WINNT=0x0A00'
)
$objs = @()
foreach ($s in $sources) {
    $o = Join-Path $obj ($s.BaseName + '.obj')
    Write-Host "CC $($s.Name)"
    & $clang @cflags -c $s.FullName -o $o
    if ($LASTEXITCODE) { throw "compile failed: $($s.Name)" }
    $objs += $o
}
Write-Host "LINK using $lld"
& $lld --version 2>&1 | Select-Object -First 2
Push-Location $Out
try {
    $link = @(
        '/nologo', '/machine:arm64', '/driver', '/kernel', '/subsystem:native',
        '/entry:DriverEntry', '/nodefaultlib', '/integritycheck', '/dynamicbase', '/nxcompat',
        '/out:winufs_unsigned.sys'
    ) + $objs + @((Join-Path $lib 'storport.lib'))
    & $lld @link
    if ($LASTEXITCODE) { throw 'link failed' }
} finally {
    Pop-Location
}
Copy-Item (Join-Path $Root 'packaging\winufs.inf') (Join-Path $Out 'winufs.inf') -Force
Copy-Item (Join-Path $Out 'winufs_unsigned.sys') (Join-Path $Out 'winufs.sys') -Force
$f = Get-Item (Join-Path $Out 'winufs.sys')
"winufs.sys: $($f.Length) bytes sha256=$((Get-FileHash $f.FullName -Algorithm SHA256).Hash.ToLower())"
$readobj = (Get-Command llvm-readobj.exe -ErrorAction SilentlyContinue).Source
if ($readobj) {
    & $readobj --coff-imports $f.FullName 2>&1 | Select-String -Pattern 'Name: ' | ForEach-Object { $_.Line.Trim() }
}
