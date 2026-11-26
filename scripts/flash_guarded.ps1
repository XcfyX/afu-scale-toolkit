<#
.SYNOPSIS
    本项目唯一允许的烧录入口：先按 eFuse MAC 校验板子，再调用 PlatformIO 烧录。

.DESCRIPTION
    禁止直接执行 `pio run -t upload` / `esptool ... write-flash`。
    本脚本会遍历在线串口、读取每块板的 eFuse Base MAC，只允许
    .esp-board-lock.json 中 allowed_efuse_mac 那一块通过；
    命中黑名单（MiBot）或找不到白名单板时直接 exit 1，不会写任何东西。

.EXAMPLE
    .\scripts\flash_guarded.ps1 -CheckOnly
    只做只读匹配检测，不烧录。

.EXAMPLE
    .\scripts\flash_guarded.ps1
    校验通过后烧录 firmware。

.EXAMPLE
    .\scripts\flash_guarded.ps1 -Target erase
    校验通过后整片擦除（危险操作，仍需 MAC 校验）。
#>
[CmdletBinding()]
param(
    [switch]$CheckOnly,
    [ValidateSet('upload', 'erase', 'uploadfs')]
    [string]$Target = 'upload',
    [string]$PythonPath,
    [string]$PioPath
)

$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot  = Split-Path -Parent $scriptDir
$guard     = Join-Path $scriptDir 'board_guard.py'
$fwDir     = Join-Path $repoRoot 'firmware'

if (-not (Test-Path $guard)) {
    Write-Host "[guard] 找不到 $guard" -ForegroundColor Red
    exit 1
}

# ---- 找 python ----
$py = $PythonPath
if (-not $py) {
    $cmd = Get-Command python -ErrorAction SilentlyContinue
    if ($cmd) { $py = $cmd.Source }
}
if (-not $py) {
    Write-Host "[guard] 找不到 python，请用 -PythonPath 指定" -ForegroundColor Red
    exit 2
}

# ---- 第一步：只读校验 ----
Write-Host ""
Write-Host "== 板级校验（只读 read-mac，不写 Flash/NVS）==" -ForegroundColor Cyan
& $py $guard --check
$code = $LASTEXITCODE
if ($code -ne 0) {
    Write-Host ""
    Write-Host "[guard] 校验未通过（exit $code），已拒绝烧录。" -ForegroundColor Red
    Write-Host "[guard] 请确认白名单板已插好，且 MiBot 板不在被误选之列。" -ForegroundColor Red
    exit $code
}

if ($CheckOnly) {
    Write-Host ""
    Write-Host "[guard] -CheckOnly：只读检测通过，未执行烧录。" -ForegroundColor Green
    exit 0
}

# ---- 解析出白名单板端口 ----
$port = (& $py $guard --resolve).Trim()
if ($LASTEXITCODE -ne 0 -or -not $port) {
    Write-Host "[guard] 端口解析失败，已拒绝烧录。" -ForegroundColor Red
    exit 1
}
Write-Host "[guard] 目标端口：$port" -ForegroundColor Green

# ---- 找 pio ----
if (-not $PioPath) {
    $cmd = Get-Command pio -ErrorAction SilentlyContinue
    if ($cmd) { $PioPath = $cmd.Source }
}
if (-not $PioPath) {
    $candidates = @(
        (Join-Path $env:USERPROFILE '.platformio\penv\Scripts\pio.exe'),
        'C:\Users\chenf\.workbuddy\binaries\python\versions\3.13.12\Scripts\pio.exe'
    )
    foreach ($c in $candidates) {
        if (Test-Path $c) { $PioPath = $c; break }
    }
}
if (-not $PioPath) {
    Write-Host "[guard] 找不到 pio，请用 -PioPath 指定" -ForegroundColor Red
    exit 2
}

# ---- 烧录 ----
Write-Host ""
Write-Host "== 开始 $Target（端口 $port）==" -ForegroundColor Cyan
& $PioPath run -d $fwDir -t $Target --upload-port $port
exit $LASTEXITCODE
