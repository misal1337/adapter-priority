param([switch]$Run)
$ErrorActionPreference = 'Stop'
$zig = "$HOME\wcu-tools\zig\zig.exe"
Set-Location $PSScriptRoot
$out = 'Adapter Priority.exe'
# Windows 10/11 x64. app.ico comes from make-icon.ps1. Add -DNO_UPDATES for a build without the update button.
$a = @('cc','main.c','app.rc','-o',$out,'-O2','-municode','-mcpu=baseline','-target','x86_64-windows.win10-gnu',
  '-lgdi32','-liphlpapi','-lws2_32','-luser32','-lshell32','-ladvapi32','-lcomctl32','-lole32','-ldwmapi','-lwindowscodecs','-luuid','-lcfgmgr32','-lbcrypt',
  '-Wl,/subsystem:windows')
$ErrorActionPreference = 'Continue'
& $zig @a 2>&1 | ForEach-Object { "$_" }
$ErrorActionPreference = 'Stop'
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
Copy-Item $out .. -Force                       # the folder above holds the copy to run
"built: $out  $([math]::Round((Get-Item $out).Length/1KB,1)) KB"
if ($Run) { Start-Process "..\$out" }

