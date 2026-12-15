param([switch]$Boot, [switch]$NoDashboard, [int]$Port = 8080)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
$ssh = 'C:\Windows\System32\OpenSSH\ssh.exe'
$scp = 'C:\Windows\System32\OpenSSH\scp.exe'
$options = @('-F','NUL','-c','aes128-ctr','-o','MACs=hmac-sha2-256','-o','StrictHostKeyChecking=no','-o','UserKnownHostsFile=NUL','-o','BatchMode=yes','-o','ConnectTimeout=5')
if ($Boot) {
    if (Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue) { throw 'QEMU is already running; omit -Boot.' }
    Start-Process 'C:\Program Files\qemu\qemu-system-x86_64.exe' -WorkingDirectory 'C:\qnx_target' -ArgumentList '-smp 2 -cpu max -m 1G -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 -kernel output/ifs.bin -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 -device virtio-net-pci,netdev=net0 -nographic'
    $ready = $false
    for ($i=0; $i -lt 30; $i++) {
        & $ssh @options -p 2222 root@127.0.0.1 'true' 2>$null
        if ($LASTEXITCODE -eq 0) { $ready = $true; break }
        Start-Sleep -Seconds 2
    }
    if (!$ready) { throw 'QNX SSH did not become ready.' }
}
cmd /c 'call C:\Users\iamstevesplash\qnx800\qnxsdp-env.bat >nul && make'
if ($LASTEXITCODE) { throw 'QNX build failed' }
& $ssh @options -p 2222 root@127.0.0.1 'slay -f sensor_sim; slay -f aeb_controller; slay -f vcan_resmgr; true'
if ($LASTEXITCODE) { throw 'SSH preflight failed' }
& $scp -O @options -P 2222 output/vcan_resmgr output/aeb_controller output/sensor_sim root@127.0.0.1:/tmp/
if ($LASTEXITCODE) { throw 'Deployment failed' }
& $ssh @options -p 2222 root@127.0.0.1 'chmod +x /tmp/vcan_resmgr /tmp/aeb_controller /tmp/sensor_sim; /tmp/vcan_resmgr >/tmp/vcan.log 2>&1 & sleep 1; /tmp/aeb_controller >/tmp/aeb.log 2>&1 & sleep 1; /tmp/sensor_sim --samples 2'
if ($LASTEXITCODE) { throw 'Guest pipeline smoke check failed' }
if (!$NoDashboard) { python scripts/dashboard.py --port $Port }
