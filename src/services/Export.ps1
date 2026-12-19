function New-ReportLine([string]$Style, [string]$Text, [string]$Link='') {
    [pscustomobject]@{Style=$Style; Text=$Text; Link=$Link}
}

function Format-SampleTime([long]$Sample) {
    $ms = [long][Math]::Floor($Sample / 16)
    $hours = [long][Math]::Floor($ms/3600000)
    $minutes = [long][Math]::Floor($ms/60000) % 60
    $seconds = [long][Math]::Floor($ms/1000) % 60
    return ('{0:D2}:{1:D2}:{2:D2}.{3:D3}' -f $hours,$minutes,$seconds,($ms%1000))
}

function Copy-ReportAudio($Entry,[long]$First,[long]$Last,[string]$Stage,[int]$Index) {
    if ($null -ne $Entry.volumes) { $parts=@($Entry.volumes) }
    else { $parts=@(@{wave=$Entry.wave;first_sample=$First;end_sample=$Last}) }
    $next=$First
    $number=0
    foreach ($part in $parts) {
        $number++
        $begin=[long]$part.first_sample
        $end=[long]$part.end_sample
        if ($null -eq $part.first_sample -or $begin -ne $next -or $end -le $begin -or $end -gt $Last) {
            throw "第 $Index 条录音分卷存在缺口、重叠或越界。"
        }
        $name='{0}-{1:D4}' -f $Entry.kind,$Index
        if ($parts.Count -gt 1) { $name+='-vol{0:D3}' -f $number }
        $relative='audio/'+$name+'.wav'
        $destination=Join-Path $Stage $relative
        [IO.File]::Copy([string]$part.wave,$destination)
        $audio=[VoiceReview.ReviewAudio]::new($destination)
        try { if ($audio.Samples -ne $end-$begin) { throw "第 $Index 条录音第 $number 卷样本数与区间不符。" } }
        finally { $audio.Dispose() }
        [pscustomobject]@{First=$begin;Last=$end;Number=$number;Relative=$relative}
        $next=$end
    }
    if ($next -ne $Last) { throw "第 $Index 条录音缺少覆盖到终点的分卷。" }
}

function Get-AudioLinks($Volumes,[long]$First,[long]$Last,[string]$Label) {
    foreach ($part in $Volumes) {
        $begin=[Math]::Max($First,[long]$part.First)
        $end=[Math]::Min($Last,[long]$part.Last)
        if ($end -le $begin) { continue }
        $inStart=$begin-$part.First
        $inEnd=$end-$part.First
        New-ReportLine Normal ('{0} · 第 {1} 卷　卷内 {2} – {3}　[{4}, {5}) 样本' -f $Label,$part.Number,(Format-SampleTime $inStart),(Format-SampleTime $inEnd),$inStart,$inEnd)
        New-ReportLine Link ('播放录音　'+$part.Relative) $part.Relative
    }
}

