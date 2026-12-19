param([Parameter(Mandatory)][int]$WindowId, [Parameter(Mandatory)][ValidateSet('open','ready','start','stop','restored')][string]$Action)
$ErrorActionPreference='Stop'
[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$label=switch($Action){open{'打开文件'} ready{'开始选区批注'} start{'开始选区批注'} stop{'结束这条批注'} restored{'*repeat*'}}
$type=if($Action -eq 'restored'){[Windows.Automation.ControlType]::ListItem}else{[Windows.Automation.ControlType]::Button}
$condition=[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty,$type)
$timer=[Diagnostics.Stopwatch]::StartNew()
while($timer.Elapsed.TotalSeconds -lt 8){
    $root=[Windows.Automation.AutomationElement]::FromHandle([intptr]$WindowId)
    foreach($el in $root.FindAll([Windows.Automation.TreeScope]::Descendants,$condition)){
        if($el.Current.Name -notlike $label -or !$el.Current.IsEnabled -or $el.Current.IsOffscreen){continue}
        if($Action -in 'open','start','stop') {$el.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()}
        return
    }
    Start-Sleep -Milliseconds 100
}
throw ("Missing "+$Action+"; controls: "+(($root.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)|ForEach-Object {if($_.Current.Name){'{0}({1}/{2})' -f $_.Current.Name,$_.Current.IsEnabled,$_.Current.IsOffscreen}}) -join ', '))
