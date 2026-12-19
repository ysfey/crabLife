# CrabGame - takim arkadasi kurulum / kontrol scripti
# Calistirma (Unreal KAPALIYKEN):
#   powershell -ExecutionPolicy Bypass -File TakimKurulum.ps1
# Yaptiklari: Git yoksa kurar, projeyi bulur, remote'u dogru repoya baglar, main'i ceker,
# eklentileri ve Unreal 5.8'i kontrol eder, sonunda ozet basar.

$ErrorActionPreference = 'Continue'
$RepoUrl = 'https://github.com/ysfey/crabLife.git'
$Sorunlar = @()

function Baslik($t) { Write-Host "`n=== $t ===" -ForegroundColor Cyan }
function Tamam($t)  { Write-Host "  [OK] $t" -ForegroundColor Green }
function Sorun($t)  { Write-Host "  [!!] $t" -ForegroundColor Red; $script:Sorunlar += $t }

# 1) Unreal acik mi
Baslik 'Unreal kontrolu'
if (Get-Process UnrealEditor -ErrorAction SilentlyContinue) {
    Write-Host '  Unreal acik. Kapatip Enter''a bas...' -ForegroundColor Yellow
    Read-Host | Out-Null
}
Tamam 'Unreal kapali'

# 2) Git
Baslik 'Git'
function Yenile-Path {
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}
if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    Write-Host '  Git yok, kuruluyor (winget)...'
    winget install --id Git.Git -e --silent --accept-source-agreements --accept-package-agreements
    Yenile-Path
    if (-not (Get-Command git -ErrorAction SilentlyContinue) -and (Test-Path 'C:\Program Files\Git\cmd\git.exe')) {
        $env:Path += ';C:\Program Files\Git\cmd'
    }
}
if (Get-Command git -ErrorAction SilentlyContinue) {
    Tamam (git --version)
} else {
    Sorun 'Git kurulamadi. https://git-scm.com/download/win adresinden elle kur, sonra scripti tekrar calistir.'
    Read-Host 'Cikmak icin Enter'; exit 1
}

