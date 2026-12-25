param(
    [ValidateSet('x86_64', 'aarch64', 'riscv64', 'loongarch64')]
    [string]$Arch = 'x86_64',

    [ValidateSet('live', 'showroom', 'selftest')]
    [string]$App = 'live',

    [string]$Display = '',

    [ValidateSet('auto', 'virgl', '2d', 'ramfb')]
    [string]$Gpu = 'auto',

    [ValidateSet('auto', 'whpx', 'tcg')]
    [string]$Accel = 'auto',

    [int]$Smp = 0,

    [string]$SerialLog = '',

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
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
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

    private delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);
    [StructLayout(LayoutKind.Sequential)]
    private struct RECT {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }
    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);
    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);
    [DllImport("user32.dll")]
    private static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll")]
    private static extern bool GetClientRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll")]
    private static extern bool SetForegroundWindow(IntPtr hWnd);

    private static volatile bool _stopFocusWatcher = false;
    private static Thread _focusThread = null;

    public static void StartPostBootFocusWatcher(string exePath) {
        StopPostBootFocusWatcher();
        string procName = Path.GetFileNameWithoutExtension(exePath);
        DateTime launchUtc = DateTime.UtcNow.AddSeconds(-1);
        _stopFocusWatcher = false;
        _focusThread = new Thread(() => {
            try {
                DateTime deadline = DateTime.UtcNow.AddSeconds(10);
                while (!_stopFocusWatcher && DateTime.UtcNow < deadline) {
                    int targetPid = 0;
                    Process[] procs = null;
                    try {
                        procs = Process.GetProcessesByName(procName);
                    } catch {}
                    if (procs != null) {
                        foreach (Process p in procs) {
                            try {
                                if (p.StartTime.ToUniversalTime() >= launchUtc) {
                                    targetPid = p.Id;
                                    break;
                                }
                            } catch {} finally {
                                p.Dispose();
                            }
                        }
                    }
                    if (targetPid != 0) {
                        IntPtr found = IntPtr.Zero;
                        uint pidMatch = (uint)targetPid;
                        EnumWindows((hwnd, lp) => {
                            if (!IsWindowVisible(hwnd)) return true;
                            uint wpid = 0;
                            GetWindowThreadProcessId(hwnd, out wpid);
                            if (wpid != pidMatch) return true;
                            RECT rc;
                            if (GetClientRect(hwnd, out rc) && (rc.Right - rc.Left) >= 1024) {
                                found = hwnd;
                                return false;
                            }
                            return true;
                        }, IntPtr.Zero);
                        if (found != IntPtr.Zero) {
                            SetForegroundWindow(found);
                            return;
                        }
                    }
                    Thread.Sleep(50);
                }
            } catch {}
        });
        _focusThread.IsBackground = true;
        _focusThread.Start();
    }

    public static void StopPostBootFocusWatcher() {
        _stopFocusWatcher = true;
        Thread t = _focusThread;
        _focusThread = null;
        if (t != null) {
            try { t.Join(300); } catch {}
        }
    }
}
"@ -ErrorAction SilentlyContinue

