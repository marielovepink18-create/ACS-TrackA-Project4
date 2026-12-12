# Build bench.exe, false_sharing.exe and stress.exe with MinGW g++ (the one bundled with CLion works).
# Run from the repo folder:
#   powershell -ExecutionPolicy Bypass -File scripts\build.ps1
#   powershell -ExecutionPolicy Bypass -File scripts\build.ps1 -Gpp "C:\path\to\g++.exe"
param([string]$Gpp = "")

function Find-Gpp {
    $cmd = Get-Command g++ -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $roots = @("C:\Program Files\JetBrains", "C:\Program Files (x86)\JetBrains",
               "$env:LOCALAPPDATA\Programs", "$env:LOCALAPPDATA\JetBrains\Toolbox\apps")
    foreach ($r in $roots) {
        if (-not (Test-Path $r)) { continue }
        $hit = Get-ChildItem -Path $r -Filter g++.exe -Recurse -ErrorAction SilentlyContinue |
               Where-Object { $_.FullName -match "mingw" } | Sort-Object FullName -Descending | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    foreach ($p in @("C:\msys64\ucrt64\bin\g++.exe", "C:\msys64\mingw64\bin\g++.exe", "C:\MinGW\bin\g++.exe")) {
        if (Test-Path $p) { return $p }
    }
    return $null
}

if ($Gpp -eq "") { $Gpp = Find-Gpp }
if (-not $Gpp -or -not (Test-Path $Gpp)) {
    Write-Error "g++ not found. In CLion it is usually under <CLion folder>\bin\mingw\bin\g++.exe. Pass it with -Gpp."
    exit 1
}
Write-Host "Using $Gpp"
& $Gpp --version | Select-Object -First 1

# The MinGW bin folder must be on PATH while compiling (as/ld live there).
$env:PATH = (Split-Path $Gpp) + ";" + $env:PATH
$binDir = Split-Path $Gpp
New-Item -ItemType Directory -Force -Path build, data\env | Out-Null

$common = @("-O2", "-std=c++17", "-pthread", "-Wall")
# Link variants, tried in order until one builds AND starts. CLion 2026's GCC 15 MinGW fails to link with -static
# (undefined __intrinsic_setjmpex / __ms_vsnprintf); then the runtime is linked as DLLs that are copied next to
# the .exe files so they run from any terminal.
$variants = @(
    @{ name = "static";               link = @("-static");                             dlls = @() },
    @{ name = "static-libstdc++";     link = @("-static-libgcc", "-static-libstdc++"); dlls = @("libwinpthread-1.dll") },
    @{ name = "dynamic + local DLLs"; link = @();                                       dlls = @("libstdc++-6.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll") }
)
$targets = @(
    @{ src = "src\bench.cpp";         out = "build\bench.exe";         test = @("--header") },
    @{ src = "src\false_sharing.cpp"; out = "build\false_sharing.exe"; test = @("--header") },
    @{ src = "tests\stress.cpp";      out = "build\stress.exe";        test = $null }
)

function Build-All($link) {
    foreach ($t in $targets) {
        if (Test-Path $t.out) { Remove-Item $t.out -Force }
        $gargs = $common + @($t.src, "-o", $t.out) + $link
        & $Gpp @gargs | Out-Host
        if (($LASTEXITCODE -ne 0) -or -not (Test-Path $t.out)) { return $false }
        if ($t.test) {
            & $t.out @($t.test) | Out-Null
            if ($LASTEXITCODE -ne 0) { Write-Host "$($t.out) built but does not start (exit $LASTEXITCODE)"; return $false }
        }
    }
    return $true
}

$chosen = $null
foreach ($v in $variants) {
    Write-Host "`n--- trying link variant: $($v.name) ---"
    foreach ($d in $v.dlls) { if (Test-Path "$binDir\$d") { Copy-Item "$binDir\$d" build\ -Force } }
    if (Build-All $v.link) { $chosen = $v; break }
}
if (-not $chosen) { Write-Error "all link variants failed - send the messages above"; exit 1 }

$flags = (($common + $chosen.link) -join " ")
@("g++ path: $Gpp", "compiler: $((& $Gpp --version | Select-Object -First 1))",
  "link variant: $($chosen.name)", "flags: $flags") | Out-File data\env\compiler.txt -Encoding utf8
Write-Host "`nOK: built build\bench.exe, build\false_sharing.exe, build\stress.exe (link variant '$($chosen.name)'; details in data\env\compiler.txt)"
