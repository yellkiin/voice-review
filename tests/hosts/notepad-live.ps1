param([Parameter(Mandatory)][string]$Probe,[switch]$Inspect)
$ErrorActionPreference='Stop'
if(Get-Process Notepad -ErrorAction SilentlyContinue) {throw 'Existing Notepad window. Isolated fixture skipped.'}
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type 'using System; using System.Runtime.InteropServices; public static class VoiceFixtureNative { [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window,uint msg,IntPtr w,IntPtr l); [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window,int cmd); }'
$dir=Join-Path ([IO.Path]::GetTempPath()) ('VoiceNotepad-'+[guid]::NewGuid().ToString('N'))
$null=New-Item -ItemType Directory -Path $dir
$stem='voice-note-fixture-'+[guid]::NewGuid().ToString('N')
$file=Join-Path $dir ($stem+'.txt')
[IO.File]::WriteAllText($file,'repeat alpha repeat')
$launched=Start-Process notepad.exe -ArgumentList ('"'+$file+'"') -WindowStyle Hidden -PassThru
try {
    for($n=0;$n -lt 40;$n++){
        Start-Sleep -Milliseconds 250
        $fixtureWindow=(& $Probe --window $stem)
        if($fixtureWindow){break}
    }
    if(!$fixtureWindow){throw 'Notepad did not expose the new fixture window'}
    $null=[VoiceFixtureNative]::ShowWindow([intptr][long]$fixtureWindow,4)
    Start-Sleep -Milliseconds 700
    $root=[Windows.Automation.AutomationElement]::FromHandle([intptr][long]$fixtureWindow)
    $items=$root.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)
    foreach($el in $items) {
        $control=$el.Current.ControlType.ProgrammaticName
        if($Inspect -and (($control -like '*TabItem' -and $el.Current.Name -like '*voice-note-fixture*') -or $control -like '*Document' -or $control -like '*Edit')) {
            "Control=$control Name=$($el.Current.Name) Id=$($el.Current.AutomationId) Help=$($el.Current.HelpText) Status=$($el.Current.ItemStatus)"
        }
        if($control -like '*Document' -or $control -like '*Edit'){
            try {$text=$el.GetCurrentPattern([Windows.Automation.TextPattern]::Pattern)}catch{}
        }
    }
    if(!$text){throw 'No selectable Notepad text pattern'}
    foreach($start in 13,0,7) {
        $range=$text.DocumentRange.Clone()
        $range.MoveEndpointByRange([Windows.Automation.Text.TextPatternRangeEndpoint]::End,$range,[Windows.Automation.Text.TextPatternRangeEndpoint]::Start)
        $null=$range.Move([Windows.Automation.Text.TextUnit]::Character,$start)
        $count=if($start -eq 7){5}else{6}
        $null=$range.MoveEndpointByUnit([Windows.Automation.Text.TextPatternRangeEndpoint]::End,[Windows.Automation.Text.TextUnit]::Character,$count)
        $range.Select()
        $expected=if($start -eq 7){'alpha'}else{'repeat'}
        if($text.GetSelection()[0].GetText(-1) -ne $expected) {throw 'Native test selection failed'}
        $ErrorActionPreference='Continue'
        $lines=@(& $Probe $fixtureWindow 2>&1)
        $ErrorActionPreference='Stop'
        if($LASTEXITCODE -eq 0) {throw 'Notepad accepted a filename without verified full path'}
        "PASS Notepad selection $start [$expected] declined without full-path identity"
    }
} finally {
    if($fixtureWindow){$null=[VoiceFixtureNative]::PostMessage([intptr][long]$fixtureWindow,16,[intptr]::Zero,[intptr]::Zero)}
}
