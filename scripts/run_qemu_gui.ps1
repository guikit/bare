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

    [int]$Width = 0,

    [int]$Height = 0,

    [int]$Dpi = 0,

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
    [DllImport("user32.dll")]
    private static extern IntPtr SetThreadDpiAwarenessContext(IntPtr dpiContext);
    [DllImport("user32.dll")]
    private static extern int GetSystemMetrics(int nIndex);
    [DllImport("user32.dll")]
    private static extern uint GetDpiForSystem();

    public static void QueryHostDisplayMetrics(out int physW, out int physH, out int dpi) {
        physW = 1920;
        physH = 1080;
        dpi = 96;
        IntPtr prevCtx = IntPtr.Zero;
        try {
            prevCtx = SetThreadDpiAwarenessContext(new IntPtr(-4));
        } catch {}
        try {
            int w = GetSystemMetrics(0);
            int h = GetSystemMetrics(1);
            if (w >= 640 && h >= 480) {
                physW = w;
                physH = h;
            }
            uint d = GetDpiForSystem();
            if (d >= 48 && d <= 600) {
                dpi = (int)d;
            }
        } catch {} finally {
            if (prevCtx != IntPtr.Zero) {
                try { SetThreadDpiAwarenessContext(prevCtx); } catch {}
            }
        }
    }

    private static volatile bool _stopFocusWatcher = false;
    private static Thread _focusThread = null;

    public static void StartPostBootFocusWatcher(string exePath, int minClientWidth) {
        StopPostBootFocusWatcher();
        string procName = Path.GetFileNameWithoutExtension(exePath);
        DateTime launchUtc = DateTime.UtcNow.AddSeconds(-1);
        _stopFocusWatcher = false;
        _focusThread = new Thread(() => {
            try {
                try { SetThreadDpiAwarenessContext(new IntPtr(-4)); } catch {}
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
                            if (GetClientRect(hwnd, out rc) && (rc.Right - rc.Left) >= minClientWidth) {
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

function Invoke-QemuWithHiResTimer([string]$Exe, [string[]]$QemuArgs, [bool]$SdlSafeStartup = $false, [int]$MinFocusWidth = 1024) {
    $timerActive = $false
    $consoleModeSaved = $false
    $origConsoleMode = [uint32]0
    $hIn = [IntPtr]::Zero
    $sdlEnvSaved = $false
    $prevSdlActivate = $null
    $prevSdlDpi = $null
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
            $prevSdlDpi = $env:SDL_WINDOWS_DPI_AWARENESS
            $env:SDL_WINDOW_ACTIVATE_WHEN_SHOWN = '0'
            $env:SDL_WINDOWS_DPI_AWARENESS = 'permonitorv2'
            $sdlEnvSaved = $true
            try {
                [GuikitWinMmTimer]::StartPostBootFocusWatcher($Exe, $MinFocusWidth)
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
            if ($null -eq $prevSdlDpi) {
                Remove-Item Env:SDL_WINDOWS_DPI_AWARENESS -ErrorAction SilentlyContinue
            } else {
                $env:SDL_WINDOWS_DPI_AWARENESS = $prevSdlDpi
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

$IsInteractiveSdl = ($Display -like 'sdl*')
$HostPhysW = 1920
$HostPhysH = 1080
$HostDpi = 96
try {
    [GuikitWinMmTimer]::QueryHostDisplayMetrics([ref]$HostPhysW, [ref]$HostPhysH, [ref]$HostDpi)
} catch {}
$EffDpi = if ($Dpi -gt 0) {
    [Math]::Max(48, [Math]::Min(600, $Dpi))
} elseif ($IsInteractiveSdl) {
    $HostDpi
} else {
    96
}
$UiScale = [Math]::Max(1.0, [Math]::Min(3.0, [Math]::Round(($EffDpi / 96.0) * 4.0) * 0.25))
$EffW = if ($Width -gt 0) { $Width } else { [int][Math]::Round(1280.0 * $UiScale) }
$EffH = if ($Height -gt 0) { $Height } else { [int][Math]::Round(800.0 * $UiScale) }
if ($Width -le 0) {
    $MaxW = [int][Math]::Floor($HostPhysW * 0.88)
    if ($EffW -gt $MaxW) { $EffW = $MaxW }
}
if ($Height -le 0) {
    $MaxH = [int][Math]::Floor($HostPhysH * 0.85)
    if ($EffH -gt $MaxH) { $EffH = $MaxH }
}
$EffW = [Math]::Max(640, ($EffW -band (-bnot 1)))
$EffH = [Math]::Max(480, ($EffH -band (-bnot 1)))
$VideoCmd = "video=${EffW}x${EffH}@${EffDpi} format_blank_data=1"
$MinFocusW = [Math]::Max(641, [Math]::Min(1024, $EffW))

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
        @('-device', 'virtio-gpu-gl-pci,edid=on,xres=640,yres=480')
    } elseif ($IsSdlDisplay -and $UseGpuMode -eq '2d') {
        @('-device', 'virtio-gpu-pci,edid=on,xres=640,yres=480')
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
    if ($App -ne 'selftest') {
        $ArgsList += @('-smbios', "type=11,value=$VideoCmd")
    }
    if ($UseGpuMode -ne 'ramfb') {
        $ArgsList += @('-vga', 'none') + $X86DisplayDevArgs
    }
    if ($App -eq 'selftest') {
        $ArgsList += @('-device', 'isa-debug-exit,iobase=0xf4,iosize=0x04')
    }
    Write-Host "Launching QEMU x86_64 UEFI ($TargetName, accel=$UseAccel, cpu=$CpuModel, smp=$EffSmp, gpu=$UseGpuMode, video=${EffW}x${EffH}@${EffDpi}dpi) from $EspDir ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList $IsSdlDisplay $MinFocusW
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
    } else {
        $ArgsList += @('-append', $VideoCmd)
    }
    $ArgsList += @('-kernel', $KernelImg)
    Write-Host "Launching QEMU AArch64 ($TargetName, gpu=$UseGpuMode, video=${EffW}x${EffH}@${EffDpi}dpi) from $KernelImg ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList ($Display -like 'sdl*') $MinFocusW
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
    if ($App -ne 'selftest') {
        $ArgsList += @('-append', $VideoCmd)
    }
    Write-Host "Launching QEMU RISC-V 64 ($TargetName, gpu=$UseGpuMode, video=${EffW}x${EffH}@${EffDpi}dpi) from $KernelImg ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList ($Display -like 'sdl*') $MinFocusW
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
    if ($App -ne 'selftest') {
        $ArgsList += @('-append', $VideoCmd)
    }
    Write-Host "Launching QEMU LoongArch64 ($TargetName, gpu=$UseGpuMode, video=${EffW}x${EffH}@${EffDpi}dpi) from $KernelElf ..."
    $rc = Invoke-QemuWithHiResTimer $QemuExe $ArgsList ($Display -like 'sdl*') $MinFocusW
    exit $rc
}
