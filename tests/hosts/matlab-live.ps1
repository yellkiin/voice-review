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
foreach($row in 0,2,1,3,18,200,90,4) {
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
    if($row -eq 0){
        $path=& $Probe $window document
        if ($LASTEXITCODE -ne 0 -or $path -ne "$dir\voice_fixture.m"){throw 'MATLAB document lookup at empty caret failed'}
        $null=New-Item -ItemType File -Path "$dir/done$row"
        'PASS MATLAB document identity at empty caret'
        continue
    }
    $file="$dir\voice_fixture.m"
    if($row -in 18,200,90){
        $position=@(& $Probe $window)
        if($LASTEXITCODE -ne 0 -or $position[0] -ne $file -or $position[2] -notlike "$row,*"){throw 'MATLAB native editor went to a different line'}
        if($row -eq 18){$near=$position}
        if($row -eq 200){
            $far=$position
            if($far[4] -ne $near[4] -or $far[3] -eq $near[3]){throw 'Distant duplicate anchors must have different identities'}
        }
        if($row -eq 90){
            foreach($mark in @($far,$near,$far)){
                if((& $Probe --locate-source $window $file $mark[3] $mark[4]) -ne 'selected'){throw 'MATLAB failed to reveal the selected source'}
                $readback=@(& $Probe $window)
                if($readback[2] -ne $mark[2] -or $readback[3] -ne $mark[3] -or $readback[4] -ne $mark[4]){throw 'MATLAB returned the other duplicate'}
            }
            if((Get-FileHash -LiteralPath $file).Hash -ne $original){throw 'MATLAB navigation changed the source file'}
            'PASS MATLAB native viewport navigation 90 -> 200 -> 18 -> 200; exact duplicate ranges and saved file confirmed'
        }
        $null=New-Item -ItemType File -Path "$dir/done$row"
        continue
    }
    if($row -eq 4){
        if((& $Probe --locate-source $window $file $anchor[3] $anchor[4]) -ne 'unverified'){throw 'Changed MATLAB file accepted an old range'}
        $null=New-Item -ItemType File -Path "$dir/done$row"
        'PASS MATLAB saved revision rejects old anchor'
        continue
    }
    $out=@(& $Probe $window 2>&1)
    $expected=if($row -eq 3){'last'}else{'same'}
    if($LASTEXITCODE -ne 0 -or $out[0] -ne "$dir\voice_fixture.m" -or $out[2] -notlike "$row,3*" -or $out[4] -ne $expected){throw "MATLAB selection failed ($dir): $out"}
    if($row -eq 2){
        $anchor=$out
        if($anchor[3] -notlike 'src2.m.*'){throw 'Missing saved native MATLAB anchor'}
        $original=(Get-FileHash -LiteralPath $file).Hash
    }elseif($row -eq 1){
        if((& $Probe --locate-source $window $file $anchor[3] $anchor[4]) -ne 'selected'){throw 'MATLAB native navigation failed'}
        $verified=@(& $Probe $window)
        if($verified[2] -ne $anchor[2] -or $verified[4] -ne $anchor[4] -or (Get-FileHash -LiteralPath $file).Hash -ne $original){throw 'Wrong duplicate or changed source content'}
        'PASS MATLAB native selection of second duplicate and source hash'
    }
    $null=New-Item -ItemType File -Path "$dir/done$row"
    "PASS MATLAB .m row $row [$expected]"
}
$deadline=[datetime]::UtcNow.AddSeconds(35)
while(!(Test-Path -LiteralPath "$dir/results.log") -and [datetime]::UtcNow -lt $deadline){Start-Sleep -Milliseconds 200}
if(!(Test-Path -LiteralPath "$dir/results.log") -or (Get-Content -Raw "$dir/results.log").Trim() -ne 'PASS MATLAB editor selections'){
    throw "MATLAB did not confirm completion. See $dir"
}