function Invoke-QemuWithHiResTimer([string]$Exe, [string[]]$QemuArgs, [bool]$SdlSafeStartup = $false) {
    $timerActive = $false
    $consoleModeSaved = $false
    $origConsoleMode = [uint32]0
    $hIn = [IntPtr]::Zero
    $sdlEnvSaved = $false
    $prevSdlActivate = $null
    $focusWatcherStarted = $false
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
        if ($SdlSafeStartup) {
            $prevSdlActivate = $env:SDL_WINDOW_ACTIVATE_WHEN_SHOWN
            $env:SDL_WINDOW_ACTIVATE_WHEN_SHOWN = '0'
            $sdlEnvSaved = $true
            try {
                [GuikitWinMmTimer]::StartPostBootFocusWatcher($Exe)
                $focusWatcherStarted = $true
            } catch {}
        }
        & $Exe @QemuArgs
        return $LASTEXITCODE
    } finally {
        if ($focusWatcherStarted) {
            try { [GuikitWinMmTimer]::StopPostBootFocusWatcher() } catch {}
        }
        if ($sdlEnvSaved) {
            if ($null -eq $prevSdlActivate) {
                Remove-Item Env:SDL_WINDOW_ACTIVATE_WHEN_SHOWN -ErrorAction SilentlyContinue
            } else {
                $env:SDL_WINDOW_ACTIVATE_WHEN_SHOWN = $prevSdlActivate
            }
        }
        if ($timerActive) {
            try { [void][GuikitWinMmTimer]::timeEndPeriod(1) } catch {}
        }
        if ($consoleModeSaved) {
            try { [void][GuikitWinMmTimer]::SetConsoleMode($hIn, $origConsoleMode) } catch {}
        }
    }
}

if ($Gpu -eq 'auto') {
    $UseGpuMode = if ($App -eq 'selftest') { 'ramfb' } else { 'virgl' }
} else {
    $UseGpuMode = $Gpu
}
if ([string]::IsNullOrEmpty($Display)) {
    $Display = if ($UseGpuMode -eq 'virgl') { 'sdl,gl=core' } else { 'gtk,zoom-to-fit=off,show-tabs=off' }
}
$DisplayDevArgs = switch ($UseGpuMode) {
    'virgl' { @('-device', 'virtio-gpu-gl-pci') }
    '2d'    { @('-device', 'virtio-gpu-pci') }
    'ramfb' { @('-device', 'ramfb') }
}

$TargetName = switch ($App) {
    'live'     { 'guikit_bare_live' }
    'showroom' { 'guikit_showroom_bare' }
    'selftest' { 'guikit_bare_selftest' }
}

