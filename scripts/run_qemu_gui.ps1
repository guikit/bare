param(
    [ValidateSet('x86_64', 'aarch64', 'riscv64', 'loongarch64')]
    [string]$Arch = 'x86_64',

    [ValidateSet('live', 'showroom', 'selftest')]
    [string]$App = 'live',

    [string]$Display = 'gtk,zoom-to-fit=off,show-tabs=off',

    [int]$Smp = 2,

    [string]$BuildDir = ''
)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$BareRoot = Split-Path -Parent $ScriptDir
$BundleRoot = Split-Path -Parent $BareRoot

if ([string]::IsNullOrEmpty($BuildDir)) {
    $Candidate1 = Join-Path $BundleRoot "build_bare_$Arch"
    $Candidate2 = Join-Path $BareRoot "build_$Arch"
    if (Test-Path $Candidate1) {
        $BuildDir = $Candidate1
    } else {
        $BuildDir = $Candidate2
    }
}

if (-not (Test-Path $BuildDir)) {
    throw "Build directory not found: $BuildDir"
}

$NvmeImg = Join-Path $BuildDir 'live_nvme.img'
if (-not (Test-Path $NvmeImg)) {
    $Fs = [System.IO.File]::Create($NvmeImg)
    try {
        $Fs.SetLength(16MB)
    } finally {
        $Fs.Dispose()
    }
    Write-Host "Created persistent NVMe disk image: $NvmeImg (16 MiB)"
}

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class GuikitWinMmTimer {
    [DllImport("winmm.dll")]
    public static extern uint timeBeginPeriod(uint uPeriod);
    [DllImport("winmm.dll")]
    public static extern uint timeEndPeriod(uint uPeriod);
    [DllImport("kernel32.dll")]
    public static extern IntPtr GetStdHandle(int nStdHandle);
    [DllImport("kernel32.dll")]
    public static extern bool GetConsoleMode(IntPtr hConsoleHandle, out uint lpMode);
    [DllImport("kernel32.dll")]
    public static extern bool SetConsoleMode(IntPtr hConsoleHandle, uint dwMode);
}
"@ -ErrorAction SilentlyContinue

function Invoke-QemuWithHiResTimer([string]$Exe, [string[]]$QemuArgs) {
    $timerActive = $false
    $consoleModeSaved = $false
    $origConsoleMode = [uint32]0
    $hIn = [IntPtr]::Zero
    try {
        $hIn = [GuikitWinMmTimer]::GetStdHandle(-10)
        if ($hIn -ne [IntPtr]::Zero -and $hIn -ne [IntPtr](-1)) {
            if ([GuikitWinMmTimer]::GetConsoleMode($hIn, [ref]$origConsoleMode)) {
                if (($origConsoleMode -band [uint32]0x0040) -ne 0) {
                    $newMode = ($origConsoleMode -band (-bnot [uint32]0x0040)) -bor [uint32]0x0080
                    if ([GuikitWinMmTimer]::SetConsoleMode($hIn, $newMode)) {
                        $consoleModeSaved = $true
                    }
                }
            }
        }
    } catch {}
    try {
        [void][GuikitWinMmTimer]::timeBeginPeriod(1)
        $timerActive = $true
    } catch {}
    try {
        & $Exe @QemuArgs
        return $LASTEXITCODE
    } finally {
        if ($timerActive) {
            try { [void][GuikitWinMmTimer]::timeEndPeriod(1) } catch {}
        }
        if ($consoleModeSaved) {
            try { [void][GuikitWinMmTimer]::SetConsoleMode($hIn, $origConsoleMode) } catch {}
        }
    }
}

$TargetName = switch ($App) {
    'live'     { 'guikit_bare_live' }
    'showroom' { 'guikit_showroom_bare' }
    'selftest' { 'guikit_bare_selftest' }
}

