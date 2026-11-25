param([Parameter(Mandatory)][string]$file, [Parameter(Mandatory)][string]$Text)
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive=[IO.Compression.ZipFile]::Open($file,[IO.Compression.ZipArchiveMode]::Create)
try {
    $parts=@{
        '[Content_Types].xml'='<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>'
        '_rels/.rels'='<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="doc" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/></Relationships>'
        'word/document.xml'=('<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body><w:p><w:r><w:t>' + [Security.SecurityElement]::Escape($Text) + '</w:t></w:r></w:p><w:sectPr/></w:body></w:document>')
    }
    foreach($part in $parts.GetEnumerator()){
        $writer=[IO.StreamWriter]::new($archive.CreateEntry($part.Key).Open())
        try{$writer.Write($part.Value)}finally{$writer.Dispose()}
    }
}finally{$archive.Dispose()}
