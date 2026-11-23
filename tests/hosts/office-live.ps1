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
            [IO.File]::WriteAllText($file,'repeat alpha repeat')
            $null=$app.ItemOperations.OpenFile($file)
            $sel=$app.ActiveDocument.Selection
            foreach ($col in 14,1,8) {
                $sel.MoveToLineAndOffset(1,$col,$false)
                $sel.MoveToLineAndOffset(1,($col+5),$true)
                Check (Get-Process devenv).MainWindowHandle.ToInt64() $file "1,$col" @{'14'='repea';'1'='repea';'8'='alpha'}[[string]$col]
            }
        }
    }
} finally {
    if ($doc) {
        if ($HostName -eq 'PowerPoint') {$doc.Close()} else {$doc.Close($false)}
    }
    if ($app) {$app.Quit()}
}
