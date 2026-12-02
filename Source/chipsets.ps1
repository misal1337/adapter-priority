# Makes chipsets.txt, the network chips of the PCI ID database (pci.ids, https://pci-ids.ucw.cz/, used under its
# 3-clause BSD licence), which the app embeds to name each adapter's chipset offline, in Windows PE too.
#   .\chipsets.ps1 -PciIds <path to pci.ids>
# Lines: "v<vendor>\t<vendor name>" and "<vendor><device>\t<device name>", hex in lower case.
param([Parameter(Mandatory)] [string]$PciIds)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$net = 'Ethernet|Wireless|Wi-?Fi|WLAN|802\.11|Network|GbE|Gigabit|NBase|10G|[0-9]+G\b|LAN\b|Killer|AQtion|ConnectX|NetXtreme|NetLink|FastLinQ'
$version = ''
$out = New-Object System.Collections.Generic.List[string]
$vendor = $null; $vendorName = $null; $vendorDone = $false
foreach ($l in [IO.File]::ReadLines($PciIds)) {
    if ($l -match '^#\s*Version:\s*(.+)$') { $version = $Matches[1].Trim(); continue }
    if ($l -match '^C ') { break }                                   # device classes follow the vendors
    if ($l -match '^([0-9a-f]{4})\s+(.+)$') { $vendor = $Matches[1]; $vendorName = $Matches[2]; $vendorDone = $false; continue }
    if ($vendor -and $l -match '^\t([0-9a-f]{4})\s+(.+)$') {
        $dev = $Matches[1]; $name = $Matches[2]
        if ($name -notmatch $net) { continue }
        if (-not $vendorDone) { $out.Add("v$vendor`t$vendorName"); $vendorDone = $true }
        $out.Add("$vendor$dev`t$name")
    }
}
$header = "# Network chips from pci.ids $version (https://pci-ids.ucw.cz/), 3-clause BSD licence, (c) Martin Mares and Albert Pool"
[IO.File]::WriteAllText("$PSScriptRoot\chipsets.txt", $header + "`n" + ($out -join "`n") + "`n", (New-Object Text.UTF8Encoding $false))
"chipsets.txt: $($out.Count) lines, $([math]::Round((Get-Item chipsets.txt).Length / 1KB)) KB (pci.ids $version)"
