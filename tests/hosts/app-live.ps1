param([Parameter(Mandatory)][string]$Application,[switch]$CheckReplacement,[switch]$ReplacementOnly)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type -AssemblyName System.Windows.Forms
Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class VoiceReviewFixture {
    private static System.Threading.Timer audioStop;
    public static void LimitMicrophone(IntPtr window) {
        audioStop=new System.Threading.Timer(_=>PostMessage(window,16,IntPtr.Zero,IntPtr.Zero),null,15000,-1);
    }
    public static void ClearLimit() {if(audioStop!=null) {audioStop.Dispose();audioStop=null;}}
    private delegate bool WindowVisit(IntPtr window,IntPtr arg);
    [DllImport("user32.dll")] private static extern bool EnumWindows(WindowVisit visitor,IntPtr arg);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] private static extern int GetWindowText(IntPtr hwnd,StringBuilder text,int size);
    [DllImport("user32.dll")] private static extern int GetWindowThreadProcessId(IntPtr window,out int process);
    public static int Owner(IntPtr window){int p;GetWindowThreadProcessId(window,out p);return p;}
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window,uint code,IntPtr w,IntPtr l);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window,int cmd);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    public static IntPtr Find(int pid,string title) {
        IntPtr result=IntPtr.Zero;
        EnumWindows((h,a)=>{int found; GetWindowThreadProcessId(h,out found);if(found!=pid)return true;
            var text=new StringBuilder(300);GetWindowText(h,text,text.Capacity);
            if(text.ToString()!=title)return true;result=h;return false;},IntPtr.Zero);
        return result;
    }
}
'@
$appExe=(Resolve-Path -LiteralPath $Application).Path
$id=[guid]::NewGuid().ToString('N')
$tempBase=[IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
$fixtureDir=Join-Path $tempBase ('VoiceReviewApp-'+$id)
$null=New-Item -ItemType Directory -Path $fixtureDir
$marker=Join-Path $fixtureDir 'fixture-owner'
[IO.File]::WriteAllText($marker,$id)
$project=Join-Path $fixtureDir 'review'
$file=Join-Path $fixtureDir ('voice-fixture-'+$id+'.docx')
$db=Join-Path $project 'review.sqlite3'
$word=$null
$doc=$null
$script:voice=$null
$script:window=[intptr]::Zero
$script:root=$null
function Launch([bool]$OpenFile) {
    $argsList=@('--project',('"'+$project+'"'))
    if($OpenFile){$argsList+=('"'+$file+'"')}
    $script:voice=Start-Process -FilePath $appExe -ArgumentList $argsList -WindowStyle Hidden -PassThru
    for($i=0;$i -lt 80;$i++){
        $script:window=[VoiceReviewFixture]::Find($script:voice.Id,'语音批注')
        if($script:window -ne [intptr]::Zero){break}
        if($script:voice.HasExited){throw "Application exited with code $($script:voice.ExitCode)"}
        Start-Sleep -Milliseconds 100
    }
    if($script:window -eq [intptr]::Zero){throw 'Sidebar window did not appear'}
    $null=[VoiceReviewFixture]::ShowWindow($script:window,4)
    $script:root=[Windows.Automation.AutomationElement]::FromHandle($script:window)
}
function Stop-FixtureApp {
    if(!$script:voice -or $script:voice.HasExited){return}
    $null=[VoiceReviewFixture]::PostMessage($script:window,16,[intptr]::Zero,[intptr]::Zero)
    if(!$script:voice.WaitForExit(6000)) {
        # Only the exact newly launched acceptance process may be stopped.
        $script:voice.Kill()
        $script:voice.WaitForExit()
        throw 'Fixture application failed to close normally'
    }
}
function Element([string]$Match,[string]$Type='', [bool]$Enabled=$false) {
    $elements=$script:root.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)
    foreach($el in $elements) {
        if($el.Current.Name -like $Match -and (!$Type -or $el.Current.ControlType.ProgrammaticName -eq "ControlType.$Type") -and (!$Enabled -or $el.Current.IsEnabled)){return $el}
    }
}
function Wait-Element([string]$Match,[string]$Type='', [bool]$Enabled=$false) {
    for($i=0;$i -lt 30;$i++){
        $el=Element $Match $Type $Enabled
        if($el){return $el}
        Start-Sleep -Milliseconds 100
    }
    $seen=$script:root.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)
    $labels=@($seen | ForEach-Object {$_.Current.Name} | Where-Object {$_})
    throw "Missing [$Match $Type]. Sidebar: $($labels -join ' / ')"
}
function Press([string]$Label) {
    $el=Wait-Element $Label 'Button' $true
    $el.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
}
function Bind-FixtureWindow([int]$WordWindow) {
    $null=[VoiceReviewFixture]::SetForegroundWindow($script:window)
    $more=Wait-Element '更多'
    $more.SetFocus()
    if([VoiceReviewFixture]::GetForegroundWindow() -ne $script:window){throw 'The acceptance sidebar is not active'}
    [Windows.Forms.SendKeys]::SendWait(' ')
    Start-Sleep -Milliseconds 200
    [Windows.Forms.SendKeys]::SendWait('{HOME}{ENTER}')
    for($i=0;$i -lt 25;$i++) {
        $dialogWindow=[VoiceReviewFixture]::Find($script:voice.Id,'绑定窗口')
        if($dialogWindow -ne [intptr]::Zero){break}
        Start-Sleep -Milliseconds 100
    }
    if($dialogWindow -eq [intptr]::Zero){throw 'Bind-window dialog did not appear'}
    $dialog=[Windows.Automation.AutomationElement]::FromHandle($dialogWindow)
    $comboCondition=New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::ControlTypeProperty,[Windows.Automation.ControlType]::ComboBox)
    $combo=$dialog.FindFirst([Windows.Automation.TreeScope]::Descendants,$comboCondition)
    if(!$combo){throw 'Target window chooser unavailable'}
    $combo.SetFocus()
    if([VoiceReviewFixture]::GetForegroundWindow() -ne $dialogWindow){throw 'Target window chooser is not active'}
    [Windows.Forms.SendKeys]::SendWait(('voice-fixture-'+$id))
    Start-Sleep -Milliseconds 200
    $matches=$false
    $target='*voice-fixture-'+$id+'*'+$WordWindow.ToString('x')+'*'
    try {
        $selected=$combo.GetCurrentPattern([Windows.Automation.SelectionPattern]::Pattern).GetCurrentSelection()
        foreach($el in $selected){if($el.Current.Name -like $target){$matches=$true}}
    }catch{}
    try {if($combo.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).Current.Value -like $target){$matches=$true}}catch{}
    if(!$matches){throw 'Chosen window is not confirmed as the exact synthetic Word HWND'}
    [Windows.Forms.SendKeys]::SendWait('{ENTER}')
}
function Read-Database([string]$Mode) {
    $source=@'
import json, os, sqlite3, sys, wave
from pathlib import Path
db, mode, path = sys.argv[1:]
with sqlite3.connect(Path(db).as_uri() + "?mode=ro", uri=True) as connection:
    notes = connection.execute("select kind, first, last, location,quote,correction,interrupted from note order by rowid").fetchall()
    recordings = connection.execute("select closed,samples,document from recording").fetchall()
    assert len(notes)==2 and len(recordings)==1, (len(notes),len(recordings))
    full, clip = notes
    assert full[0]=="full" and clip[0]=="clip" and clip[2]>clip[1]>=0 and clip[4]=="repeat" and "13" in clip[3], notes
    assert os.path.normcase(os.path.normpath(recordings[0][2]))==os.path.normcase(path)
    if mode=="ongoing":
        assert recordings[0][0]==0 and full[2] is None
    else:
        assert recordings[0][0]==1 and recordings[0][1]>=full[2]>clip[2], (full,clip)
        assert clip[5]=="fixture-revision-v1" and full[6]==clip[6]==0
        playback=Path(db).parent/"tmp"/"playback.wav"
        if mode=="reopened":
            assert not playback.exists(), "playback cache survived closing the application"
        else:
            with wave.open(str(playback),"rb") as f:
                assert (f.getframerate(),f.getsampwidth(),f.getnchannels(),f.getnframes())==(16000,2,1,clip[2]-clip[1])
    print(json.dumps({"mode":mode,"recording_samples":recordings[0][1],"clip_start":clip[1],"clip_end":clip[2]}))
'@
    $checker=Join-Path $fixtureDir 'verify.py'
    [IO.File]::WriteAllText($checker,$source)
    & python $checker $db $Mode $file
    if($LASTEXITCODE -ne 0){throw "Database/audio assertion failed: $Mode"}
}
function Verify-Replacement {
    Launch $false
    $combo=Wait-Element '已审阅文档' 'ComboBox'
    if(Element '*repeat*' 'ListItem'){throw 'Replacement displayed original notes by default'}
    if((Wait-Element '开始全局录音' 'Button').Current.IsEnabled){throw 'New object accepted recording without binding'}
    $null=[VoiceReviewFixture]::SetForegroundWindow($script:window)
    $combo.SetFocus()
    if([VoiceReviewFixture]::GetForegroundWindow() -ne $script:window){throw 'Fixture sidebar did not receive focus'}
    $expand=$combo.GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern)
    $expand.Expand();Start-Sleep -Milliseconds 150
    [Windows.Forms.SendKeys]::SendWait('{END}{ENTER}')
    $null=Wait-Element '*repeat*' 'ListItem'
    if((Wait-Element '开始全局录音' 'Button').Current.IsEnabled){throw 'Historical group accepted new recording'}
    if((Wait-Element '开始选区批注' 'Button').Current.IsEnabled){throw 'Historical group accepted a new clip'}
    $combo.SetFocus();$expand.Expand();Start-Sleep -Milliseconds 150
    [Windows.Forms.SendKeys]::SendWait('{HOME}{ENTER}')
    Start-Sleep -Milliseconds 250
    if(Element '*repeat*' 'ListItem'){throw 'History remained after selecting current object'}
    Stop-FixtureApp
    'PASS real sidebar: identical replacement defaults to empty current group; old notes readable in history; unbound recording disabled'
}
try {
    if($ReplacementOnly){
        $seed=Join-Path (Split-Path $appExe -Parent) 'store_test.exe'
        & $seed --seed-replacement-ui $project
        if($LASTEXITCODE){throw 'Fresh local replacement fixture could not be created'}
        Verify-Replacement
        return
    }
    $preexisting=@(Get-Process WINWORD -ErrorAction SilentlyContinue | ForEach-Object {$_.Id})
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive=[IO.Compression.ZipFile]::Open($file,[IO.Compression.ZipArchiveMode]::Create)
    try {
        $parts=@{
            '[Content_Types].xml'='<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>'
            '_rels/.rels'='<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="doc" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/></Relationships>'
            'word/document.xml'='<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body><w:p><w:r><w:t>repeat alpha repeat beta</w:t></w:r></w:p><w:sectPr/></w:body></w:document>'
        }
        foreach($part in $parts.GetEnumerator()){
            $writer=[IO.StreamWriter]::new($archive.CreateEntry($part.Key).Open())
            try{$writer.Write($part.Value)}finally{$writer.Dispose()}
        }
    }finally{$archive.Dispose()}
    'Created isolated synthetic DOCX'
    $word=New-Object -ComObject Word.Application
    $word.Visible=$true
    $doc=$word.Documents.Open($file)
    $nativeWord=[int]$doc.ActiveWindow.Hwnd
    if($preexisting -contains [VoiceReviewFixture]::Owner([intptr]$nativeWord)) {
        $discard=0;$doc.Close([ref]$discard);$doc=$null;$word=$null
        throw 'COM did not create a fresh Word instance'
    }
    $word.WindowState=0
    $word.Left=35;$word.Top=45;$word.Width=650;$word.Height=470
    $doc.Range(13,19).Select()
    'Selected second occurrence in new Word process'
    Launch (!$preexisting.Count)
    'Started portable sidebar'
    if($preexisting.Count){Bind-FixtureWindow $nativeWord}
    $doc.Activate()
    $doc.Range(13,19).Select()
    $null=[VoiceReviewFixture]::SetForegroundWindow([intptr]$doc.ActiveWindow.Hwnd)
    $null=Wait-Element '*13*repeat*'
    [VoiceReviewFixture]::LimitMicrophone($script:window)
    Press '开始全局录音'
    $null=Wait-Element '结束全局录音' 'Button'
    Start-Sleep -Milliseconds 550
    Press '开始选区批注'
    $null=Wait-Element '正在录制这条批注'
    Start-Sleep -Milliseconds 950
    Press '结束这条批注'
    $null=Wait-Element '*全局录音继续*'
    Read-Database 'ongoing'
    Press '回听'
    $null=Wait-Element '正在回听*'
    $edit=Wait-Element '人工修订' 'Edit' $true
    try { $edit.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).SetValue('fixture-revision-v1') }
    catch {
        $null=[VoiceReviewFixture]::SetForegroundWindow($script:window)
        $edit.SetFocus()
        if([VoiceReviewFixture]::GetForegroundWindow() -ne $script:window){throw 'Fixture did not receive focus'}
        [Windows.Forms.SendKeys]::SendWait('fixture-revision-v1')
    }
    Start-Sleep -Milliseconds 400
    Press '结束全局录音'
    $null=Wait-Element '录音已保存'
    [VoiceReviewFixture]::ClearLimit()
    Read-Database 'closed'
    Stop-FixtureApp
    Launch $false
    $item=Wait-Element '*repeat*' 'ListItem'
    $item.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
    $edit=Wait-Element '人工修订' 'Edit' $true
    try {$revision=$edit.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).Current.Value}
    catch {$revision=$edit.GetCurrentPattern([Windows.Automation.TextPattern]::Pattern).DocumentRange.GetText(-1)}
    if($revision.Trim() -ne 'fixture-revision-v1'){throw 'Revision did not reload in the editor'}
    Read-Database 'reopened'
    Stop-FixtureApp
    'PASS real sidebar: global and clip, continuous global capture, playback WAV, revision and clean restart'
    if($CheckReplacement) {
        $discard=0;$doc.Close([ref]$discard);$doc=$null;$word.Quit([ref]$discard);$word=$null
        # Preserve identical bytes at the original path, but create a genuinely new file.
        [IO.File]::Move($file,$file+'.original')
        [IO.File]::Copy($file+'.original',$file)
        Verify-Replacement
    }
} finally {
    [VoiceReviewFixture]::ClearLimit()
    try {Stop-FixtureApp} finally {
        $discard=0
        if($doc){$doc.Close([ref]$discard)}
        if($word){$word.Quit([ref]$discard)}
        $resolved=[IO.Path]::GetFullPath($fixtureDir)
        if([IO.Path]::GetDirectoryName($resolved) -eq $tempBase -and [IO.Path]::GetFileName($resolved) -eq ('VoiceReviewApp-'+$id) -and
           (Test-Path -LiteralPath $marker) -and [IO.File]::ReadAllText($marker) -eq $id){
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
}
