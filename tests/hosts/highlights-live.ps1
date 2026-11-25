param([Parameter(Mandatory)][string]$Probe,[ValidateSet('Word','Excel','PowerPoint')][string[]]$Hosts=@('Word','Excel','PowerPoint'))
$ErrorActionPreference='Stop'
[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
$tempRoot=(Get-Item -LiteralPath ([IO.Path]::GetTempPath())).FullName.TrimEnd('\')
$dir=Join-Path $tempRoot ('VoiceHighlight-'+[guid]::NewGuid().ToString('N'))
$null=New-Item -ItemType Directory -Path $dir
function SourceHash($file) {
    $stream=[IO.File]::Open($file,[IO.FileMode]::Open,[IO.FileAccess]::Read,([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
    try { (Get-FileHash -InputStream $stream).Hash } finally {$stream.Dispose()}
}
function ChangePackageMetadata($file) {
    $stamp=[IO.File]::GetLastWriteTimeUtc($file)
    $bytes=[IO.File]::ReadAllBytes($file)
    for($i=$bytes.Length-22;$i -ge 0;$i--){
        if([BitConverter]::ToUInt32($bytes,$i) -eq 0x06054b50){break}
    }
    if($i -lt 0){throw 'Fixture has no ZIP directory'}
    $directory=[BitConverter]::ToUInt32($bytes,$i+16)
    if([BitConverter]::ToUInt32($bytes,$directory) -ne 0x02014b50){throw 'Fixture has an invalid central directory'}
    # Change only the archive creator version. Text, file identity, byte count, and time stay identical.
    $bytes[$directory+4]=$bytes[$directory+4] -bxor 1
    [IO.File]::WriteAllBytes($file,$bytes)
    [IO.File]::SetLastWriteTimeUtc($file,$stamp)
}
try {
    foreach($name in $Hosts){
        $exe=@{Word='WINWORD';Excel='EXCEL';PowerPoint='POWERPNT'}[$name]
        if(Get-Process $exe -ErrorAction SilentlyContinue){throw "Existing $exe instance; close the isolated fixture before running."}
        $app=$doc=$null
        try {
            $app=New-Object -ComObject ($name+'.Application')
            $app.Visible=if($name -eq 'PowerPoint'){-1}else{$true}
            switch($name){
                Word {
                    $file=Join-Path $dir 'duplicate.docx'
                    & "$PSScriptRoot/write-word-fixture.ps1" -File $file -Text 'same       same'
                    $doc=$app.Documents.Open($file)
                    $selectFirst={ $doc.Range(0,4).Select() }
                    $selectSecond={ $doc.Range(11,15).Select() }
                    $change={ $doc.Range(0,4).Text='test' }
                    $win=$app.ActiveWindow.Hwnd
                }
                Excel {
                    $file=Join-Path $dir 'duplicate.xlsx'
                    $doc=$app.Workbooks.Add()
                    $sheet=$doc.Worksheets(1)
                    $otherSheet=$doc.Worksheets.Add()
                    $sheet.Activate()
                    $sheet.Range('A1').Value2='same'
                    $sheet.Range('C1').Value2='same'
                    $sheet.Rows.Item(30).RowHeight=300
                    $doc.SaveAs($file)
                    $selectFirst={ $sheet.Range('A1').Select() }
                    $selectSecond={ $sheet.Range('C1').Select() }
                    $change={ $sheet.Range('A1').Value2='test' }
                    $win=$app.ActiveWindow.Hwnd
                }
                PowerPoint {
                    $file=Join-Path $dir 'duplicate.pptx'
                    $doc=$app.Presentations.Add()
                    $slide=$doc.Slides.Add(1,12)
                    $otherSlide=$doc.Slides.Add(2,12)
                    $shape=$slide.Shapes.AddTextbox(1,50,50,400,100)
                    $shape.TextFrame.TextRange.Text='same       same'
                    $doc.SaveAs($file)
                    $slide.Select()
                    $selectFirst={ $shape.TextFrame.TextRange.Characters(1,4).Select() }
                    $selectSecond={ $shape.TextFrame.TextRange.Characters(12,4).Select() }
                    $change={ $shape.TextFrame.TextRange.Characters(1,4).Text='test' }
                    $win=(Get-Process $exe).MainWindowHandle.ToInt64()
                }
            }
            & $selectSecond
            $initialFileHash=SourceHash $file
            $saved=@(& $Probe $win)
            if($saved.Count -lt 5 -or !$saved[3]){throw "$name capture missing saved highlight receipt"}
            & $selectFirst
            $first=@(& $Probe $win)
            $rect1=@(& $Probe --rects $win $file $first[3] $first[2])
            $rect2=@(& $Probe --rects $win $file $saved[3] $saved[2])
            if (!$rect1.Count -or !$rect2.Count){throw "$name did not expose the two highlight rectangles"}
            $a=@($rect1[0].Split(' ')|ForEach-Object {[int]$_})
            $b=@($rect2[0].Split(' ')|ForEach-Object {[int]$_})
            if($a.Length -ne 4 -or $b.Length -ne 4 -or $b[0] -lt $a[2] -or $b[2] -le $b[0] -or $b[3] -le $b[1]){throw "$name duplicate highlighted at wrong position: $a / $b"}
            if($name -eq 'Excel'){
                $window=$app.ActiveWindow
                $sheet.Range('C30').Select()
                $tall=@(& $Probe $win)
                # Put the beginning of a 300-point cell near the bottom of the grid.
                $window.ScrollRow=1
                $visibleRows=$window.Panes.Item(1).VisibleRange.Rows.Count
                $window.ScrollRow=[Math]::Max(1,33-$visibleRows)
                $visible=$window.Panes.Item(1).VisibleRange
                if($visible.Row+$visible.Rows.Count-1 -ne 30){throw 'Tall cell fixture is not partly visible'}
                $clipped=@(& $Probe --rects $win $file $tall[3] $tall[2])
                if(!$clipped.Count){throw 'Visible portion of tall Excel cell lost its marker'}
                $rect=@($clipped[0].Split(' ')|ForEach-Object {[int]$_})
                $bottomCell=$window.RangeFromPoint($rect[0]+2,$rect[3]-2)
                if(!$bottomCell -or $bottomCell.Row -ne 30){throw "Tall Excel cell marker covers controls below the grid: $rect"}
                $window.ScrollRow=1
            }
            if($name -eq 'PowerPoint'){
                $window=$app.ActiveWindow
                $previousZoom=$window.View.Zoom
                $window.View.Zoom=240
                $window.ScrollIntoView(45,45,100,40,-1)
                for($step=0;$step -lt 80 -and $window.PointsToScreenPixelsY(80) -gt 125;$step++){
                    $window.SmallScroll(1,0,0,0)
                }
                if($window.View.Slide.SlideID -ne $slide.SlideID -or $window.PointsToScreenPixelsY(80) -gt 125){
                    throw 'PowerPoint fixture did not pan the note above the canvas'
                }
                if(@(& $Probe --rects $win $file $saved[3] $saved[2]).Count){throw 'Offscreen PowerPoint text still has a highlight in the ribbon area'}
                $window.View.Zoom=$previousZoom
            }
            if($name -eq 'Excel'){$otherSheet.Activate()}
            if($name -eq 'PowerPoint'){$otherSlide.Select()}
            if($name -ne 'Word' -and @(& $Probe --rects $win $file $saved[3] $saved[2]).Count){throw "$name marker appeared on another sheet or slide"}
            if((& $Probe --locate $win $file $saved[3] $saved[2]) -ne 'selected'){throw "$name could not restore second occurrence"}
            if(@(& $Probe $win)[2] -ne $saved[2]){throw "$name jumped to different occurrence"}
            if((& $Probe --paint $win $file $saved[3] $saved[2]) -ne 'painted, click-through, cleared'){throw "$name transparent highlight layer did not appear or clear"}
            if(!$doc.Saved){throw "$name highlight changed source"}
            & $change
            if(@(& $Probe --rects $win $file $saved[3] $saved[2]).Count){throw "$name stale marker survived source edit"}
            switch($name){
                Word {$doc.Close($false);$doc=$app.Documents.Open($file);$win=$app.ActiveWindow.Hwnd}
                Excel {$doc.Close($false);$doc=$app.Workbooks.Open($file);$win=$app.ActiveWindow.Hwnd}
                PowerPoint {$doc.Saved=-1;$doc.Close();$doc=$app.Presentations.Open($file);$win=(Get-Process $exe).MainWindowHandle.ToInt64()}
            }
            if((& $Probe --locate $win $file $saved[3] $saved[2]) -ne 'selected'){throw "$name did not restore location after closing and reopening original"}
            if((SourceHash $file) -ne $initialFileHash){throw "$name file bytes changed"}
            if($name -eq 'Word'){
                $doc.Close($false)
                ChangePackageMetadata $file
                $doc=$app.Documents.Open($file)
                $win=$app.ActiveWindow.Hwnd
                if((& $Probe --locate $win $file $saved[3] $saved[2]) -ne 'unverified'){throw 'Same-size Word package with original timestamp retained a stale mark'}
            }
            "PASS $name distinct rectangles [$a], [$b]; original location selected; click-through highlight shown and cleared; edit suppresses old marker; clean reopen restores it; source hash unchanged"
        } finally {
            if($doc){if($name -eq 'PowerPoint'){$doc.Saved=-1;$doc.Close()}else{$doc.Close($false)}}
            if($app){$app.Quit()}
        }
    }
} finally {
    $target=(Resolve-Path -LiteralPath $dir).Path
    if([IO.Path]::GetDirectoryName($target) -eq $tempRoot -and [IO.Path]::GetFileName($target) -match '^VoiceHighlight-[a-f0-9]{32}$'){
        Remove-Item -LiteralPath $target -Recurse -Force
    }
}
