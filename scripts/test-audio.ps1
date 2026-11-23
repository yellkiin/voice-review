param([string]$Compiler, [switch]$Hour, [switch]$Microphone, [switch]$CompatibleMicrophone)
$ErrorActionPreference = "Stop"
$projectRoot = Split-Path -Parent $PSScriptRoot
$output = Join-Path ([IO.Path]::GetTempPath()) ("voice-audio-test-" + [guid]::NewGuid().ToString('N') + ".exe")
$mapped=$null
Push-Location $projectRoot
try {
    if (!$Compiler) {
        $onPath=Get-Command g++.exe -ErrorAction SilentlyContinue
        if ($onPath) { $Compiler=$onPath.Source }
        else {
            $sdk=Join-Path $projectRoot '.deps/Tools/mingw1310_64'
            if (!(Test-Path -LiteralPath (Join-Path $sdk 'bin/g++.exe'))) {
                throw 'Pass -Compiler, put g++ on PATH, or prepare the project SDK with scripts/bootstrap-qt.ps1.'
            }
            if ($sdk -match '[^\x00-\x7f]') {
                foreach($letter in 'Q','P','O','N','M','L') {
                    $drive=$letter+':'
                    if([IO.Directory]::Exists($drive+'\')){continue}
                    & subst.exe $drive $sdk
                    if($LASTEXITCODE -eq 0){$mapped=$drive;$sdk=$drive+'\';break}
                }
                if(!$mapped){throw 'No free drive letter for the MinGW SDK.'}
            }
            $Compiler=Join-Path $sdk 'bin/g++.exe'
        }
    }
    & $Compiler -no-canonical-prefixes -std=c++20 -O2 -Wall -Wextra -static -I. tests/audio/timeline.cpp src/audio/audio.cpp -lole32 -luuid -lavrt -lwinmm -lmfreadwrite -lmfplat -lmfuuid -o $output
    if ($LASTEXITCODE -ne 0) { throw "Audio test compilation exited $LASTEXITCODE" }
    $testArguments = @()
    if ($Hour) { $testArguments += "--hour" }
    if ($Microphone) { $testArguments += "--microphone" }
    if ($CompatibleMicrophone) { $testArguments += "--compatible-microphone" }
    & $output @testArguments
    if ($LASTEXITCODE -ne 0) { throw "Audio tests exited $LASTEXITCODE" }
} finally {
    Pop-Location
    if ($mapped) { & subst.exe $mapped /D }
    if (Test-Path -LiteralPath $output) { Remove-Item -LiteralPath $output }
}
