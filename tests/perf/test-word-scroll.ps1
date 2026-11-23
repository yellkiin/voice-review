param(
    [string]$Baseline = '2462d46e9405669a82c91f64e342a7dfbe1d3193',
    [string]$Output = 'build/word-scroll-bench',
    [ValidateRange(1,100)][int]$Pairs = 8,
    [string]$Cxx = 'g++.exe'
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$outputDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
[void][IO.Directory]::CreateDirectory($outputDir)
$baseSource = Join-Path $outputDir 'baseline-source'
$archive = Join-Path $outputDir 'baseline-source.zip'
& git -c "safe.directory=$root" -C $root archive --format=zip "--output=$archive" $Baseline src/host
if ($LASTEXITCODE) { throw 'Could not read the baseline revision' }
Expand-Archive -LiteralPath $archive -DestinationPath $baseSource -Force
$harness = Join-Path $PSScriptRoot 'word_scroll_probe.cpp'
foreach($revision in 'before','after') {
    $source = if ($revision -eq 'before'){ Join-Path $baseSource 'src/host' } else { Join-Path $root 'src/host' }
    $probe = Join-Path $outputDir ("word-scroll-$revision.exe")
    & $Cxx '-std=c++20' '-municode' '-static' '-O2' "-I$source" $harness (Join-Path $source 'hosts.cpp') (Join-Path $source 'highlights.cpp') '-loleacc' '-loleaut32' '-lole32' '-luuid' '-luiautomationcore' '-ladvapi32' '-lgdi32' '-o' $probe
    if ($LASTEXITCODE) { throw "Could not compile $revision Word probe" }
    & python (Join-Path $PSScriptRoot 'word_scroll.py') $probe (Join-Path $outputDir $revision) --pairs $Pairs
    if ($LASTEXITCODE) { throw "$revision Word measurement failed" }
}
