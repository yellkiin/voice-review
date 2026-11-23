param([Parameter(Mandatory)][string]$Application,[string]$RuntimeDirectory)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class GuideFixtureWindow {
    private delegate bool Visit(IntPtr h, IntPtr arg);
    [DllImport("user32.dll")] private static extern bool EnumWindows(Visit fn, IntPtr arg);
    [DllImport("user32.dll")] private static extern int GetWindowThreadProcessId(IntPtr w, out int pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] private static extern int GetWindowText(IntPtr w,StringBuilder text,int size);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr w,int cmd);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr w,int msg,IntPtr wp,IntPtr lp);
    public static IntPtr Find(int pid,string title) {
        IntPtr result=IntPtr.Zero;
        EnumWindows((w,a)=>{
            int owner; GetWindowThreadProcessId(w,out owner);
            if(owner!=pid)return true;
            var text=new StringBuilder(180); GetWindowText(w,text,text.Capacity);
            if(text.ToString()!=title)return true;
            result=w; return false;
        },IntPtr.Zero);
        return result;
    }
}
'@
function Window([string]$Title) {
    for($i=0;$i -lt 60;$i++){
        $w=[GuideFixtureWindow]::Find($app.Id,$Title)
        if($w -ne [IntPtr]::Zero){
            [void][GuideFixtureWindow]::ShowWindow($w,4)
            return [Windows.Automation.AutomationElement]::FromHandle($w)
        }
        if($app.HasExited){throw "Application closed with code $($app.ExitCode)"}
        Start-Sleep -Milliseconds 100
    }
    throw "Missing fixture window: $Title"
}
function Control($Parent,[string]$Name){
    $match=[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty,$Name)
    for($i=0;$i -lt 30;$i++){
        $node=$Parent.FindFirst([Windows.Automation.TreeScope]::Descendants,$match)
        if($node){return $node}; Start-Sleep -Milliseconds 100
    }
    throw "Missing control: $Name"
}
function Click($Parent,[string]$Name){
    (Control $Parent $Name).GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
}
function Read-Page($Guide){
    (Control $Guide '教程内容').GetCurrentPattern([Windows.Automation.TextPattern]::Pattern).DocumentRange.GetText(-1)
}
function Check-Page($Guide,[string]$Expected){
    for($i=0;$i -lt 30;$i++){
        $visible=Read-Page $Guide
        if($visible.Contains($Expected)){return}
        Start-Sleep -Milliseconds 100
    }
    throw "Expected $Expected, got $visible"
}
$executable=(Resolve-Path -LiteralPath $Application).Path
$source=if($RuntimeDirectory){(Resolve-Path -LiteralPath $RuntimeDirectory).Path}else{Split-Path $executable -Parent}
$temp=[IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
$name='VoiceReview-Guide-'+[Guid]::NewGuid().ToString('N')
$fixture=Join-Path $temp $name
$bin=Join-Path $fixture 'program'
$app=$null
try {
    # Launch without a docs directory, external model, editor bridge or development SDK.
    [void][IO.Directory]::CreateDirectory($bin)
    Copy-Item -LiteralPath $executable -Destination $bin
    foreach($file in 'qt.conf','Qt6Core.dll','Qt6Gui.dll','Qt6Widgets.dll','Qt6Sql.dll',
        'libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll'){
        Copy-Item -LiteralPath (Join-Path $source $file) -Destination $bin
    }
    Copy-Item -LiteralPath (Join-Path $source 'plugins') -Destination (Join-Path $bin 'plugins') -Recurse
    $saved=@{Path=$env:Path;Plugins=$env:QT_PLUGIN_PATH;Platform=$env:QT_QPA_PLATFORM;PlatformPath=$env:QT_QPA_PLATFORM_PLUGIN_PATH}
    try {
        $env:Path="$env:SystemRoot\System32;$env:SystemRoot"
        $env:QT_PLUGIN_PATH=$null
        $env:QT_QPA_PLATFORM_PLUGIN_PATH=$null
        $env:QT_QPA_PLATFORM='windows'
        $app=Start-Process -FilePath (Join-Path $bin 'VoiceReview.exe') -WorkingDirectory $bin -ArgumentList @('--project',('"'+(Join-Path $fixture 'library')+'"')) -WindowStyle Hidden -PassThru
    }finally{
        $env:Path=$saved.Path; $env:QT_PLUGIN_PATH=$saved.Plugins
        $env:QT_QPA_PLATFORM=$saved.Platform; $env:QT_QPA_PLATFORM_PLUGIN_PATH=$saved.PlatformPath
    }
    $side=Window '语音批注'
    Click $side '帮助'
    $help=Window '使用帮助 · 语音批注'
    Check-Page $help '录下第一条批注'
    Click $help '下一步'
    Check-Page $help '打开文档和连接编辑器'
    (Control $help '搜索教程').GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).SetValue('WASAPI')
    Check-Page $help 'WASAPI'
    Click $help '关闭'
    Click $side '设置'
    $settings=Window '设置 · 语音批注'
    (Control $settings '语音转写').GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
    Click $settings '使用帮助'
    $help=Window '使用帮助 · 语音批注'
    Check-Page $help '转写和人工修订'
    Click $help '关闭'
    Click $settings '取消'
    'PASS portable Help, Next, offline search, settings tabs and contextual help without external docs'
}finally{
    if($app -and !$app.HasExited){
        $w=[GuideFixtureWindow]::Find($app.Id,'语音批注')
        if($w -ne [IntPtr]::Zero){[void][GuideFixtureWindow]::PostMessage($w,16,[IntPtr]::Zero,[IntPtr]::Zero)}
        if(!$app.WaitForExit(5000)){$app.Kill();[void]$app.WaitForExit(5000)}
    }
    $full=[IO.Path]::GetFullPath($fixture)
    if([IO.Path]::GetDirectoryName($full) -eq $temp -and [IO.Path]::GetFileName($full) -eq $name -and (Test-Path -LiteralPath $full)){
        Remove-Item -LiteralPath $full -Recurse -Force
    }
}
