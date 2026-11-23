param([Parameter(Mandatory)][string]$Probe,[string]$Code,[switch]$InstalledBridge)
$ErrorActionPreference='Stop'
if(!$Code) {
    $cmd=Get-Command code.cmd -ErrorAction SilentlyContinue
    if($cmd){$Code=Join-Path (Split-Path (Split-Path $cmd.Source -Parent) -Parent) 'Code.exe'}
    if(!$Code -or !(Test-Path -LiteralPath $Code)){throw 'Pass -Code pointing to the VS Code executable'}
}
$root=(Resolve-Path "$PSScriptRoot/../..").Path
$dir=Join-Path ([IO.Path]::GetTempPath()) ('VoiceCode-'+[guid]::NewGuid().ToString('N'))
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
$argsList=@('--disable-gpu','--disable-workspace-trust','--skip-welcome','--skip-release-notes',('--user-data-dir="'+$dir+'\profile"'),('--extensions-dir="'+$dir+'\extensions"'),('--extensionDevelopmentPath="'+$dev+'"'),('--extensionTestsPath="'+$PSScriptRoot+'\vscode-live.js"'))
$p=Start-Process -FilePath $Code -ArgumentList $argsList -WindowStyle Hidden -PassThru
if (!$p.WaitForExit(150000)) {throw "VS Code timed out. Profile and log in $dir"}
$results=Get-Content -LiteralPath "$dir/results.log"
$results
if($results[-1] -ne 'PASS all VS Code fixtures') {throw 'VS Code host acceptance failed'}
