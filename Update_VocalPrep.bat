@echo off
setlocal
set "VP_SCRIPT=%~f0"
powershell.exe -NoProfile -Command "$code = (Get-Content -Raw -LiteralPath $env:VP_SCRIPT) -split '(?m)^# POWERSHELL\r?$', 2; & ([scriptblock]::Create($code[1]))"
set "result=%errorlevel%"
if not "%result%"=="0" echo Cap nhat that bai.
pause
exit /b %result%

# POWERSHELL
$ErrorActionPreference = 'Stop'
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
if (-not ([Security.Principal.WindowsPrincipal]$identity).IsInRole('Administrator')) {
    $process = Start-Process -FilePath $env:VP_SCRIPT -Verb RunAs -Wait -PassThru
    exit $process.ExitCode
}

function Assert-CubaseClosed {
    if (Get-Process -Name 'Cubase*' -ErrorAction SilentlyContinue) {
        throw 'Cubase dang chay. Hay dong Cubase va thu lai.'
    }
}

Assert-CubaseClosed
$gh = (Get-Command gh.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source
if (!$gh) { throw 'Hay cai GitHub CLI (https://cli.github.com/) va chay gh auth login.' }
$repo = 'hungtony2000-gif/vocal-prep-vst'
$run = & $gh run list --repo $repo --workflow build-vst3.yml --branch main --status success --limit 1 --json databaseId --jq '.[0].databaseId'
if ($LASTEXITCODE -ne 0 -or $run -notmatch '^\d+$' -or !$run) {
    throw 'Khong tim thay build thanh cong. Kiem tra gh auth status.'
}

$temp = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ([guid]::NewGuid().ToString()))
try {
    Write-Host "Dang tai build $run..."
    & $gh run download $run --repo $repo --name VocalPrep-v4-Windows-VST3 --dir $temp.FullName
    if ($LASTEXITCODE -ne 0) { throw 'Tai artifact that bai. Kiem tra quyen truy cap va han luu tru.' }

    $src = Join-Path $temp.FullName 'VST3\VocalPrep.vst3'
    $bin = Join-Path $src 'Contents\x86_64-win'
    foreach ($file in 'VocalPrep.vst3','df.dll','DeepFilterNet3_onnx.tar.gz') {
        $item = Get-Item -LiteralPath (Join-Path $bin $file)
        if ($item.PSIsContainer -or !$item.Length) { throw "Artifact khong hop le: $file" }
    }

    Assert-CubaseClosed
    $parent = Join-Path $env:CommonProgramW6432 'VST3'
    $dest = Join-Path $parent 'VocalPrep.vst3'
    New-Item -ItemType Directory -Path $parent -Force | Out-Null
    Copy-Item -LiteralPath $src -Destination $parent -Recurse -Force
    Write-Host "Da cap nhat VocalPrep (build $run) tai $dest"
} finally {
    Remove-Item -LiteralPath $temp.FullName -Recurse -Force
}
