param(
    [switch]$Boot, [switch]$NoDashboard, [int]$Port = 8080,
    [string]$QnxSdpDir = $env:QNX_SDP_DIR,
    [string]$QemuBin = $env:QEMU_BIN,
    [string]$TargetDir = $env:QNX_TARGET_DIR,
    [string]$TargetHost = $(if ($env:AEGIS_TARGET_HOST) { $env:AEGIS_TARGET_HOST } else { '127.0.0.1' }),
    [ValidateRange(1,65535)][int]$TargetPort = $(if ($env:AEGIS_TARGET_PORT) { $env:AEGIS_TARGET_PORT } else { 2222 })
)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
function Find-Tool([string[]]$Names, [string[]]$Fallbacks = @()) {
    foreach ($name in $Names) {
        $tool = Get-Command $name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($tool) { return $tool.Source }
    }
    foreach ($path in $Fallbacks) { if ($path -and (Test-Path -LiteralPath $path -PathType Leaf)) { return $path } }
    throw "Required tool not found: $($Names -join ' / '). Add it to PATH."
}
function Null-Device([string]$Tool) {
    if ($Tool -match '(?i)(msys|cygwin|[/\\]usr[/\\]bin[/\\])') { return '/dev/null' }
    return 'NUL'
}
function Ssh-Options([string]$Tool) {
    $nullDevice = Null-Device $Tool
    return @('-F',$nullDevice,'-c','aes128-ctr','-o','MACs=hmac-sha2-256','-o','StrictHostKeyChecking=no',
             '-o',"UserKnownHostsFile=$nullDevice",'-o','BatchMode=yes','-o','ConnectTimeout=30')
}
$ssh = Find-Tool @('ssh') @((Join-Path $env:SystemRoot 'System32/OpenSSH/ssh.exe'))
$scp = Find-Tool @('scp') @((Join-Path $env:SystemRoot 'System32/OpenSSH/scp.exe'))
$options = Ssh-Options $ssh
$scpOptions = Ssh-Options $scp
$destination = "root@$TargetHost"
if ($TargetHost -notmatch '^[a-zA-Z0-9][a-zA-Z0-9.:-]*$') { throw 'TargetHost must be a hostname or IP address.' }
if ($TargetHost.Contains(':')) { $scpDestination = "root@[$TargetHost]:/tmp/" } else { $scpDestination = "${destination}:/tmp/" }
if ($Boot) {
    if ($TargetHost -notin @('127.0.0.1','localhost')) { throw '-Boot starts a local guest; use TargetHost 127.0.0.1 or omit -Boot for remote guests.' }
    if ($QemuBin) { $QemuBin = Find-Tool @($QemuBin) @($QemuBin) }
    else {
        $fallbacks = @()
        foreach ($base in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) {
            if ($base) { $fallbacks += Join-Path $base 'qemu/qemu-system-x86_64.exe' }
        }
        $QemuBin = Find-Tool @('qemu-system-x86_64') $fallbacks
    }
    $candidates = if ($TargetDir) { @($TargetDir) } else {
        @((Join-Path $HOME 'qnx_target'), (Join-Path $env:SystemDrive 'qnx_target'), (Join-Path (Get-Location) 'qnx_target'))
    }
    $TargetDir = $candidates | Where-Object {
        (Test-Path -LiteralPath (Join-Path $_ 'output/ifs.bin')) -and
        (Test-Path -LiteralPath (Join-Path $_ 'output/disk-qemu.vmdk'))
    } | Select-Object -First 1
    if (!$TargetDir) { throw 'QNX images not found. Set QNX_TARGET_DIR or pass -TargetDir <path> containing output/ifs.bin and output/disk-qemu.vmdk.' }
    if (Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue) { throw 'QEMU is already running; omit -Boot.' }
    Start-Process $QemuBin -WorkingDirectory $TargetDir -ArgumentList "-smp 2 -cpu max -m 1G -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 -kernel output/ifs.bin -netdev user,id=net0,hostfwd=tcp:127.0.0.1:${TargetPort}-:22 -device virtio-net-pci,netdev=net0 -nographic"
    $ready = $false
    for ($i=0; $i -lt 30; $i++) {
        & $ssh @options -p $TargetPort $destination 'true' 2>$null
        if ($LASTEXITCODE -eq 0) { $ready = $true; break }
        Start-Sleep -Seconds 2
    }
    if (!$ready) { throw 'QNX SSH did not become ready.' }
}
if (Get-Command qcc -CommandType Application -ErrorAction SilentlyContinue) {
    $make = Find-Tool @('make')
    & $make
} else {
    $candidates = @()
    if ($QnxSdpDir) { $candidates = @($QnxSdpDir) }
    else {
        # QNX_HOST usually ends in host/<platform>/<architecture>; walk ancestors.
        $ancestor = $env:QNX_HOST
        while ($ancestor) { $candidates += $ancestor; $ancestor = Split-Path $ancestor -Parent }
        $candidates += @((Join-Path $HOME 'qnx800'), (Join-Path $env:SystemDrive 'qnx800'))
    }
    $sdp = $candidates | Where-Object { Test-Path -LiteralPath (Join-Path $_ 'qnxsdp-env.bat') } | Select-Object -First 1
    if (!$sdp) { throw 'QNX SDP not found. Set $env:QNX_SDP_DIR or pass -QnxSdpDir <path> containing qnxsdp-env.bat.' }
    $batch = Join-Path $sdp 'qnxsdp-env.bat'
    & $env:ComSpec /d /c "call `"$batch`" >nul && make"
}
if ($LASTEXITCODE) { throw 'QNX build failed' }
& $ssh @options -p $TargetPort $destination 'slay -f sensor_sim; slay -f aeb_controller; slay -f vcan_resmgr; true'
if ($LASTEXITCODE) { throw 'SSH preflight failed' }
& $scp -O @scpOptions -P $TargetPort output/vcan_resmgr output/aeb_controller output/sensor_sim $scpDestination
if ($LASTEXITCODE) { throw 'Deployment failed' }
& $ssh @options -p $TargetPort $destination 'chmod +x /tmp/vcan_resmgr /tmp/aeb_controller /tmp/sensor_sim; /tmp/vcan_resmgr >/tmp/vcan.log 2>&1 & sleep 1; /tmp/aeb_controller >/tmp/aeb.log 2>&1 & sleep 1; /tmp/sensor_sim --samples 2'
if ($LASTEXITCODE) { throw 'Guest pipeline smoke check failed' }
if (!$NoDashboard) {
    $python = Find-Tool @('python','python3')
    & $python scripts/dashboard.py --port $Port --target-host $TargetHost --target-port $TargetPort
    if ($LASTEXITCODE) { throw 'Dashboard failed' }
}
