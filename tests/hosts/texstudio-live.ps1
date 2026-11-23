param([string]$Editor)
$ErrorActionPreference='Stop'
if (!$Editor) {
    $packages=Get-ItemProperty HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*,HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\* -ErrorAction SilentlyContinue
    $entry=$packages | Where-Object DisplayName -like 'TeXstudio*' | Select-Object -First 1
    if ($entry.InstallLocation) { $Editor=Join-Path $entry.InstallLocation.Trim('"') 'texstudio.exe' }
}
if (!$Editor -or ![IO.File]::Exists($Editor)) { throw 'Pass the TeXstudio executable using -Editor.' }
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class VoiceTexFixtureWindow {
    private delegate bool Visitor(IntPtr window,IntPtr context);
    [DllImport("user32.dll")] static extern bool EnumWindows(Visitor callback,IntPtr context);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window,out uint process);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr window,StringBuilder text,int size);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window,int command);
    public static IntPtr Find(int process,string path) {
        IntPtr found=IntPtr.Zero;
        EnumWindows(delegate(IntPtr window,IntPtr context) {
            uint pid;GetWindowThreadProcessId(window,out pid);
            if(pid==process) {
                var name=new StringBuilder(1024);GetWindowText(window,name,name.Capacity);
                if(name.ToString().StartsWith(path+" - ",StringComparison.OrdinalIgnoreCase)) {found=window;return false;}
            }
            return true;
        },IntPtr.Zero);
        return found;
    }
}
'@
$base=[IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
$name='VoiceReview-TeXstudio-'+[Guid]::NewGuid().ToString('N')
$dir=[IO.Path]::GetFullPath((Join-Path $base $name))
$config=Join-Path $dir 'config'
$macros=Join-Path $config 'macro'
$null=[IO.Directory]::CreateDirectory($macros)
$file=Join-Path $dir 'voice-fixture.tex'
$utf8=[Text.UTF8Encoding]::new($false)
[IO.File]::WriteAllText($file,'repeat alpha repeat',$utf8)
$hash=(Get-FileHash -LiteralPath $file).Hash
[IO.File]::WriteAllLines((Join-Path $config 'texstudio.ini'),@('[texmaker]','Update\AutoCheck=false'),$utf8)
function Add-FixtureMacro([int]$Index,[string]$Body) {
    $macro=@{formatVersion=2;name="Fixture $Index";type='Script';tag=@($Body -split '\r?\n');trigger='?load-file';shortcut='';description=@();menu='';abbrev=''}
    [IO.File]::WriteAllText((Join-Path $macros "Macro_$Index.txsMacro"),($macro | ConvertTo-Json -Depth 4),$utf8)
}
$index=0
foreach($start in 13,0,7) {
    $width=if($start -eq 7){5}else{6}
    Add-FixtureMacro $index ('cursor=new QDocumentCursor(editor.document(),0,'+$start+',0,'+($start+$width)+');')
    $index++
    $reader=@'
information("VoiceReviewFixture "+JSON.stringify({path:app.getCurrentFileName(),row:[cursor.anchorLineNumber(),cursor.anchorColumnNumber(),cursor.lineNumber(),cursor.columnNumber(),cursor.selectedText()]}));
'@
    Add-FixtureMacro $index $reader
    $index++
}
try {
    $app=Start-Process -FilePath $Editor -ArgumentList @('--start-always','--no-session','--config',('"'+$config+'"'),('"'+$file+'"')) -WindowStyle Hidden -PassThru
    $desktop=[Windows.Automation.AutomationElement]::RootElement
    $owned=[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ProcessIdProperty,$app.Id)
    $rows=@()
    $deadline=[DateTime]::UtcNow.AddSeconds(18)
    do {
        Start-Sleep -Milliseconds 100
        foreach($window in $desktop.FindAll([Windows.Automation.TreeScope]::Children,$owned)) {
            $item=$window.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty,[Windows.Automation.ControlType]::Text))
            if(!$item){continue}
            $label=$item.Current.Name
            if ($label -notlike 'VoiceReviewFixture {*') {continue}
            $receipt=$label.Substring(19) | ConvertFrom-Json
            if([IO.Path]::GetFullPath($receipt.path) -ine $file){throw 'Wrong source path.'}
            $rows+=,@($receipt.row)
            $button=$window.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty,[Windows.Automation.ControlType]::Button))
            $button.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
            Start-Sleep -Milliseconds 100
        }
    } while ($rows.Count -lt 3 -and [DateTime]::UtcNow -lt $deadline -and !$app.HasExited)
    if($rows.Count -ne 3 -or ($rows[0] -join ',') -cne '0,13,0,19,repeat' -or ($rows[1] -join ',') -cne '0,0,0,6,repeat' -or ($rows[2] -join ',') -cne '0,7,0,12,alpha') {throw ('Wrong native selections: '+($rows | ConvertTo-Json -Compress))}
    $hwnd=[VoiceTexFixtureWindow]::Find($app.Id,$file)
    if($hwnd -eq [IntPtr]::Zero){throw 'The native title did not identify the exact synthetic file.'}
    $null=[VoiceTexFixtureWindow]::ShowWindow($hwnd,4)
    $main=[Windows.Automation.AutomationElement]::FromHandle($hwnd)
    $editorControl=$main.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ClassNameProperty,'QEditor'))
    if(!$editorControl){throw 'The actual source editor was not accessible.'}
    $pattern=$null
    $hasText=$editorControl.TryGetCurrentPattern([Windows.Automation.TextPattern]::Pattern,[ref]$pattern)
    "PASS TeXstudio native active cursor: correct path, [13,19), [0,6), [7,12) and text. External QEditor TextPattern: $hasText"
} finally {
    if($app -and !$app.HasExited) {$app.Kill();$app.WaitForExit(5000) | Out-Null}
    if((Get-FileHash -LiteralPath $file).Hash -ne $hash) {throw 'The synthetic source file changed.'}
    if([IO.Path]::GetDirectoryName($dir) -eq $base -and [IO.Path]::GetFileName($dir) -eq $name) {
        Remove-Item -LiteralPath $dir -Recurse -Force
    }
}
