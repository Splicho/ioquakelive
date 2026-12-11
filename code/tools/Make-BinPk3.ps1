param(
    [Parameter(Position=0)]
    [string]$TargetDir
)

$TargetDir = $TargetDir.Trim('"').TrimEnd('\')

if ($TargetDir -match '(?i)(.*baseqz)') {
    $baseqz = $Matches[1]
} else {
    $baseqz = Join-Path $TargetDir "baseqz"
}

if (-not (Test-Path $baseqz)) {
    Write-Warning "baseqz directory not found: $baseqz"
    exit 0
}

$mutex = New-Object System.Threading.Mutex($false, "Global\QzbinPk3Build")
$mutex.WaitOne() | Out-Null
try {
    Push-Location $baseqz

    $dlls = Get-ChildItem -Filter "*.dll" -File
    if ($dlls.Count -eq 0) {
        Write-Host "No DLLs found in $baseqz; skipping qzbin pk3 creation"
        Pop-Location
        exit 0
    }

    $pk3Name = "qzbin.pk3"
    $zipName = "qzbin.zip"

    if (Test-Path $pk3Name) { Remove-Item $pk3Name -Force }
    if (Test-Path $zipName) { Remove-Item $zipName -Force }

    Compress-Archive -Path $dlls.FullName -DestinationPath $zipName
    Rename-Item $zipName $pk3Name -Force

    Write-Host "$pk3Name created with $($dlls.Count) DLL(s)"

    Pop-Location
} finally {
    $mutex.ReleaseMutex()
}
