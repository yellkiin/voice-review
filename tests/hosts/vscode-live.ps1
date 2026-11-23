param([Parameter(Mandatory)][string]$Probe,[string]$Code,[switch]$InstalledBridge)
$ErrorActionPreference='Stop'
if(!$Code) {
    $cmd=Get-Command code.cmd -ErrorAction SilentlyContinue
    if($cmd){$Code=Join-Path (Split-Path (Split-Path $cmd.Source -Parent) -Parent) 'Code.exe'}
    if(!$Code -or !(Test-Path -LiteralPath $Code)){throw 'Pass -Code pointing to the VS Code executable'}
}
$root=(Resolve-Path "$PSScriptRoot/../..").Path
$fixtureBase=[IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
$name='VoiceCode-'+[guid]::NewGuid().ToString('N')
$dir=Join-Path $fixtureBase $name
$null=New-Item -ItemType Directory -Path $dir
$env:VOICE_FIXTURE_DIR=$dir
$env:VOICE_PROBE=$Probe
$null=New-Item -ItemType Directory -Path "$dir/profile/User" -Force
[IO.File]::WriteAllText("$dir/profile/User/settings.json",'{"window.title":"${activeEditorShort} - Visual Studio Code","window.restoreWindows":"none"}')
$dev=Join-Path $root 'bridges/vscode'
if($InstalledBridge){
    $env:PATH=(Join-Path (Split-Path $Code -Parent) 'bin')+';'+$env:PATH
    & "$root/scripts/install-editor.ps1" -Editor VSCode -SourceRoot $root -ExtensionsRoot "$dir/extensions"
    $dev=Join-Path $dir 'test-harness'
    $null=New-Item -ItemType Directory -Path $dev
    [IO.File]::WriteAllText("$dev/package.json",'{"name":"voice-review-acceptance","publisher":"local-fixture","version":"1.0.0","engines":{"vscode":"^1.90.0"}}')
}
$argsList=@('--verbose','--disable-updates','--disable-gpu','--disable-workspace-trust','--skip-welcome','--skip-release-notes',('--user-data-dir="'+$dir+'\profile"'),('--extensions-dir="'+$dir+'\extensions"'),('--extensionDevelopmentPath="'+$dev+'"'),('--extensionTestsPath="'+$PSScriptRoot+'\vscode-live.js"'))
$start=[Diagnostics.ProcessStartInfo]::new()
$start.FileName=$Code
$start.Arguments=$argsList -join ' '
$start.UseShellExecute=$false
$start.CreateNoWindow=$true
$start.WindowStyle=[Diagnostics.ProcessWindowStyle]::Hidden
$start.RedirectStandardOutput=$true
$start.RedirectStandardError=$true
$p=[Diagnostics.Process]::Start($start)
try {
    $stdout=$p.StandardOutput.ReadToEndAsync()
    $stderr=$p.StandardError.ReadToEndAsync()
    if (!$p.WaitForExit(150000)) {throw "VS Code timed out. Profile and log in $dir"}
    if(!(Test-Path -LiteralPath "$dir/results.log")) {
        foreach($output in $stderr,$stdout){
            if($output.Wait(1000)){($output.Result -split '\r?\n') | Select-Object -Last 12}
        }
        throw "VS Code exited $($p.ExitCode) before the fixture started. Profile: $dir"
    }
}finally{$p.Dispose()}
$results=Get-Content -LiteralPath "$dir/results.log"
$results
if($results[-1] -ne 'PASS all VS Code fixtures') {throw 'VS Code host acceptance failed'}
$resolved=[IO.Path]::GetFullPath($dir)
if([IO.Path]::GetDirectoryName($resolved) -eq $fixtureBase -and [IO.Path]::GetFileName($resolved) -ceq $name){
    $cleanupDeadline=[DateTime]::UtcNow.AddSeconds(30)
    while(Test-Path -LiteralPath $resolved){
        try { Remove-Item -LiteralPath $resolved -Recurse -Force }
        catch [IO.IOException] {
            if([DateTime]::UtcNow -ge $cleanupDeadline){throw}
            Start-Sleep -Milliseconds 200
        }
    }
}