$SerialArg = if ([string]::IsNullOrEmpty($SerialLog)) { 'stdio' } else { "file:$SerialLog" }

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

    $UseAccel = 'tcg,thread=multi'
    $TryWhpx = ($Accel -eq 'whpx')
    if ($Accel -eq 'auto' -and -not ($App -eq 'selftest' -and $UseGpuMode -eq 'ramfb')) {
        $HvPresent = $false
        try {
            $cs = Get-CimInstance -ClassName Win32_ComputerSystem -ErrorAction SilentlyContinue
            if ($cs -and $cs.HypervisorPresent) { $HvPresent = $true }
        } catch {}
        if ($HvPresent) {
            $AccelHelp = (& $QemuExe -accel help 2>$null) -join "`n"
            if ($AccelHelp -match '\bwhpx\b') {
                $TryWhpx = $true
            }
        }
    }
    if ($TryWhpx) {
        $UseAccel = 'whpx'
        $EffSmp = if ($Smp -gt 0) { $Smp } else { 1 }
    } else {
        $UseAccel = 'tcg,thread=multi'
        $EffSmp = if ($Smp -gt 0) { $Smp } else { 2 }
    }
    $CpuModel = if ($UseAccel -eq 'whpx') { 'Nehalem' } else { 'max' }

    $IsSdlDisplay = ($Display -like 'sdl*')
    $MachineArg = if ($IsSdlDisplay) { 'q35,i8042=off' } else { 'q35' }
    $X86DisplayDevArgs = if ($IsSdlDisplay -and $UseGpuMode -eq 'virgl') {
        @('-device', 'virtio-gpu-gl-pci,edid=off,xres=640,yres=480')
    } elseif ($IsSdlDisplay -and $UseGpuMode -eq '2d') {
        @('-device', 'virtio-gpu-pci,edid=off,xres=640,yres=480')
    } else {
        $DisplayDevArgs
    }

    $ArgsList = @(
        '-accel', $UseAccel,
        '-machine', $MachineArg,
        '-cpu', $CpuModel,
        '-smp', "$EffSmp",
        '-m', '1G',
        '-display', $Display,
        '-serial', $SerialArg,
        '-no-reboot',
        '-drive', "if=pflash,format=raw,readonly=on,file=$OvmfCode",
        '-drive', "format=raw,file=fat:rw:$EspDir",
        '-drive', "file=$NvmeImg,format=raw,if=none,id=nvme0",
        '-device', 'nvme,drive=nvme0,serial=GUIKITBARE01',
        '-device', 'qemu-xhci,id=xhci0,p2=4,p3=4',
        '-device', 'usb-kbd,bus=xhci0.0,port=1',
        '-device', 'usb-tablet,bus=xhci0.0,port=2'
    )
    if ($UseGpuMode -ne 'ramfb') {
        $ArgsList += @('-vga', 'none') + $X86DisplayDevArgs
    }
    if ($App -eq 'selftest') {
        $ArgsList += @('-device', 'isa-debug-exit,iobase=0xf4,iosize=0x04')
    }
    Write-Host "Launching QEMU x86_64 UEFI ($TargetName, accel=$UseAccel, cpu=$CpuModel, smp=$EffSmp, gpu=$UseGpuMode) from $EspDir ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList $IsSdlDisplay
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

    $EffSmp = if ($Smp -gt 0) { $Smp } else { 2 }
    $ArgsList = @(
        '-accel', 'tcg,thread=multi',
        '-M', 'virt',
        '-cpu', 'cortex-a72',
        '-smp', "$EffSmp",
        '-m', '1G',
        '-display', $Display,
        '-serial', $SerialArg,
        '-no-reboot'
    ) + $DisplayDevArgs + @(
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
    Write-Host "Launching QEMU AArch64 ($TargetName, gpu=$UseGpuMode) from $KernelImg ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList ($Display -like 'sdl*')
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

    $EffSmp = if ($Smp -gt 0) { $Smp } else { 2 }
    $ArgsList = @(
        '-accel', 'tcg,thread=multi',
        '-M', 'virt,aia=aplic-imsic',
        '-cpu', 'rv64',
        '-smp', "$EffSmp",
        '-m', '1G',
        '-display', $Display,
        '-serial', $SerialArg,
        '-no-reboot'
    ) + $DisplayDevArgs + @(
        '-device', 'virtio-rng-device',
        '-drive', "file=$NvmeImg,format=raw,if=none,id=nvme0",
        '-device', 'nvme,drive=nvme0,serial=GUIKITBARE01',
        '-device', 'qemu-xhci,id=xhci0,p2=4,p3=4',
        '-device', 'usb-kbd,bus=xhci0.0,port=1',
        '-device', 'usb-tablet,bus=xhci0.0,port=2',
        '-kernel', $KernelImg
    )
    Write-Host "Launching QEMU RISC-V 64 ($TargetName, gpu=$UseGpuMode) from $KernelImg ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList ($Display -like 'sdl*')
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

    $EffSmp = if ($Smp -gt 0) { $Smp } else { 2 }
    $ArgsList = @(
        '-accel', 'tcg,thread=multi',
        '-M', 'virt',
        '-cpu', 'la464',
        '-smp', "$EffSmp",
        '-m', '1G',
        '-display', $Display,
        '-serial', $SerialArg,
        '-no-reboot'
    ) + $DisplayDevArgs + @(
        '-device', 'virtio-rng-pci,disable-legacy=on',
        '-drive', "file=$NvmeImg,format=raw,if=none,id=nvme0",
        '-device', 'nvme,drive=nvme0,serial=GUIKITBARE01',
        '-device', 'qemu-xhci,id=xhci0,p2=4,p3=4',
        '-device', 'usb-kbd,bus=xhci0.0,port=1',
        '-device', 'usb-tablet,bus=xhci0.0,port=2',
        '-kernel', $KernelElf
    )
    Write-Host "Launching QEMU LoongArch64 ($TargetName, gpu=$UseGpuMode) from $KernelElf ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList ($Display -like 'sdl*')
    exit $rc
}
