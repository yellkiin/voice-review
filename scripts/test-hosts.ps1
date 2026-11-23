param([switch]$Live,[string]$Cxx,[string[]]$OfficeHosts=@('Word','Excel','PowerPoint','VisualStudio'),[string[]]$BridgeHosts=@())
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
if (!$Cxx) {
    $compiler=Get-Command g++.exe -ErrorAction SilentlyContinue
    if(!$compiler){throw 'Pass -Cxx or add MinGW-w64 g++.exe to PATH'}
    $Cxx=$compiler.Source
}
$env:PATH=(Split-Path $Cxx -Parent)+';'+$env:PATH
$dir=Join-Path ([IO.Path]::GetTempPath()) ('voice-host-test-'+[guid]::NewGuid().ToString('N'))
$null=New-Item -ItemType Directory -Path $dir
$probe=Join-Path $dir 'probe.exe'
if (!(Test-Path -LiteralPath "$root/src/host/hosts.cpp")) {throw 'No native window adapter to capture selection from supplied HWND'}
& $Cxx '-std=c++20' '-municode' '-static' '-O2' "$root/tests/hosts/probe.cpp" "$root/src/host/hosts.cpp" "$root/src/host/highlights.cpp" '-loleacc' '-loleaut32' '-lole32' '-luuid' '-luiautomationcore' '-ladvapi32' '-lgdi32' '-o' $probe
if ($LASTEXITCODE) {throw 'Host probe build failed'}
& node --test "$root/tests/hosts/anchors.test.js"
if ($LASTEXITCODE) {throw 'Anchor regression failed'}
if ($Live) {
    foreach ($name in $OfficeHosts) { & "$root/tests/hosts/office-live.ps1" -Probe $probe -HostName $name }
    foreach ($bridge in $BridgeHosts) {
        switch ($bridge) {
            'VSCode' { & "$root/tests/hosts/vscode-live.ps1" -Probe $probe }
            'MATLAB' { & "$root/tests/hosts/matlab-live.ps1" -Probe $probe }
            'Notepad' { & powershell.exe -NoProfile -File "$root/tests/hosts/notepad-live.ps1" -Probe $probe; if($LASTEXITCODE) {throw 'Notepad acceptance failed'} }
            default {throw "Unknown bridge: $bridge"}
        }
    }
}
Write-Output "Probe: $probe"