function Get-ReportLines($Items, [string]$Stage, [bool]$LocalLinks=$false) {
    New-ReportLine Title '语音批注报告'
    $index = 0
    $sessions = @{}
    if (@($Items | Where-Object {$_.kind -notin 'full','clip'}).Count) { throw '无法识别录音类型。' }
    foreach ($kind in 'full','clip') {
        $group = @($Items | Where-Object {$_.kind -eq $kind})
        if (!$group.Count) { continue }
        if ($kind -eq 'full') { New-ReportLine Heading1 '全局意见' }
        else { New-ReportLine Heading1 '局部意见' }
        foreach ($entry in $group) {
            $index++
            $first = [long]$entry.start_sample
            $last = [long]$entry.end_sample
            $textOnly=$entry.audio_unavailable -eq $true
            if ($null -eq $entry.start_sample -or $null -eq $entry.end_sample -or $first -lt 0 -or
                $last -lt $first -or ($textOnly -ne ($last -eq $first))) { throw '录音区间无效。' }
            $session=$null
            $recording=[string]$entry.recording_id
            if (!$LocalLinks -and !$textOnly -and $kind -eq 'clip' -and $recording -and $sessions.ContainsKey($recording)) {
                foreach ($candidate in $sessions[$recording]) {
                    if ($first -ge $candidate.First -and $last -le $candidate.Last) { $session=$candidate; break }
                }
            }
            $own=@()
            if (!$LocalLinks -and !$textOnly -and (!$session -or $null -eq $entry.keep_clip_file -or $entry.keep_clip_file)) {
                $own=@(Copy-ReportAudio $entry $first $last $Stage $index)
            }
            if (!$LocalLinks -and !$textOnly -and $recording -and $kind -eq 'full') {
                if (!$sessions.ContainsKey($recording)) { $sessions[$recording]=[Collections.Generic.List[object]]::new() }
                $sessions[$recording].Add([pscustomobject]@{First=$first;Last=$last;Volumes=$own})
            }
            New-ReportLine Heading2 ([string]$entry.document)
            if ($entry.host) { New-ReportLine Normal ('宿主　' + $entry.host) }
            if ($entry.location) { New-ReportLine Normal ('原文位置　' + $entry.location) }
            if ($entry.state) { New-ReportLine Normal ('定位状态　' + $entry.state) }
            if ($textOnly) { New-ReportLine Normal '音频不可用，保留原文与文字批注。' }
            else { New-ReportLine Normal ('录音区间　{0} – {1}　[{2}, {3}) 样本' -f (Format-SampleTime $first),(Format-SampleTime $last),$first,$last) }
            if ($entry.quote) {
                New-ReportLine Label '选中时的原文'
                New-ReportLine Normal ([string]$entry.quote)
            }
            New-ReportLine Label '机器原稿'
            if ([string]::IsNullOrWhiteSpace($entry.raw)) { New-ReportLine Normal '暂无转写' }
            else { New-ReportLine Normal ([string]$entry.raw) }
            New-ReportLine Label '人工校对'
            if ($null -eq $entry.correction) { New-ReportLine Normal '尚未修订' }
            elseif ($entry.correction -eq '') { New-ReportLine Normal '（修订稿为空）' }
            else { New-ReportLine Normal ([string]$entry.correction) }
            if ($LocalLinks -and !$textOnly) {
                if ($entry.local_link) {
                    New-ReportLine Link '在本机回听这条录音' ([string]$entry.local_link)
                    New-ReportLine Normal ('原声目录　' + $entry.audio_directory)
                } else {
                    New-ReportLine Normal '本机原声缺失或不完整，保留文字与录音区间。'
                }
            }
            if ($session) { Get-AudioLinks $session.Volumes $first $last '全局录音' }
            if ($own.Count) {
                $label=if($kind -eq 'full'){'全局录音'}else{'批注片段'}
                Get-AudioLinks $own $first $last $label
            }
        }
    }
}

function ConvertTo-ReportMarkdown($Lines) {
    $builder = [Text.StringBuilder]::new()
    $prefix = @{Title='# ';Heading1='## ';Heading2='### ';Label='**'; Normal=''}
    foreach ($p in $Lines) {
        if ($p.Link) { [void]$builder.AppendLine(('[' + $p.Text + '](' + $p.Link + ')')) }
        else {
            $s = [Net.WebUtility]::HtmlEncode($p.Text)
            $s = [regex]::Replace($s,'([\\!#*+.\-_\[\]\(\)~|{}' + [char]96 + '])','\$1')
            $s = [regex]::Replace($s,'\r\n|\r|\n', "  " + [Environment]::NewLine)
            $end = if ($p.Style -eq 'Label') { '**' } else { '' }
            [void]$builder.AppendLine(($prefix[$p.Style] + $s + $end))
        }
        [void]$builder.AppendLine()
    }
    return $builder.ToString()
}

function Escape-ReportXml([string]$Value) {
    return [Security.SecurityElement]::Escape([regex]::Replace($Value,'[\x00-\x08\x0b\x0c\x0e-\x1f\ufffe\uffff]',''))
}

function Add-ZipText($Archive, [string]$Name, [string]$Content) {
    $entry = $Archive.CreateEntry($Name)
    $writer = [IO.StreamWriter]::new($entry.Open(),[Text.UTF8Encoding]::new($false))
    try { $writer.Write($Content) } finally { $writer.Dispose() }
}

