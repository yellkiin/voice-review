param(
    [ValidateSet("Follow","Idle","Both")][string]$Mode="Both",
    [string]$QtRoot=".deps",
    [string]$Application="build/qt-release/VoiceReview.exe",
    [string]$OutputDirectory="build/performance",
    [int]$IdleSeconds=300
)
$ErrorActionPreference="Stop"
$projectRoot=Split-Path -Parent $PSScriptRoot
Push-Location $projectRoot
try {
    $qt=(Resolve-Path -LiteralPath $QtRoot).Path
    $output=[IO.Path]::GetFullPath($OutputDirectory)
    [IO.Directory]::CreateDirectory($output) | Out-Null
    if ($Mode -in @("Idle","Both")) {
        python tests/perf/idle.py $Application $qt (Join-Path $output "idle.json") --seconds $IdleSeconds
        if($LASTEXITCODE -ne 0){throw "Idle resource probe failed"}
    }
    if ($Mode -in @("Follow","Both")) {
        $binary=Join-Path $output "follow-probe.exe"
        $oldPath=$env:PATH
        $mapped=$null
        try {
            if($qt -match '[^\x00-\x7f]') {
                foreach($letter in 'Q','P','O','N','M','L') {
                    $candidate=$letter+':'
                    if([IO.Directory]::Exists($candidate+'\')){continue}
                    & subst.exe $candidate $qt
                    if($LASTEXITCODE -eq 0){$mapped=$candidate;$qt=$candidate+'\';break}
                }
                if(!$mapped){throw 'No drive letter available for MinGW SDK'}
            }
            $cxx=Join-Path $qt "Tools/mingw1310_64/bin/g++.exe"
            $env:PATH=(Join-Path $qt 'bin')+';'+(Split-Path -Parent $cxx)+';'+$oldPath
            $relativeBinary=[IO.Path]::GetRelativePath($projectRoot,$binary)
            & $cxx -no-canonical-prefixes -municode -std=c++20 -O2 -DUNICODE -D_UNICODE "-I$qt/include" "-I$qt/include/QtCore" tests/perf/follow.cpp src/app/follower.cpp "-L$qt/lib" -lQt6Core -ldwmapi -ldxgi -ld3d11 -lgdi32 -luser32 -o $relativeBinary
            if ($LASTEXITCODE -ne 0) { throw "Follower probe compilation failed" }
            & $binary $output
            if ($LASTEXITCODE -ne 0) { throw "Desktop edge probe failed" }
            python tests/perf/analyze.py $output
            if ($LASTEXITCODE -ne 0) { throw "Desktop edge analysis failed" }
        } finally { $env:PATH=$oldPath; if($mapped){ & subst.exe $mapped /D } }
    }
} finally { Pop-Location }
