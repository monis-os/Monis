$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force -Path "build" | Out-Null
$outPath = Join-Path (Get-Location) "build\monis-usb.img"
$tmpGz   = Join-Path (Get-Location) "build\monis-usb.img.gz"
Write-Host "Combining release\monis-usb.img.gz.part-* ..."
$parts = Get-ChildItem "release\monis-usb.img.gz.part-*" | Sort-Object Name
$outGz = [System.IO.File]::Create($tmpGz)
foreach ($p in $parts) {
    $bytes = [System.IO.File]::ReadAllBytes($p.FullName)
    $outGz.Write($bytes, 0, $bytes.Length)
}
$outGz.Close()
Write-Host "Decompressing -> build\monis-usb.img ..."
$inStream = [System.IO.File]::OpenRead($tmpGz)
$gzStream = New-Object System.IO.Compression.GZipStream($inStream, [System.IO.Compression.CompressionMode]::Decompress)
$outFile  = [System.IO.File]::Create($outPath)
$gzStream.CopyTo($outFile)
$outFile.Close()
$gzStream.Close()
$inStream.Close()
Remove-Item $tmpGz -Force
Write-Host "Done: $outPath ($((Get-Item $outPath).Length / 1MB) MiB) is ready!"
