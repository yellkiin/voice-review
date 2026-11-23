param([Parameter(Mandatory)][string]$Probe,[string]$Matlab)
$ErrorActionPreference='Stop'
if(!$Matlab) {
    $cmd=Get-Command matlab.exe -ErrorAction SilentlyContinue
    if(!$cmd){throw 'Pass -Matlab pointing to the MATLAB executable'}
    $Matlab=$cmd.Source
}
$root=(Resolve-Path "$PSScriptRoot/../..").Path
if(Get-Process MATLAB,MATLABWindow -ErrorAction SilentlyContinue) {throw 'Existing MATLAB process. Isolated desktop test skipped.'}
$dir=Join-Path ([IO.Path]::GetTempPath()) ('VoiceMatlab-'+[guid]::NewGuid().ToString('N'))
$null=New-Item -ItemType Directory -Path $dir
$env:VOICE_FIXTURE_DIR=$dir
$env:MATLAB_PREFDIR=Join-Path $dir 'prefs'
$matlabCommand="addpath('"+$root.Replace("'","''")+"/bridges/matlab');addpath('"+$PSScriptRoot.Replace("'","''")+"');matlab_live_fixture"
$p=Start-Process -FilePath $Matlab -ArgumentList @('-desktop','-nosplash','-sd',('"'+$dir+'"'),'-logfile',('"'+$dir+'\startup.log"'),'-r',('"'+$matlabCommand+'"')) -WindowStyle Hidden -PassThru
foreach($row in 2,1,3) {
    $timeout=[datetime]::Now.AddSeconds(120)
    while(!(Test-Path "$dir/ready$row")) {
        if(Test-Path "$dir/results.log"){ throw (Get-Content -Raw "$dir/results.log") }
        if([datetime]::Now -ge $timeout){throw "MATLAB startup timeout. See $dir"}
        Start-Sleep -Milliseconds 300
    }
    $window=(& $Probe --window 'MATLAB R2025a')
    if(!$window) {throw "Cannot identify fixture desktop. See $dir"}
    Write-Output ("Fixture engine PID "+(Get-Content "$dir/ready$row")+"; window "+$window)
    Get-Process MATLAB,MATLABWindow -ErrorAction SilentlyContinue | ForEach-Object {Write-Output ("Fixture process "+$_.Id+" "+$_.ProcessName+" HWND "+$_.MainWindowHandle.ToInt64())}
    Get-CimInstance Win32_Process -Filter "name='MATLAB.exe' or name='MATLABWindow.exe'" | ForEach-Object {Write-Output ("Fixture lineage "+$_.ProcessId+" parent "+$_.ParentProcessId+" "+$_.ExecutablePath)}
    $out=@(& $Probe $window 2>&1)
    $expected=if($row -eq 3){'last'}else{'same'}
    if($LASTEXITCODE -ne 0 -or $out[0] -ne "$dir\voice_fixture.m" -or $out[2] -notlike "$row,3*" -or $out[4] -ne $expected){throw "MATLAB selection failed ($dir): $out"}
    $null=New-Item -ItemType File -Path "$dir/done$row"
    "PASS MATLAB .m row $row [$expected]"
}