function Write-ReportDocx($Lines, [string]$Path) {
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::Open($Path, [IO.Compression.ZipArchiveMode]::Create)
    try {
        $relBase = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships'
        $mainNs = 'http://schemas.openxmlformats.org/wordprocessingml/2006/main'
        $packageNs = 'http://schemas.openxmlformats.org/package/2006/relationships'
        Add-ZipText $archive '[Content_Types].xml' '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/><Override PartName="/word/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml"/><Override PartName="/word/settings.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml"/></Types>'
        Add-ZipText $archive '_rels/.rels' ('<Relationships xmlns="{0}"><Relationship Id="rId1" Type="{1}/officeDocument" Target="word/document.xml"/></Relationships>' -f $packageNs,$relBase)
        $styles = [Text.StringBuilder]::new()
        [void]$styles.Append(('<w:styles xmlns:w="{0}"><w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii="Calibri" w:eastAsia="Microsoft YaHei"/><w:sz w:val="22"/></w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after="100"/></w:pPr></w:pPrDefault></w:docDefaults>' -f $mainNs))
        foreach ($definition in @(@('Title',40,'182F48'),@('Heading1',32,'214F75'),@('Heading2',26,'182F48'),@('Label',22,'425469'))) {
            [void]$styles.Append(('<w:style w:type="paragraph" w:styleId="{0}"><w:name w:val="{0}"/><w:pPr><w:keepNext/><w:spacing w:before="180" w:after="80"/></w:pPr><w:rPr><w:b/><w:color w:val="{2}"/><w:sz w:val="{1}"/></w:rPr></w:style>' -f $definition[0],$definition[1],$definition[2]))
        }
        Add-ZipText $archive 'word/styles.xml' ($styles.ToString() + '</w:styles>')
        Add-ZipText $archive 'word/settings.xml' ('<w:settings xmlns:w="{0}"><w:compat><w:compatSetting w:name="compatibilityMode" w:uri="http://schemas.microsoft.com/office/word" w:val="15"/></w:compat></w:settings>' -f $mainNs)
        $document = [Text.StringBuilder]::new()
        $rels = [Text.StringBuilder]::new()
        [void]$document.Append(('<w:document xmlns:w="{0}" xmlns:r="{1}"><w:body>' -f $mainNs,$relBase))
        [void]$rels.Append(('<Relationships xmlns="{0}"><Relationship Id="styles" Type="{1}/styles" Target="styles.xml"/><Relationship Id="settings" Type="{1}/settings" Target="settings.xml"/>' -f $packageNs,$relBase))
        $n=0
        foreach ($p in $Lines) {
            [void]$document.Append('<w:p>')
            if ($p.Link) {
                $n++
                [void]$rels.Append(('<Relationship Id="audio{0}" Type="{1}/hyperlink" Target="{2}" TargetMode="External"/>' -f $n,$relBase,(Escape-ReportXml $p.Link)))
                [void]$document.Append(('<w:hyperlink r:id="audio{0}"><w:r><w:rPr><w:color w:val="245BCC"/><w:u w:val="single"/></w:rPr><w:t>{1}</w:t></w:r></w:hyperlink>' -f $n,(Escape-ReportXml $p.Text)))
            } else {
                if ($p.Style -ne 'Normal') { [void]$document.Append(('<w:pPr><w:pStyle w:val="{0}"/></w:pPr>' -f $p.Style)) }
                $linesText = @([regex]::Split([string]$p.Text,'\r\n|\r|\n') | ForEach-Object { '<w:t xml:space="preserve">' + (Escape-ReportXml $_) + '</w:t>' })
                [void]$document.Append(('<w:r>' + [string]::Join('<w:br/>',$linesText) + '</w:r>'))
            }
            [void]$document.Append('</w:p>')
        }
        Add-ZipText $archive 'word/document.xml' ($document.ToString() + '<w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1134" w:right="1134" w:bottom="1134" w:left="1134" w:header="720" w:footer="720" w:gutter="0"/></w:sectPr></w:body></w:document>')
        Add-ZipText $archive 'word/_rels/document.xml.rels' ($rels.ToString() + '</Relationships>')
    } finally { $archive.Dispose() }
}

function Export-Review($Options) {
    if ($Options.format -notin 'md','docx','both') { throw '请选择 Markdown、DOCX 或两种格式。' }
    if (@($Options.items).Count -eq 0 -or $null -eq $Options.items) { throw '没有可导出的录音。' }
    if (![IO.Path]::IsPathRooted($Options.directory)) { throw '导出目录必须为绝对路径。' }
    $dest = [IO.Path]::GetFullPath($Options.directory).TrimEnd('\','/')
    if (Test-Path -LiteralPath $dest) { throw '目标已存在，请选择一个新目录。' }
    $parent = [IO.Path]::GetDirectoryName($dest)
    $stage = Join-Path $parent ('.review.partial-' + [Guid]::NewGuid().ToString('N'))
    try {
        $links=$Options.local_links -eq $true
        [void][IO.Directory]::CreateDirectory($stage)
        if (!$links) { [void][IO.Directory]::CreateDirectory((Join-Path $stage 'audio')) }
        $lines = @(Get-ReportLines $Options.items $stage $links)
        if ($Options.format -in 'md','both') {
            [IO.File]::WriteAllText((Join-Path $stage 'review.md'),(ConvertTo-ReportMarkdown $lines),[Text.UTF8Encoding]::new($false))
        }
        if ($Options.format -in 'docx','both') { Write-ReportDocx $lines (Join-Path $stage 'review.docx') }
        [IO.Directory]::Move($stage,$dest)
    } finally {
        if ([IO.Directory]::Exists($stage) -and [IO.Path]::GetDirectoryName($stage) -eq $parent) { [IO.Directory]::Delete($stage,$true) }
    }
    return $dest
}
