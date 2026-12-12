# Capture the hardware/software environment for the report's Methodology section.
# Run from the repo root in PowerShell:
#   powershell -ExecutionPolicy Bypass -File scripts\capture_env.ps1
param([string]$OutFile = "data\env\environment.txt")
New-Item -ItemType Directory -Force -Path (Split-Path $OutFile) | Out-Null

function Section($title, $script) {
    "`n===== $title =====" | Out-File $OutFile -Append -Encoding utf8
    try { & $script | Out-String -Width 200 | Out-File $OutFile -Append -Encoding utf8 }
    catch { "(failed: $_)" | Out-File $OutFile -Append -Encoding utf8 }
}

"Captured: $(Get-Date -Format s)" | Out-File $OutFile -Encoding utf8

Section "Computer"   { Get-CimInstance Win32_ComputerSystem | Format-List Manufacturer, Model, TotalPhysicalMemory, NumberOfProcessors }
Section "CPU"        { Get-CimInstance Win32_Processor | Format-List Name, NumberOfCores, NumberOfLogicalProcessors, MaxClockSpeed, CurrentClockSpeed, L2CacheSize, L3CacheSize }
Section "CPU caches (KB)" { Get-CimInstance Win32_CacheMemory | Format-Table Purpose, Level, InstalledSize, Associativity -AutoSize }
Section "Logical processor -> physical core (SMT siblings share a core)" {
    Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices; using System.Collections.Generic;
public static class LPInfo {
  [StructLayout(LayoutKind.Sequential)] public struct SLPI { public UIntPtr Mask; public int Rel; public ulong R1; public ulong R2; }
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool GetLogicalProcessorInformation(IntPtr buf, ref uint len);
  public static List<string> Cores() {
    uint len = 0; GetLogicalProcessorInformation(IntPtr.Zero, ref len);
    IntPtr p = Marshal.AllocHGlobal((int)len); var res = new List<string>();
    if (GetLogicalProcessorInformation(p, ref len)) {
      int sz = Marshal.SizeOf(typeof(SLPI)); int core = 0;
      for (int off = 0; off + sz <= len; off += sz) {
        SLPI s = (SLPI)Marshal.PtrToStructure(new IntPtr(p.ToInt64() + off), typeof(SLPI));
        if (s.Rel == 0) { ulong m = s.Mask.ToUInt64(); var l = new List<string>();
          for (int i = 0; i < 64; i++) if (((m >> i) & 1UL) != 0) l.Add(i.ToString());
          res.Add("core " + core++ + ": logical CPUs " + string.Join(",", l)); }
      }
    }
    Marshal.FreeHGlobal(p); return res;
  }
}
"@
    [LPInfo]::Cores()
}
Section "Memory modules" { Get-CimInstance Win32_PhysicalMemory | Format-Table Capacity, Speed, ConfiguredClockSpeed -AutoSize }
Section "OS"         { Get-CimInstance Win32_OperatingSystem | Format-List Caption, Version, BuildNumber, OSArchitecture, FreePhysicalMemory }
Section "Power plan" { powercfg /getactivescheme }
Section "Power source (battery status 2 = on AC)" { Get-CimInstance Win32_Battery | Format-List Name, BatteryStatus, EstimatedChargeRemaining }
Section "CPU performance now (% of base clock; >100 = boosting)" {
    (Get-Counter '\Processor Information(_Total)\% Processor Performance' -SampleInterval 1 -MaxSamples 3).CounterSamples | Format-Table CookedValue -AutoSize
}
Section "CPU load now (%)" { (Get-Counter '\Processor(_Total)\% Processor Time' -SampleInterval 1 -MaxSamples 3).CounterSamples | Format-Table CookedValue -AutoSize }
Section "Top processes by CPU" { Get-Process | Sort-Object CPU -Descending | Select-Object -First 12 Name, CPU, WorkingSet | Format-Table -AutoSize }
Section "Defender real-time protection" { Get-MpComputerStatus | Format-List RealTimeProtectionEnabled }
Section "Free disk space" { Get-Volume | Where-Object DriveLetter | Format-Table DriveLetter, FileSystem, Size, SizeRemaining -AutoSize }
Section "Compiler" { if (Test-Path data\env\compiler.txt) { Get-Content data\env\compiler.txt } else { "run scripts\build.ps1 first" } }
Section "Python"     { python --version; python -c "import pandas, numpy, matplotlib; print('pandas', pandas.__version__, 'numpy', numpy.__version__, 'matplotlib', matplotlib.__version__)" }
Write-Host "Wrote $OutFile"
