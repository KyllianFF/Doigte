<#
Publie une version de Doigté dans les Releases GitHub, en deux temps, avec une signature entre les deux.

  1. .\scripts\publier.ps1 -Version 0.1.1
     Vérifie le dépôt, compile, copie l'installeur dans dist\ et affiche la commande de signature.
  2. Le mainteneur signe dist\DoigteInstallation.exe avec sa clé privée (commande affichée à l'étape 1).
  3. .\scripts\publier.ps1 -Version 0.1.1 -Etape publier
     Vérifie la signature avec les clés de cles\, écrit dist\maj.json, crée le tag et la release.

-Local : étape « publier » sans tag ni release (essai du manifeste).
Prérequis : PowerShell 7, git, gh (connecté), openssl (fourni avec Git pour Windows), Visual Studio Build Tools.
#>
param(
  [Parameter(Mandatory)][string]$Version,
  [ValidateSet('preparer', 'publier')][string]$Etape = 'preparer',
  [string]$Depot = 'KyllianFF/Doigte',
  [switch]$Local
)
$ErrorActionPreference = 'Stop'
$racine = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $racine 'dist'
$exe = Join-Path $dist 'DoigteInstallation.exe'
$sig = "$exe.sig"
$pem = Join-Path $racine 'cles\doigte-publique.pem'
$pemSecours = Join-Path $racine 'cles\doigte-publique-secours.pem'
$tag = "v$Version"
# OpenSSL : celui du PATH, sinon celui de Git pour Windows.
$openssl = (Get-Command openssl -ErrorAction SilentlyContinue).Source
if (-not $openssl) { $openssl = @("$env:ProgramFiles\Git\ucrt64\bin\openssl.exe", "$env:ProgramFiles\Git\mingw64\bin\openssl.exe", "$env:ProgramFiles\Git\usr\bin\openssl.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1 }

function Arreter($texte) { Write-Host "Arrêt : $texte" -ForegroundColor Red; exit 1 }

if ($Version -notmatch '^\d+\.\d+\.\d+$') { Arreter "version attendue sous la forme 1.2.3." }
if (-not (Test-Path $pem)) { Arreter "cles\doigte-publique.pem manque : sans elle, les mises à jour ne peuvent pas être vérifiées." }
$versionCode = [regex]::Match((Get-Content (Join-Path $racine 'src\version.h') -Raw), 'DOIGTE_VERSION_A "([^"]+)"').Groups[1].Value
if ($versionCode -ne $Version) { Arreter "src\version.h annonce $versionCode, pas $Version." }
$journal = Get-Content (Join-Path $racine 'CHANGELOG.md') -Raw
$section = [regex]::Match($journal, "(?ms)^## \[$([regex]::Escape($Version))\][^\n]*\n(.*?)(?=^## \[|\z)").Groups[1].Value.Trim()
if (-not $section) { Arreter "CHANGELOG.md n'a pas de section « ## [$Version] »." }

if ($Etape -eq 'preparer') {
  if (-not $Local) {
    if (git -C $racine status --porcelain) { Arreter "le dépôt a des changements non commités." }
    if (git -C $racine tag --list $tag) { Arreter "le tag $tag existe déjà." }
  }
  & (Join-Path $racine 'build.ps1')
  if ((Get-Content (Join-Path $racine 'bin\cle_publique.h') -Raw) -notmatch 'BEGIN PUBLIC KEY') { Arreter "la clé publique n'a pas été intégrée." }
  Remove-Item $dist -Recurse -Force -ErrorAction SilentlyContinue
  New-Item -ItemType Directory $dist | Out-Null
  Copy-Item (Join-Path $racine 'bin\DoigteInstallation.exe') $exe
  Set-Content (Join-Path $dist 'version.txt') $Version
  $empreinte = (Get-FileHash $exe -Algorithm SHA256).Hash.ToLower()
  Write-Host ""
  Write-Host "Doigté $Version est prêt : $exe" -ForegroundColor Green
  Write-Host "SHA-256 : $empreinte"
  Write-Host ""
  Write-Host "Signez-le maintenant (votre phrase de passe sera demandée) :"
  $privee = if ($env:DOIGTE_CLE_PRIVEE) { $env:DOIGTE_CLE_PRIVEE } else { "<dossier de votre clé>\doigte-prive-1.pem" }
  Write-Host "  & `"$openssl`" dgst -sha256 -sign `"$privee`" -out `"$sig`" `"$exe`"" -ForegroundColor Cyan
  Write-Host "  (clé principale ; doigte-prive-2.pem seulement si la principale est perdue)"
  Write-Host ""
  Write-Host "Puis : .\scripts\publier.ps1 -Version $Version -Etape publier"
  exit 0
}

# Étape « publier »
if (-not (Test-Path $exe) -or -not (Test-Path $sig)) { Arreter "dist\DoigteInstallation.exe ou sa signature .sig manque : refaites l'étape « preparer » puis signez." }
if ((Get-Content (Join-Path $dist 'version.txt')) -ne $Version) { Arreter "dist\ contient une autre version : refaites l'étape « preparer »." }
if (-not $openssl) { Arreter "OpenSSL introuvable : installez Git pour Windows." }
$cleOk = $null
foreach ($p in @($pem, $pemSecours) | Where-Object { Test-Path $_ }) {
  $verif = & $openssl dgst -sha256 -verify $p -signature $sig $exe 2>&1
  if ($LASTEXITCODE -eq 0 -and "$verif" -match 'Verified OK') { $cleOk = Split-Path -Leaf $p; break }
}
if (-not $cleOk) { Arreter "la signature ne correspond à aucune des clés de cles\ (principale ni secours)." }
Write-Host "Signature vérifiée avec cles\$cleOk." -ForegroundColor Green
if ($cleOk -ne 'doigte-publique.pem') { Write-Host "Attention : signé avec la clé de secours. Voir SECURITY.md si la principale est perdue." -ForegroundColor Yellow }

$resume = (($section -split "`n") | Where-Object { $_ -match '^\s*[-*] ' } | Select-Object -First 1) -replace '^\s*[-*]\s*', '' -replace '\*\*', ''
$manifeste = [ordered]@{
  version    = $Version
  installeur = "https://github.com/$Depot/releases/download/$tag/DoigteInstallation.exe"
  sha256     = (Get-FileHash $exe -Algorithm SHA256).Hash.ToLower()
  signature  = [Convert]::ToBase64String([IO.File]::ReadAllBytes($sig))
  notes      = if ($resume.Length -gt 400) { $resume.Substring(0, 400) } else { $resume }
}
$manifeste | ConvertTo-Json | Set-Content (Join-Path $dist 'maj.json') -Encoding utf8NoBOM
$notes = @"
$section

### Vérifier le téléchargement

``````
openssl dgst -sha256 -verify doigte-publique.pem -signature DoigteInstallation.exe.sig DoigteInstallation.exe
``````
Clé publique : [cles/doigte-publique.pem](https://github.com/$Depot/blob/main/cles/doigte-publique.pem) (secours : [doigte-publique-secours.pem](https://github.com/$Depot/blob/main/cles/doigte-publique-secours.pem)). SHA-256 : ``$($manifeste.sha256)``.
"@
Set-Content (Join-Path $dist 'notes.md') $notes -Encoding utf8NoBOM
Write-Host "Manifeste : $(Join-Path $dist 'maj.json')"
if ($Local) { Write-Host "Essai local : ni tag ni release."; exit 0 }

git -C $racine tag -a $tag -m "Doigté $Version"
git -C $racine push origin $tag
gh release create $tag $exe $sig (Join-Path $dist 'maj.json') --repo $Depot --title "Doigté $Version" --notes-file (Join-Path $dist 'notes.md') --verify-tag
if ($LASTEXITCODE -ne 0) { Arreter "gh release create a échoué." }
Write-Host "Publié : https://github.com/$Depot/releases/tag/$tag" -ForegroundColor Green
