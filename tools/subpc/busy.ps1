<#
  サブPCを人が使っているかの判定と、ビルドのプロセス木の一時停止・再開。runner.ps1 / sub.ps1 が dot-source する。
  Windows PowerShell 5.1 と pwsh 7 の両方で動く。単体でも呼べる:  . tools\subpc\busy.ps1; Get-BusyState (Get-BusyConfig)

  設定 <root>\busy.json(無ければ既定):
    { "idleMinutes": 10, "fullscreen": true, "otherUsers": true, "maxWaitMinutes": 30 }
    idleMinutes     対話セッションの最後の入力からこの分数以内なら「使用中」。一時停止したビルドを再開するまでの無入力時間も同じ値。
    fullscreen      前面が全画面のアプリ(ゲーム・動画)なら使用中
    otherUsers      別のユーザーが Windows にログオンしている(explorer.exe の所有者で判定)なら使用中
    maxWaitMinutes  sp.ps1 wait が「使用中のためビルドできません」(終了コード 75)で諦めるまでの待ち。sp.ps1 -MaxWait で上書きできる
#>
if (-not ('UnoBusy.Native' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
namespace UnoBusy {
  public static class Native {
    [StructLayout(LayoutKind.Sequential)] struct LASTINPUTINFO { public uint cbSize; public uint dwTime; }
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] struct MONITORINFO { public uint cbSize; public RECT rcMonitor; public RECT rcWork; public uint dwFlags; }
    [DllImport("user32.dll")] static extern bool GetLastInputInfo(ref LASTINPUTINFO p);
    [DllImport("kernel32.dll")] static extern uint GetTickCount();
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern IntPtr MonitorFromWindow(IntPtr h, uint flags);
    [DllImport("user32.dll")] static extern bool GetMonitorInfo(IntPtr m, ref MONITORINFO i);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("kernel32.dll")] static extern IntPtr OpenProcess(uint access, bool inherit, uint pid);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("ntdll.dll")] static extern int NtSuspendProcess(IntPtr h);
    [DllImport("ntdll.dll")] static extern int NtResumeProcess(IntPtr h);

    // 最後の入力からの秒数。取れなければ -1
    public static double IdleSeconds() {
      LASTINPUTINFO li = new LASTINPUTINFO(); li.cbSize = (uint)Marshal.SizeOf(typeof(LASTINPUTINFO));
      if (!GetLastInputInfo(ref li)) return -1;
      uint diff = unchecked(GetTickCount() - li.dwTime);
      return diff / 1000.0;
    }
    // 前面ウィンドウが可視でモニターを覆っていれば "クラス名|pid"、そうでなければ ""
    public static string FullscreenForeground() {
      IntPtr h = GetForegroundWindow(); if (h == IntPtr.Zero || !IsWindowVisible(h)) return "";
      RECT r; if (!GetWindowRect(h, out r)) return "";
      IntPtr m = MonitorFromWindow(h, 2); if (m == IntPtr.Zero) return "";
      MONITORINFO mi = new MONITORINFO(); mi.cbSize = (uint)Marshal.SizeOf(typeof(MONITORINFO));
      if (!GetMonitorInfo(m, ref mi)) return "";
      if (r.Left > mi.rcMonitor.Left || r.Top > mi.rcMonitor.Top || r.Right < mi.rcMonitor.Right || r.Bottom < mi.rcMonitor.Bottom) return "";
      StringBuilder sb = new StringBuilder(256); GetClassName(h, sb, 256);
      uint pid; GetWindowThreadProcessId(h, out pid);
      return sb.ToString() + "|" + pid;
    }
    public static bool Suspend(uint pid) { IntPtr p = OpenProcess(0x800, false, pid); if (p == IntPtr.Zero) return false; int s = NtSuspendProcess(p); CloseHandle(p); return s == 0; }
    public static bool Resume(uint pid) { IntPtr p = OpenProcess(0x800, false, pid); if (p == IntPtr.Zero) return false; int s = NtResumeProcess(p); CloseHandle(p); return s == 0; }
  }
}
'@
}

function Get-BusyConfig([string]$Root) {
    $cfg = [pscustomobject]@{ idleMinutes = 10.0; fullscreen = $true; otherUsers = $true; maxWaitMinutes = 30 }
    $path = Join-Path $Root 'busy.json'
    if (Test-Path -LiteralPath $path) {
        try {
            $j = Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json
            foreach ($n in 'idleMinutes', 'fullscreen', 'otherUsers', 'maxWaitMinutes') { if ($null -ne $j.$n) { $cfg.$n = $j.$n } }
        } catch { }
    }
    return $cfg
}

# 最後の入力からの秒数(取れなければ -1)
function Get-IdleSeconds { return [UnoBusy.Native]::IdleSeconds() }