if ($Arch -eq 'x86_64') {
    $QemuExe = 'C:\Program Files\qemu\qemu-system-x86_64.exe'
    if (-not (Test-Path $QemuExe)) {
        $Cmd = Get-Command qemu-system-x86_64.exe -ErrorAction SilentlyContinue
        if ($Cmd) { $QemuExe = $Cmd.Source }
    }
    if (-not (Test-Path $QemuExe)) { throw "QEMU not found: $QemuExe" }

    $QemuDir = Split-Path -Parent $QemuExe
    $OvmfCode = 'C:\Program Files\qemu\share\edk2-x86_64-code.fd'
    if (-not (Test-Path $OvmfCode)) {
        $OvmfFallback = Join-Path $QemuDir 'share\edk2-x86_64-code.fd'
        if (Test-Path $OvmfFallback) { $OvmfCode = $OvmfFallback }
    }
    if (-not (Test-Path $OvmfCode)) { throw "OVMF firmware not found: $OvmfCode" }

    $EspCandidates = @(
        (Join-Path $BuildDir "bare\${TargetName}_esp"),
        (Join-Path $BuildDir "showroom\${TargetName}_esp"),
        (Join-Path $BuildDir "${TargetName}_esp")
    )
    $EspDir = $EspCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $EspDir) {
        throw "UEFI ESP directory not found for '$TargetName' under $BuildDir"
    }

    $ArgsList = @(
        '-accel', 'tcg,thread=multi',
        '-machine', 'q35',
        '-cpu', 'max',
        '-smp', "$Smp",
        '-m', '1G',
        '-display', $Display,
        '-serial', 'stdio',
        '-no-reboot',
        '-drive', "if=pflash,format=raw,readonly=on,file=$OvmfCode",
        '-drive', "format=raw,file=fat:rw:$EspDir",
        '-drive', "file=$NvmeImg,format=raw,if=none,id=nvme0",
        '-device', 'nvme,drive=nvme0,serial=GUIKITBARE01',
        '-device', 'qemu-xhci,id=xhci0,p2=4,p3=4',
        '-device', 'usb-kbd,bus=xhci0.0,port=1',
        '-device', 'usb-tablet,bus=xhci0.0,port=2'
    )
    if ($App -eq 'selftest') {
        $ArgsList += @('-device', 'isa-debug-exit,iobase=0xf4,iosize=0x04')
    }
    Write-Host "Launching QEMU x86_64 UEFI ($TargetName) from $EspDir ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList
    if ($App -eq 'selftest') {
        if ($rc -eq 33) { exit 0 }
        exit $rc
    }
    exit $rc
} elseif ($Arch -eq 'aarch64') {
    $QemuExe = 'C:\Program Files\qemu\qemu-system-aarch64.exe'
    if (-not (Test-Path $QemuExe)) {
        $Cmd = Get-Command qemu-system-aarch64.exe -ErrorAction SilentlyContinue
        if ($Cmd) { $QemuExe = $Cmd.Source }
    }
    if (-not (Test-Path $QemuExe)) { throw "QEMU not found: $QemuExe" }

    $ImgCandidates = @(
        (Join-Path $BuildDir "bare\${TargetName}.img"),
        (Join-Path $BuildDir "showroom\${TargetName}.img"),
        (Join-Path $BuildDir "${TargetName}.img")
    )
    $KernelImg = $ImgCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $KernelImg) {
        throw "AArch64 kernel image not found for '$TargetName' under $BuildDir"
    }

    $ArgsList = @(
        '-accel', 'tcg,thread=multi',
        '-M', 'virt',
        '-cpu', 'cortex-a72',
        '-smp', "$Smp",
        '-m', '1G',
        '-display', $Display,
        '-serial', 'stdio',
        '-no-reboot',
        '-device', 'ramfb',
        '-device', 'virtio-rng-device',
        '-drive', "file=$NvmeImg,format=raw,if=none,id=nvme0",
        '-device', 'nvme,drive=nvme0,serial=GUIKITBARE01',
        '-device', 'qemu-xhci,id=xhci0,p2=4,p3=4',
        '-device', 'usb-kbd,bus=xhci0.0,port=1',
        '-device', 'usb-tablet,bus=xhci0.0,port=2'
    )
    if ($App -eq 'selftest') {
        $ArgsList += @('-semihosting-config', 'enable=on,target=native')
    }
    $ArgsList += @('-kernel', $KernelImg)
    Write-Host "Launching QEMU AArch64 ($TargetName) from $KernelImg ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList
    exit $rc
} elseif ($Arch -eq 'riscv64') {
    $QemuExe = 'C:\Program Files\qemu\qemu-system-riscv64.exe'
    if (-not (Test-Path $QemuExe)) {
        $Cmd = Get-Command qemu-system-riscv64.exe -ErrorAction SilentlyContinue
        if ($Cmd) { $QemuExe = $Cmd.Source }
    }
    if (-not (Test-Path $QemuExe)) { throw "QEMU not found: $QemuExe" }

    $ImgCandidates = @(
        (Join-Path $BuildDir "bare\${TargetName}.img"),
        (Join-Path $BuildDir "showroom\${TargetName}.img"),
        (Join-Path $BuildDir "${TargetName}.img")
    )
    $KernelImg = $ImgCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $KernelImg) {
        throw "RISC-V 64 kernel image not found for '$TargetName' under $BuildDir"
    }

    $ArgsList = @(
        '-accel', 'tcg,thread=multi',
        '-M', 'virt,aia=aplic-imsic',
        '-cpu', 'rv64',
        '-smp', "$Smp",
        '-m', '1G',
        '-display', $Display,
        '-serial', 'stdio',
        '-no-reboot',
        '-device', 'ramfb',
        '-device', 'virtio-rng-device',
        '-drive', "file=$NvmeImg,format=raw,if=none,id=nvme0",
        '-device', 'nvme,drive=nvme0,serial=GUIKITBARE01',
        '-device', 'qemu-xhci,id=xhci0,p2=4,p3=4',
        '-device', 'usb-kbd,bus=xhci0.0,port=1',
        '-device', 'usb-tablet,bus=xhci0.0,port=2',
        '-kernel', $KernelImg
    )
    Write-Host "Launching QEMU RISC-V 64 ($TargetName) from $KernelImg ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList
    exit $rc
} elseif ($Arch -eq 'loongarch64') {
    $QemuExe = 'C:\Program Files\qemu\qemu-system-loongarch64.exe'
    if (-not (Test-Path $QemuExe)) {
        $Cmd = Get-Command qemu-system-loongarch64.exe -ErrorAction SilentlyContinue
        if ($Cmd) { $QemuExe = $Cmd.Source }
    }
    if (-not (Test-Path $QemuExe)) { throw "QEMU not found: $QemuExe" }

    $ElfCandidates = @(
        (Join-Path $BuildDir "bare\${TargetName}.elf"),
        (Join-Path $BuildDir "showroom\${TargetName}.elf"),
        (Join-Path $BuildDir "${TargetName}.elf")
    )
    $KernelElf = $ElfCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $KernelElf) {
        throw "LoongArch64 kernel ELF not found for '$TargetName' under $BuildDir"
    }

    $ArgsList = @(
        '-accel', 'tcg,thread=multi',
        '-M', 'virt',
        '-cpu', 'la464',
        '-smp', "$Smp",
        '-m', '1G',
        '-display', $Display,
        '-serial', 'stdio',
        '-no-reboot',
        '-device', 'ramfb',
        '-device', 'virtio-rng-pci,disable-legacy=on',
        '-drive', "file=$NvmeImg,format=raw,if=none,id=nvme0",
        '-device', 'nvme,drive=nvme0,serial=GUIKITBARE01',
        '-device', 'qemu-xhci,id=xhci0,p2=4,p3=4',
        '-device', 'usb-kbd,bus=xhci0.0,port=1',
        '-device', 'usb-tablet,bus=xhci0.0,port=2',
        '-kernel', $KernelElf
    )
    Write-Host "Launching QEMU LoongArch64 ($TargetName) from $KernelElf ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList
    exit $rc
}