# 3) Proje klasoru
Baslik 'Proje klasoru'
$Adaylar = @("$HOME\Documents", "$HOME\Desktop", "$HOME\OneDrive", "$HOME\source", 'C:\Projects', 'D:\', 'E:\') |
    Where-Object { Test-Path $_ } |
    ForEach-Object { Get-ChildItem $_ -Filter 'CrabGame_Last.uproject' -Recurse -Depth 5 -ErrorAction SilentlyContinue } |
    Where-Object { $_.FullName -notmatch '\\\.claude\\|\\Saved\\|\\Intermediate\\' } |
    Sort-Object LastWriteTime -Descending
if ($Adaylar) {
    $Proje = $Adaylar[0].DirectoryName
    if ($Adaylar.Count -gt 1) {
        Write-Host '  Birden fazla kopya bulundu:'
        $Adaylar | ForEach-Object { Write-Host "    $($_.DirectoryName)" }
    }
    $Cevap = Read-Host "  Proje bu mu: $Proje ? (Enter = evet, degilse dogru klasoru yapistir)"
    if ($Cevap) { $Proje = $Cevap.Trim('"') }
} else {
    $Proje = (Read-Host '  Proje bulunamadi. CrabGame_Last.uproject dosyasinin oldugu klasoru yapistir').Trim('"')
}
if (-not (Test-Path (Join-Path $Proje 'CrabGame_Last.uproject'))) {
    Sorun "Bu klasorde CrabGame_Last.uproject yok: $Proje"
    Read-Host 'Cikmak icin Enter'; exit 1
}
Set-Location $Proje
Tamam $Proje

if (-not (Test-Path '.git')) {
    Sorun 'Bu klasor bir git reposu degil (ZIP ile indirilmis olabilir). Projeyi GitHub Desktop ile ysfey/crabLife reposundan Clone et.'
    Read-Host 'Cikmak icin Enter'; exit 1
}

# 4) Remote ve pull
Baslik 'GitHub baglantisi'
$Origin = git remote get-url origin 2>$null
if ($Origin -ne $RepoUrl) {
    if ($Origin) { git remote set-url origin $RepoUrl } else { git remote add origin $RepoUrl }
    Tamam "origin duzeltildi: $Origin -> $RepoUrl"
} else {
    Tamam "origin dogru: $RepoUrl"
}

git fetch origin 2>&1 | Out-Host
if ($LASTEXITCODE -ne 0) {
    Sorun 'git fetch basarisiz. GitHub girisi acilan pencereden yapilmali; ysfey/crabLife reposuna collaborator olarak ekli olman lazim.'
} else {
    $Branch = git branch --show-current
    if ($Branch -ne 'main') {
        Write-Host "  Su an '$Branch' branch'indesin, main'e geciliyor..."
        git checkout main 2>&1 | Out-Host
    }
    git branch --set-upstream-to=origin/main main 2>&1 | Out-Null
    $Degisiklik = git status --porcelain
    if ($Degisiklik) {
        Sorun 'Commit edilmemis degisikliklerin var, pull yapilmadi. GitHub Desktop''tan commit + push et, sonra scripti tekrar calistir.'
        $Degisiklik | Select-Object -First 10 | ForEach-Object { Write-Host "    $_" }
    } else {
        git pull --ff-only origin main 2>&1 | Out-Host
        if ($LASTEXITCODE -eq 0) { Tamam "main guncel: $(git log --oneline -1)" }
        else { Sorun 'git pull basarisiz (gecmis ayrismis olabilir). Ciktiyi Yusuf''a gonder.' }
    }
}

# 5) Git kullanici adi (commit icin gerekli)
if (-not (git config user.name)) {
    $Ad = Read-Host '  Commit''lerde gorunecek adin'
    git config --global user.name $Ad
}
if (-not (git config user.email)) {
    $Mail = Read-Host '  GitHub e-postan'
    git config --global user.email $Mail
}
Tamam "git kullanicisi: $(git config user.name)"

# 6) Eklentiler
Baslik 'Eklentiler'
foreach ($E in 'GitAutoSync', 'TeamPresence') {
    $Dll = "Plugins\$E\Binaries\Win64\UnrealEditor-$E.dll"
    if (Test-Path $Dll) { Tamam "$E var" } else { Sorun "$E DLL'i yok: $Dll" }
}

# 7) Unreal 5.8
Baslik 'Unreal Engine'
$Dat = "$env:ProgramData\Epic\UnrealEngineLauncher\LauncherInstalled.dat"
$UE = $null
if (Test-Path $Dat) {
    $UE = (Get-Content $Dat -Raw | ConvertFrom-Json).InstallationList |
        Where-Object { $_.AppName -eq 'UE_5.8' } | Select-Object -First 1
}
if ($UE) { Tamam "UE 5.8 kurulu: $($UE.AppVersion)" }
else { Sorun 'Epic Launcher''da UE 5.8 bulunamadi. Proje 5.8 ile acilmali.' }

# 8) Onceki editor log'u
$Log = 'Saved\Logs\CrabGame_Last.log'
if (Test-Path $Log) {
    Baslik 'Son editor log''unda eklenti satirlari'
    $Satirlar = Select-String -Path $Log -Pattern 'TeamPresence|GitAutoSync|built with a different engine|Incompatible' |
        Select-Object -First 12
    if ($Satirlar) { $Satirlar | ForEach-Object { Write-Host "    $($_.Line)" } }
    else { Write-Host '    (eklentiyle ilgili satir yok - editor yeni kurulumdan sonra hic acilmamis olabilir)' }
}

# Ozet
Baslik 'OZET'
if ($Sorunlar.Count -eq 0) {
    Write-Host '  Her sey hazir. Unreal''i ac:' -ForegroundColor Green
    Write-Host '   - Toolbar''in sagda "Aktif: N" butonu gorunmeli'
    Write-Host '   - Kapatirken "push edilsin mi?" sorusu gelmeli'
} else {
    Write-Host '  Duzeltilmesi gerekenler:' -ForegroundColor Red
    $Sorunlar | ForEach-Object { Write-Host "   - $_" }
    Write-Host '  Bu pencerenin tamamini kopyalayip Yusuf''a gonder.'
}
Read-Host "`nKapatmak icin Enter"