# 前面が全画面のアプリなら "プロセス名" を返す。デスクトップ・ロック画面・シェルは除く。無ければ $null
function Get-FullscreenApp {
    $s = [UnoBusy.Native]::FullscreenForeground()
    if (-not $s) { return $null }
    $parts = $s.Split('|'); $cls = $parts[0]; $fgPid = [int]$parts[1]
    if ($cls -in 'Progman', 'WorkerW', 'Shell_TrayWnd') { return $null }
    $name = ''
    try { $name = (Get-Process -Id $fgPid -ErrorAction Stop).ProcessName } catch { }
    if ($name -in 'LockApp', 'LogonUI', 'explorer', 'SearchHost', 'ShellExperienceHost', 'StartMenuExperienceHost', 'TextInputHost') { return $null }
    if ($fgPid -eq $PID) { return $null }
    if (-not $name) { $name = "pid$fgPid" }
    return $name
}

# このユーザー以外が explorer.exe を動かしている(= Windows にログオンしている)なら、そのユーザー名の配列
function Get-OtherLogonUsers {
    $me = [Environment]::UserName
    $users = @()
    foreach ($p in @(Get-CimInstance Win32_Process -Filter "Name='explorer.exe'" -ErrorAction SilentlyContinue)) {
        try {
            $o = Invoke-CimMethod -InputObject $p -MethodName GetOwner -ErrorAction Stop
            if ($o.User -and $o.User -ne $me) { $users += $o.User }
        } catch { }
    }
    return @($users | Select-Object -Unique)
}

# 使用中か。Busy / Reason(日本語 1 行) / IdleSec / Fullscreen / OtherUsers を返す
function Get-BusyState($cfg) {
    $idle = Get-IdleSeconds
    $reasons = @()
    if ($idle -ge 0 -and $idle -lt ([double]$cfg.idleMinutes * 60)) { $reasons += ('最後の入力から {0:N0} 秒(しきい値 {1} 分)' -f $idle, $cfg.idleMinutes) }
    $fs = $null; if ($cfg.fullscreen) { $fs = Get-FullscreenApp; if ($fs) { $reasons += "全画面のアプリ($fs)" } }
    $ou = @(); if ($cfg.otherUsers) { $ou = @(Get-OtherLogonUsers); if ($ou.Count) { $reasons += ('別のユーザーがログオン中(' + ($ou -join ',') + ')') } }
    return [pscustomobject]@{ Busy = ($reasons.Count -gt 0); Reason = ($reasons -join ' / '); IdleSec = $idle; Fullscreen = $fs; OtherUsers = $ou }
}

# 子孫プロセス(ProcessId, Name)。$rootPid 自身は含めない
function Get-DescendantProcs([int]$rootPid) {
    $all = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue | Select-Object ProcessId, ParentProcessId, Name)
    $out = @(); $frontier = @($rootPid); $seen = @{ $rootPid = $true }
    while ($frontier.Count) {
        $next = @()
        foreach ($p in $all) {
            if ($frontier -contains [int]$p.ParentProcessId -and -not $seen.ContainsKey([int]$p.ProcessId)) { $seen[[int]$p.ProcessId] = $true; $out += $p; $next += [int]$p.ProcessId }
        }
        $frontier = $next
    }
    return $out
}

# 一時停止の対象(ビルド・テストの計算を担うプロセス)。ラッパー(cmd/pwsh)は止めない
$script:BusyFreezeNames = @('ninja', 'cl', 'link', 'ctest', 'DX12Engine', 'ccache', 'dxc', 'node')
function Test-FreezeName([string]$name) { return ($script:BusyFreezeNames -contains ($name -replace '\.exe$', '')) }

# ジョブのプロセス木の優先度を BelowNormal に揃える(子は親から継承するが、すでにいるものへ掛け直す)
function Set-TreeLowPriority([int]$rootPid) {
    foreach ($id in @($rootPid) + @(Get-DescendantProcs $rootPid | ForEach-Object { $_.ProcessId })) {
        try { $pr = Get-Process -Id $id -ErrorAction Stop; if ($pr.PriorityClass -in 'Normal', 'AboveNormal', 'High', 'RealTime') { $pr.PriorityClass = 'BelowNormal' } } catch { }
    }
}

# 子孫のうち対象で、まだ止めていないものを止める。$frozen(pid のハッシュ)を更新して返す
function Suspend-JobTree([int]$rootPid, [hashtable]$frozen) {
    foreach ($p in @(Get-DescendantProcs $rootPid)) {
        if ((Test-FreezeName $p.Name) -and -not $frozen.ContainsKey([int]$p.ProcessId)) {
            if ([UnoBusy.Native]::Suspend([uint32]$p.ProcessId)) { $frozen[[int]$p.ProcessId] = $true }
        }
    }
}
function Resume-JobTree([hashtable]$frozen) {
    foreach ($id in @($frozen.Keys)) {
        if (Get-Process -Id $id -ErrorAction SilentlyContinue) { [void][UnoBusy.Native]::Resume([uint32]$id) }
        $frozen.Remove($id)
    }
}
