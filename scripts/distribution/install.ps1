param([string]$Version=$env:ZR_VERSION, [string]$Prefix=$env:ZR_PREFIX)
$ErrorActionPreference='Stop'
if (!$Prefix) { $Prefix=Join-Path $env:LOCALAPPDATA 'Programs/ZR/bin' }
if (!$Version) { $Version=(Invoke-RestMethod 'https://api.github.com/repos/He-Jiahui/zr_vm/releases/latest').tag_name }
if ($Version -notmatch '^v\d+\.\d+\.\d+(?:-[A-Za-z0-9.-]+)?$') { throw 'Invalid release tag' }
$machine=if($env:PROCESSOR_ARCHITEW6432){$env:PROCESSOR_ARCHITEW6432}else{$env:PROCESSOR_ARCHITECTURE}
$arch=switch($machine){'AMD64'{'x64'} 'ARM64'{'arm64'} default{throw 'Unsupported architecture'}}
$base="https://github.com/He-Jiahui/zr_vm/releases/download/$Version"
$asset="zr-$Version-windows-$arch.zip"
$tmp=Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('N'))
New-Item $tmp -ItemType Directory | Out-Null
try {
    $archivePath=Join-Path $tmp $asset
    Invoke-WebRequest -UseBasicParsing "$base/$asset" -OutFile $archivePath
    $sumsPath=Join-Path $tmp 'SHA256SUMS'
    Invoke-WebRequest -UseBasicParsing "$base/SHA256SUMS" -OutFile $sumsPath
    $lines=Get-Content -LiteralPath $sumsPath -Encoding ASCII
    $hashes=@($lines | Where-Object { $_ -match ('^[a-f0-9]{64}  '+[regex]::Escape($asset)+'$') })
    if($hashes.Count -ne 1 -or $hashes[0].Substring(0,64) -ne (Get-FileHash $archivePath -Algorithm SHA256).Hash){throw 'Release checksum mismatch'}
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip=[IO.Compression.ZipFile]::OpenRead($archivePath)
    try {
        foreach($name in 'zr.exe','zr_vm_cli.exe') {
            $entry=$zip.GetEntry($name); if(!$entry -or !$entry.Length){throw "Missing $name"}
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry,(Join-Path $tmp $name))
        }
    } finally {$zip.Dispose()}
    New-Item $Prefix -ItemType Directory -Force | Out-Null
    foreach($name in 'zr.exe','zr_vm_cli.exe'){ Copy-Item -LiteralPath (Join-Path $tmp $name) -Destination (Join-Path $Prefix $name) -Force }
    Write-Output "Installed $Version in $Prefix. Add that directory to PATH, then run zr --version."
} finally {Remove-Item -LiteralPath $tmp -Recurse -Force}
