param([Parameter(Mandatory)][string]$Application,[switch]$CheckReplacement,[switch]$ReplacementOnly,[switch]$SingleClick,
      [switch]$VSCode,[string]$Probe)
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
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window,IntPtr after,int x,int y,int width,int height,uint flags);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr w);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] private static extern IntPtr GetProp(IntPtr w,string name);
    [StructLayout(LayoutKind.Sequential)] private struct Rect { public int left,top,right,bottom; }
    [StructLayout(LayoutKind.Sequential)] private struct Point { public int x,y; }
    [DllImport("user32.dll")] private static extern bool GetWindowRect(IntPtr window,out Rect rect);
    [DllImport("user32.dll")] private static extern bool GetCursorPos(out Point point);
    [DllImport("user32.dll")] private static extern bool SetCursorPos(int x,int y);
    [DllImport("user32.dll")] private static extern IntPtr WindowFromPoint(Point p);
    [DllImport("user32.dll")] private static extern IntPtr GetAncestor(IntPtr window,uint kind);
    [DllImport("user32.dll")] private static extern void mouse_event(uint flags,uint dx,uint dy,uint data,UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    public static System.Collections.Generic.HashSet<long> ExistingWindows() {
        var result=new System.Collections.Generic.HashSet<long>();
        EnumWindows((h,a)=>{result.Add(h.ToInt64());return true;},IntPtr.Zero);
        return result;
    }
    public static bool ShowsFile(IntPtr h,string filename) {
        var text=new StringBuilder(512);GetWindowText(h,text,text.Capacity);
        return text.ToString().Contains(filename);
    }
    public static string FocusState(IntPtr window) {
        Rect r;GetWindowRect(window,out r);
        var p=new Point{x=(r.left+r.right)/2,y=(r.top+r.bottom)/2};
        var hit=GetAncestor(WindowFromPoint(p),2);
        return String.Format("target={0} pid={1} rect={2},{3},{4},{5} hit={6} hit-pid={7} foreground={8}",
            window,Owner(window),r.left,r.top,r.right,r.bottom,hit,Owner(hit),GetForegroundWindow());
    }
    public static bool FocusFixture(IntPtr window) {
        SetForegroundWindow(window);
        if(GetForegroundWindow()==window)return true;
        SetWindowPos(window,new IntPtr(-1),0,0,0,0,0x13);
        try {
            Rect r; Point old;
            if(!GetWindowRect(window,out r)||!GetCursorPos(out old))return false;
            var target=new Point{x=(r.left+r.right)/2,y=(r.top+r.bottom)/2};
            if(GetAncestor(WindowFromPoint(target),2)!=window)return false;
            SetCursorPos(target.x,target.y);
            mouse_event(2,0,0,0,UIntPtr.Zero);
            mouse_event(4,0,0,0,UIntPtr.Zero);
            SetCursorPos(old.x,old.y);
            for(int i=0;i<30&&GetForegroundWindow()!=window;i++)System.Threading.Thread.Sleep(10);
            return GetForegroundWindow()==window;
        } finally {
            SetWindowPos(window,new IntPtr(-2),0,0,0,0,0x13);
        }
    }
    public static IntPtr Find(int pid,string title) {
        IntPtr result=IntPtr.Zero;
        EnumWindows((h,a)=>{int found; GetWindowThreadProcessId(h,out found);if(found!=pid)return true;
            var text=new StringBuilder(300);GetWindowText(h,text,text.Capacity);
            if(text.ToString()!=title || GetProp(h,"VoiceReview.Sidebar.Window")==IntPtr.Zero)return true;
            result=h;return false;},IntPtr.Zero);
        return result;
    }
}
'@
$null=[VoiceReviewFixture]::SetProcessDPIAware()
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
    $script:expectedElement=$Match
    for($i=0;$i -lt 30;$i++){
        if($script:voice.HasExited){throw "Sidebar exited with code $($script:voice.ExitCode) before [$Match]"}
        if(![VoiceReviewFixture]::IsWindowVisible($script:window) -and $doc -and $nativeWord -and
           [VoiceReviewFixture]::ShowsFile([intptr]$nativeWord,[IO.Path]::GetFileNameWithoutExtension($file))) {
            [void][VoiceReviewFixture]::SetForegroundWindow([intptr]$nativeWord)
            $null=[VoiceReviewFixture]::ShowWindow($script:window,4)
            $script:root=[Windows.Automation.AutomationElement]::FromHandle($script:window)
        }
        try {$el=Element $Match $Type $Enabled}
        catch [System.Windows.Automation.ElementNotAvailableException] {
            $script:root=[Windows.Automation.AutomationElement]::FromHandle($script:window)
            $el=$null
        }
        if($el){return $el}
        Start-Sleep -Milliseconds 100
    }
    $seen=$script:root.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)
    $labels=@($seen | ForEach-Object {$_.Current.Name} | Where-Object {$_})
    throw "Missing [$Match $Type]. Visible=$([VoiceReviewFixture]::IsWindowVisible($script:window)), foreground=$([VoiceReviewFixture]::GetForegroundWindow()), expected=$nativeWord. Sidebar: $($labels -join ' / ')"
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
import json, os, sqlite3, sys
from pathlib import Path
db, mode, path = sys.argv[1:]
with sqlite3.connect(Path(db).as_uri() + "?mode=ro", uri=True) as connection:
    notes = connection.execute("select kind, first, last, location,quote,correction,interrupted from note order by rowid").fetchall()
    recordings = connection.execute("select closed,samples,document from recording").fetchall()
    if mode=="vscode":
        assert len(notes)==3 and len(recordings)==2, (notes,recordings)
        solo,full,nested=notes
        assert solo[0]=="clip" and full[0]=="full" and nested[0]=="clip", notes
        assert 0==solo[1]<solo[2] and 0==full[1]<nested[1]<nested[2]<full[2], notes
        for n in solo,nested:
            assert len(n[4])==133 and n[3]=="2,1 – 2,134" and n[6]==0,n
        assert all(r[0] and os.path.normcase(os.path.normpath(r[2]))==os.path.normcase(path) for r in recordings)
        print("PASS real VS Code sidebar: one click, 133 characters, standalone then nested in global,",[(n[1],n[2]) for n in notes])
        sys.exit(0)
    if mode=="standalone":
        assert len(notes)==len(recordings)==1, (notes,recordings)
        note,rec=notes[0],recordings[0]
        assert rec[0]==1 and rec[1]>=note[2]>0 and note[0]=="clip" and note[1]==0, (note,rec)
        assert note[4]=="repeat" and "13" in note[3] and not note[6], note
        print("PASS standalone: one selection click, second occurrence, no global note,",note[2],"samples")
        sys.exit(0)
    if mode=="overlap":
        assert len(notes)==4 and len(recordings)==2, (notes,recordings)
        _,outer,global1,global2=notes
        assert outer[0]=="clip" and [global1[0],global2[0]]==["full","full"], notes
        assert outer[1]==0 and 0<global1[1]<global1[2]<global2[1]<global2[2]<outer[2], notes
        assert recordings[1][0]==1 and recordings[1][1]>=outer[2], recordings
        print("PASS one uninterrupted clip with two independently toggled global intervals",[(n[1],n[2]) for n in notes[1:]])
        sys.exit(0)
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
        assert not playback.exists(), "streaming playback created a full temporary WAV"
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
    if(![VoiceReviewFixture]::FocusFixture($script:window)){throw 'Cannot focus isolated history sidebar'}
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
    if($VSCode) {
        $prefix='VoiceCode-'+$id+'-sidebar.md'
        $file=Join-Path $fixtureDir $prefix
        $sentence=('一二三四五六七八九十'*13)+'甲乙丙'
        [IO.File]::WriteAllText($file,$sentence+"`r`n"+$sentence,[Text.UTF8Encoding]::new($false))
        $codeExe=Join-Path (Split-Path (Split-Path (Get-Command code.cmd).Source -Parent) -Parent) 'Code.exe'
        $existing=[VoiceReviewFixture]::ExistingWindows()
        $null=Start-Process -FilePath $codeExe -ArgumentList @('--new-window',('"'+$file+'"')) -WindowStyle Hidden
        $CodeWindow=0
        for($i=0;$i -lt 100;$i++){
            $found=& $Probe --window $prefix
            if($LASTEXITCODE -eq 0 -and !$existing.Contains([long]$found)){$CodeWindow=[long]$found;break}
            Start-Sleep -Milliseconds 150
        }
        if(!$CodeWindow -or (Get-Process -Id ([VoiceReviewFixture]::Owner([intptr]$CodeWindow))).Name -ne 'Code'){
            throw 'VS Code did not open the fixture in a new window'
        }
        $null=[VoiceReviewFixture]::ShowWindow([intptr]$CodeWindow,9)
        $null=[VoiceReviewFixture]::SetWindowPos([intptr]$CodeWindow,[intptr]::Zero,40,45,850,650,20)
        Launch $true
        for($attempt=0;$attempt -lt 25;$attempt++){
            if([VoiceReviewFixture]::FocusFixture([intptr]$CodeWindow)){break}
            Start-Sleep -Milliseconds 100
        }
        if([VoiceReviewFixture]::GetForegroundWindow() -ne [intptr]$CodeWindow){throw ('Cannot focus fixture document. '+[VoiceReviewFixture]::FocusState([intptr]$CodeWindow))}
        $start=(Wait-Element '开始选区批注' 'Button' $true).GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern)
        if([VoiceReviewFixture]::GetForegroundWindow() -ne [intptr]$CodeWindow){throw 'Fixture document lost focus'}
        [Windows.Forms.SendKeys]::SendWait('^1')
        Start-Sleep -Milliseconds 150
        [Windows.Forms.SendKeys]::SendWait('^{END}')
        [Windows.Forms.SendKeys]::SendWait('^l')
        [Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
        $ErrorActionPreference='Continue'
        for($attempt=0;$attempt -lt 45;$attempt++){
            $read=@(& $Probe $CodeWindow 2>&1)
            if($LASTEXITCODE -eq 0){break}
            Start-Sleep -Milliseconds 300
        }
        $ErrorActionPreference='Stop'
        if($LASTEXITCODE -ne 0 -or $read.Count -lt 5 -or $read[2] -ne '2,1 – 2,134' -or $read[4] -ne $sentence){
            throw "Expected the second 133-character line, actual position $($read[2])"
        }
        Write-Output 'Selected and read the second identical 133-character line from the live VS Code window'
        [VoiceReviewFixture]::LimitMicrophone($script:window)
        $start.Invoke()
        $null=Wait-Element '正在录制这条批注'
        Start-Sleep -Milliseconds 450
        Press '结束这条批注'
        $null=Wait-Element '已保存批注'
        Press '开始全局录音'
        $null=Wait-Element '结束全局录音' 'Button'
        Start-Sleep -Milliseconds 300
        Press '开始选区批注'
        $null=Wait-Element '正在录制这条批注'
        Start-Sleep -Milliseconds 450
        Press '结束这条批注'
        $null=Wait-Element '*全局录音继续*'
        Start-Sleep -Milliseconds 300
        Press '结束全局录音'
        $null=Wait-Element '录音已保存'
        [VoiceReviewFixture]::ClearLimit()
        Read-Database 'vscode'
        return
    }
    if($ReplacementOnly){
        $seed=Join-Path (Split-Path $appExe -Parent) 'store_test.exe'
        & $seed --seed-replacement-ui $project
        if($LASTEXITCODE){throw 'Fresh local replacement fixture could not be created'}
        Verify-Replacement
        return
    }
    $preexisting=@(Get-Process WINWORD -ErrorAction SilentlyContinue | ForEach-Object {$_.Id})
    & "$PSScriptRoot/write-word-fixture.ps1" -File $file -Text 'repeat alpha repeat beta'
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
    if($SingleClick) {
        # Click before the debounced preview has read the new selection.
        $target=[intptr]$doc.ActiveWindow.Hwnd
        if(![VoiceReviewFixture]::FocusFixture($target)){throw ('Cannot focus the Word fixture: '+[VoiceReviewFixture]::FocusState($target))}
        $doc.Range(0,0).Select()
        $null=Wait-Element '*请选择原文*'
        $start=(Wait-Element '开始选区批注' 'Button' $true).GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern)
        [VoiceReviewFixture]::LimitMicrophone($script:window)
        $doc.Range(13,19).Select()
        $start.Invoke()
        $null=Wait-Element '正在录制这条批注'
        Start-Sleep -Milliseconds 650
        Press '结束这条批注'
        $null=Wait-Element '已保存批注'
        [VoiceReviewFixture]::ClearLimit()
        Read-Database 'standalone'
        [VoiceReviewFixture]::LimitMicrophone($script:window)
        Press '开始选区批注'
        $null=Wait-Element '正在录制这条批注'
        foreach($part in 1,2){
            Start-Sleep -Milliseconds 250
            if($part -eq 1){
                Press '开始全局录音'
            }else{
                if(![VoiceReviewFixture]::FocusFixture($target)){throw 'Cannot focus the isolated Word document'}
                [Windows.Forms.SendKeys]::SendWait('^%g')
            }
            $null=Wait-Element '结束全局录音' 'Button'
            Start-Sleep -Milliseconds 350
            if($part -eq 1){
                Press '结束全局录音'
            }else{
                if(![VoiceReviewFixture]::FocusFixture($target)){throw 'Word fixture lost foreground'}
                Start-Sleep -Milliseconds 120
                if([VoiceReviewFixture]::GetForegroundWindow() -ne $target){throw 'Word fixture lost focus before the stop key'}
                [Windows.Forms.SendKeys]::SendWait('^%g')
            }
            $null=Wait-Element '*选区批注继续*'
        }
        Start-Sleep -Milliseconds 300
        Press '结束这条批注'
        $null=Wait-Element '已保存批注'
        [VoiceReviewFixture]::ClearLimit()
        Read-Database 'overlap'
        Stop-FixtureApp
        return
    }
    if(![VoiceReviewFixture]::FocusFixture([intptr]$doc.ActiveWindow.Hwnd)){throw 'Cannot focus the isolated Word document'}
    $doc.Range(13,19).Select()
    $null=Wait-Element '*13*repeat*'
    [VoiceReviewFixture]::LimitMicrophone($script:window)
    Press '开始全局录音'
    $null=Wait-Element '结束全局录音' 'Button'
    Start-Sleep -Milliseconds 550
    $doc.Range(13,19).Select()
    if($doc.ActiveWindow.Selection.Start -ne 13 -or $doc.ActiveWindow.Selection.End -ne 19){
        throw 'The Word fixture selection changed before capture'
    }
    Press '开始选区批注'
    $null=Wait-Element '正在录制这条批注'
    Start-Sleep -Milliseconds 950
    Press '结束这条批注'
    $null=Wait-Element '*全局录音继续*'
    Read-Database 'ongoing'
    Press '回听'
    $null=Wait-Element '正在回听*'
    Press '暂停'
    $null=Wait-Element '回听进度' 'Slider' $true
    Press '继续'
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
    'PASS real sidebar: global and clip, continuous global capture, streamed playback, revision and clean restart'
    if($CheckReplacement) {
        $discard=0;$doc.Close([ref]$discard);$doc=$null;$word.Quit([ref]$discard);$word=$null
        # Preserve identical bytes at the original path, but create a genuinely new file.
        [IO.File]::Move($file,$file+'.original')
        [IO.File]::Copy($file+'.original',$file)
        Verify-Replacement
    }
} catch {
    $exitCode=if($script:voice -and $script:voice.HasExited){$script:voice.ExitCode}else{'running'}
    [Console]::Error.WriteLine("Fixture failure waiting for [$script:expectedElement], process $exitCode. " + $_.Exception.Message)
    throw
} finally {
    [VoiceReviewFixture]::ClearLimit()
    try {Stop-FixtureApp} finally {
        $discard=0
        if($doc){$doc.Close([ref]$discard)}
        if($word){$word.Quit([ref]$discard)}
        if($VSCode -and $CodeWindow -and !$existing.Contains($CodeWindow) -and
           [VoiceReviewFixture]::ShowsFile([intptr]$CodeWindow,$prefix)){
            $null=[VoiceReviewFixture]::PostMessage([intptr]$CodeWindow,16,[intptr]::Zero,[intptr]::Zero)
        }
        $resolved=[IO.Path]::GetFullPath($fixtureDir)
        if([IO.Path]::GetDirectoryName($resolved) -eq $tempBase -and [IO.Path]::GetFileName($resolved) -eq ('VoiceReviewApp-'+$id) -and
           (Test-Path -LiteralPath $marker) -and [IO.File]::ReadAllText($marker) -eq $id){
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
}
