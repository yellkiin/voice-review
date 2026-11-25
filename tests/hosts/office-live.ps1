param([Parameter(Mandatory)][string]$Probe,[ValidateSet('Word','Excel','PowerPoint','VisualStudio')][string]$HostName)
$ErrorActionPreference='Stop'
[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
$dir = Join-Path ([IO.Path]::GetTempPath()) ('VoiceHost-'+[guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $dir
$exe = @{Word='WINWORD';Excel='EXCEL';PowerPoint='POWERPNT';VisualStudio='devenv'}[$HostName]
if (Get-Process $exe -ErrorAction SilentlyContinue) { throw "Existing $exe instance. Live fixture skipped." }
function Check($window,$file,$where,$excerpt) {
    if(!$window) {throw "Host fixture did not expose HWND ($HostName)"}
    $lines = @(& $Probe $window 2>&1)
    if($LASTEXITCODE -ne 0 -or $lines.Length -lt 5) {throw "Capture failed ($LASTEXITCODE, HWND=$window): $lines"}
    if($lines[0] -ne $file -or $lines[2] -notlike "*$where*" -or ($lines[4..($lines.Length-1)] -join ' ') -notlike "*$excerpt*") {throw "Unexpected selection: $lines"}
    $result = @(& $Probe $window 'unrelated-token')
    if ($result[0] -ne 'unverified') {throw "Unverified target incorrectly navigated"}
    Write-Output "PASS $HostName $where [$excerpt]"
}
function Check-Document($window,$expected) {
    $actual=& $Probe $window document
    if ($LASTEXITCODE -ne 0 -or $actual -ne $expected) {throw "Expected active document $expected, received $actual"}
    "PASS $HostName document identity independent of selection"
}
$app=$null
$doc=$null
try {
    switch ($HostName) {
        Word {
            $app = New-Object -ComObject Word.Application
            $app.Visible=$true
            $doc=$app.Documents.Add()
            $doc.Content.Text='repeat alpha repeat beta'
            $file=Join-Path $dir 'fixture.docx'
            $doc.SaveAs2($file)
            $doc.Range(13,19).Select()
            Check $app.ActiveWindow.Hwnd $file '13' 'repeat'
            $doc.Range(0,6).Select()
            Check $app.ActiveWindow.Hwnd $file '0' 'repeat'
            $doc.Range(7,12).Select()
            Check $app.ActiveWindow.Hwnd $file '7' 'alpha'
            $doc.Range(7,7).Select()
            Check-Document $app.ActiveWindow.Hwnd $file
            $null=& $Probe $app.ActiveWindow.Hwnd 2>$null
            if ($LASTEXITCODE -eq 0) {throw 'Empty selection accepted'}
            'PASS Word empty selection refused'
            $originalWindow=$app.ActiveWindow.Hwnd
            $doc.Range(13,19).Select()
            $secondFolder=Join-Path $dir 'second'
            $null=New-Item -ItemType Directory -Path $secondFolder
            $other=$app.Documents.Add()
            try {
                $other.Content.Text='zzzzzz identical name'
                $otherFile=Join-Path $secondFolder 'fixture.docx'
                $other.SaveAs2($otherFile)
                $other.Range(0,6).Select()
                Check-Document $originalWindow $file
                Check $app.ActiveWindow.Hwnd $otherFile '0' 'zzzzzz'
                # An inactive host may refuse, but must never borrow the front document.
                $ErrorActionPreference='Continue'
                $background=@(& $Probe $originalWindow 2>&1)
                $ErrorActionPreference='Stop'
                if($LASTEXITCODE -eq 0 -and ($background[0] -ne $file -or $background[4] -ne 'repeat')) {throw 'Wrong same-name Word window'}
                'PASS Word simultaneous same-name documents'
            } finally { $other.Close($false) }
        }
        Excel {
            $app = New-Object -ComObject Excel.Application
            $app.Visible=$true
            $doc=$app.Workbooks.Add()
            $sheet=$doc.Worksheets(1)
            $sheet.Range('A1').Value2='same'
            $sheet.Range('C4').Value2='same'
            $sheet.Range('D5').Value2='last'
            $file=Join-Path $dir 'fixture.xlsx'
            $doc.SaveAs($file)
            foreach($address in 'A1','C4','C4:D5') {
                $sheet.Range($address).Select()
                $expected=$sheet.Range($address).Address()
                Check $app.ActiveWindow.Hwnd $file $expected 'same'
            }
            $app.Union($sheet.Range('A1'),$sheet.Range('C4')).Select()
            Check-Document $app.ActiveWindow.Hwnd $file
            $ErrorActionPreference='Continue'
            $null=& $Probe $app.ActiveWindow.Hwnd 2>$null
            $ErrorActionPreference='Stop'
            if($LASTEXITCODE -eq 0) {throw 'Disjoint cells accepted'}
            'PASS Excel disjoint selection refused'
        }
        PowerPoint {
            $app=New-Object -ComObject PowerPoint.Application
            $app.Visible=-1
            $doc=$app.Presentations.Add()
            $slide=$doc.Slides.Add(1,12)
            $shape=$slide.Shapes.AddTextbox(1,50,50,400,100)
            $shape.TextFrame.TextRange.Text='repeat alpha repeat beta'
            $file=Join-Path $dir 'fixture.pptx'
            $doc.SaveAs($file)
            $slide.Select()
            $window=(Get-Process POWERPNT).MainWindowHandle.ToInt64()
            Check-Document $window $file
            $shape.TextFrame.TextRange.Characters(14,6).Select()
            Check $window $file '14' 'repeat'
            $shape.TextFrame.TextRange.Characters(1,6).Select()
            Check $window $file '1' 'repeat'
            $shape.Select()
            Check $window $file 'ID' 'repeat'
            $app.ActiveWindow.ViewType=7
            $slide.Select()
            if($app.ActiveWindow.Selection.Type -ne 1){throw 'PowerPoint fixture did not select the slide'}
            Check $window $file 'ID' ([string]$slide.SlideID)
        }
        VisualStudio {
            $app=New-Object -ComObject VisualStudio.DTE.10.0
            $app.MainWindow.Visible=$true
            $file=Join-Path $dir 'fixture.cpp'
            $rows=@('repeat alpha repeat')+@(1..240 | ForEach-Object {"// filler $_"})
            [IO.File]::WriteAllLines($file,$rows)
            $null=$app.ItemOperations.OpenFile($file)
            $sel=$app.ActiveDocument.Selection
            $sel.MoveToLineAndOffset(1,1,$false)
            Check-Document (Get-Process devenv).MainWindowHandle.ToInt64() $file
            foreach ($col in 14,1,8) {
                $sel.MoveToLineAndOffset(1,$col,$false)
                $sel.MoveToLineAndOffset(1,($col+5),$true)
                Check (Get-Process devenv).MainWindowHandle.ToInt64() $file "1,$col" @{'14'='repea';'1'='repea';'8'='alpha'}[[string]$col]
            }
            $window=(Get-Process devenv).MainWindowHandle.ToInt64()
            $sel.MoveToLineAndOffset(1,14,$false)
            $sel.MoveToLineAndOffset(1,20,$true)
            $anchor=@(& $Probe $window)
            if($anchor[3] -notlike 'src2.v.*'){throw 'Missing saved native Visual Studio anchor'}
            $original=(Get-FileHash -LiteralPath $file).Hash
            $app.ActiveDocument.Close(2)
            $null=$app.ItemOperations.OpenFile($file)
            $sel=$app.ActiveDocument.Selection
            $sel.MoveToLineAndOffset(1,1,$false)
            $sel.MoveToLineAndOffset(1,7,$true)
            if((& $Probe --locate-source $window $file $anchor[3] $anchor[4]) -ne 'selected' -or $sel.TopPoint.LineCharOffset -ne 14){throw 'Second duplicate not selected'}
            if((Get-FileHash -LiteralPath $file).Hash -ne $original -or !$app.ActiveDocument.Saved){throw 'Location changed the saved file'}
            $point=$sel.TopPoint.CreateEditPoint()
            $point.MoveToLineAndOffset(180,1)
            $null=$point.TryToShow(0)
            if($sel.TextPane.StartPoint.Line -lt 60 -or $sel.TopPoint.Line -ne 1){throw 'Fixture did not scroll the selection offscreen'}
            $below=$sel.TextPane.StartPoint.Line
            $point.MoveToLineAndOffset(90,1)
            $null=$point.TryToShow(0)
            if($sel.TextPane.StartPoint.Line -ge $below -or $sel.TextPane.StartPoint.Line -le 1 -or $sel.Text -ne 'repeat'){throw 'Reverse scroll lost the original or failed to move'}
            if((& $Probe --locate-source $window $file $anchor[3] $anchor[4]) -ne 'selected' -or $sel.TextPane.StartPoint.Line -ne 1 -or $sel.TopPoint.LineCharOffset -ne 14){throw 'Offscreen original not brought back into the viewport'}
            'PASS Visual Studio selection through forward and reverse scrolling; located second duplicate back in view'
            $sel.MoveToLineAndOffset(1,3,$false)
            $sel.Mode=1
            $sel.MoveToLineAndOffset(3,6,$true)
            if(!$sel.Mode -or $sel.IsEmpty){throw 'Fixture did not create a rectangular selection'}
            $previous=$ErrorActionPreference
            $ErrorActionPreference='Continue'
            $null=& $Probe $window 2>&1
            $captureCode=$LASTEXITCODE
            $ErrorActionPreference=$previous
            $sel.Collapse()
            $sel.Mode=0
            if(!$captureCode){throw 'Rectangular selection incorrectly captured as a continuous span'}
            'PASS Visual Studio rejects rectangular selections'
            $sel.MoveToLineAndOffset(1,1,$false)
            $sel.Insert('changed ')
            $sel.MoveToLineAndOffset(1,1,$false)
            if((& $Probe --locate-source $window $file $anchor[3] $anchor[4]) -ne 'unverified' -or $sel.TopPoint.LineCharOffset -ne 1){throw 'Dirty source moved the caret'}
            $app.ActiveDocument.Save()
            if((& $Probe --locate-source $window $file $anchor[3] $anchor[4]) -ne 'unverified'){throw 'Changed saved file accepted stale coordinates'}
            'PASS Visual Studio native duplicate navigation after reopen, source hash, dirty and changed-file refusal'
        }
    }
} finally {
    if ($doc) {
        if ($HostName -eq 'PowerPoint') {$doc.Close()} else {$doc.Close($false)}
    }
    if ($app) {$app.Quit()}
}
