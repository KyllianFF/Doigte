# Compile le prototype de console (DoigteProto.exe), l'agent sans console (DoigteAgent.exe) et la
# fenêtre de réglages (DoigteReglages.exe) avec MSVC (Visual Studio Build Tools, charge de travail C++).
$ErrorActionPreference = 'Stop'
$ici = Split-Path -Parent $MyInvocation.MyCommand.Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "Visual Studio Build Tools introuvables : voir docs\DEVELOPPEMENT.md, section Installer le compilateur." }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Les outils C++ (MSVC) ne sont pas installés dans Visual Studio." }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force (Join-Path $ici 'bin'), (Join-Path $ici 'bin\agent'), (Join-Path $ici 'bin\reglages') | Out-Null

# L'icône des exécutables (src\icones\doigte.ico, régénérée par « DoigteProto.exe --exporter-icones src\icones »).
cmd /c "`"$vcvars`" >nul && cd /d `"$ici`" && rc /nologo /c 65001 /fo bin\doigte.res src\doigte.rc && rc /nologo /c 65001 /d DOIGTE_AGENT /fo bin\agent\doigte.res src\doigte.rc"
if ($LASTEXITCODE -ne 0) { throw "Échec de la compilation de l'icône." }
# Les mises à jour (src\maj.h). La source : $env:DOIGTE_SOURCE_MAJ si elle est donnée, sinon le maj.json de la
# dernière release du dépôt. Les clés publiques qui vérifient les installeurs : cles\doigte-publique.pem et
# cles\doigte-publique-secours.pem (sans elles, ce Doigté n'installera aucune mise à jour).
$sourceMaj = if ($null -ne $env:DOIGTE_SOURCE_MAJ) { $env:DOIGTE_SOURCE_MAJ } else { 'https://github.com/KyllianFF/Doigte/releases/latest/download/maj.json' }
$sourceMaj = $sourceMaj.Replace('\', '\\').Replace('"', '\"')
[IO.File]::WriteAllText((Join-Path $ici 'bin\source_maj.h'), "#pragma once`r`n#define DOIGTE_SOURCE_MAJ L`"$sourceMaj`"`r`n", (New-Object Text.UTF8Encoding $false))
$pems = @('doigte-publique.pem', 'doigte-publique-secours.pem') | ForEach-Object { Join-Path $ici "cles\$_" } | Where-Object { Test-Path $_ }  # la principale, puis celle de secours
$cle = (($pems | ForEach-Object { Get-Content $_ }) | Where-Object { $_ } | ForEach-Object { $_.Trim() + '\n' }) -join ''
if ($cle -and $cle -notmatch '^-----BEGIN PUBLIC KEY-----') { throw "cles\doigte-publique.pem n'est pas une clé publique (BEGIN PUBLIC KEY attendu)." }
[IO.File]::WriteAllText((Join-Path $ici 'bin\cle_publique.h'), "#pragma once`r`n#define DOIGTE_CLE_PUBLIQUE `"$cle`"`r`n", (New-Object Text.UTF8Encoding $false))
if (-not $cle) { Write-Host "Attention : cles\doigte-publique.pem absente : ce Doigté n'installera aucune mise à jour." }
$commun = '/nologo /utf-8 /std:c++20 /EHsc /O2 /MT /W4 /permissive- /I bin src\doigte_proto.cpp bin\doigte.res'
cmd /c "`"$vcvars`" >nul && cd /d `"$ici`" && cl $commun /Fo:bin\ /Fe:bin\DoigteProto.exe /link /SUBSYSTEM:CONSOLE"
if ($LASTEXITCODE -ne 0) { throw "Échec de la compilation du prototype." }
cmd /c "`"$vcvars`" >nul && cd /d `"$ici`" && cl $($commun.Replace('bin\doigte.res', 'bin\agent\doigte.res')) /DDOIGTE_AGENT /Fo:bin\agent\ /Fe:bin\DoigteAgent.exe /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup"
if ($LASTEXITCODE -ne 0) { throw "Échec de la compilation de l'agent." }

# La page des réglages : la table des icônes (icones.h, la même que la bulle et le menu) y est injectée.
& (Join-Path $ici 'bin\DoigteProto.exe') --icones-js (Join-Path $ici 'bin\reglages\icones.js')
if ($LASTEXITCODE -ne 0) { throw "Échec de l'export des icônes pour la page." }
$page = [IO.File]::ReadAllText((Join-Path $ici 'src\reglages.html'), [Text.Encoding]::UTF8)
$icones = [IO.File]::ReadAllText((Join-Path $ici 'bin\reglages\icones.js'), [Text.Encoding]::UTF8)
if (-not $page.Contains('/*ICONES*/{}')) { throw "Repère /*ICONES*/{} absent de src\reglages.html." }
[IO.File]::WriteAllText((Join-Path $ici 'bin\reglages\reglages.html'), $page.Replace('/*ICONES*/{}', $icones), (New-Object Text.UTF8Encoding $false))

# La fenêtre de réglages : WebView2 (kit copié dans tiers\webview2), page intégrée en ressource.
$wv = 'tiers\webview2'
cmd /c "`"$vcvars`" >nul && cd /d `"$ici`" && rc /nologo /c 65001 /fo bin\reglages\reglages.res src\reglages.rc && cl /nologo /utf-8 /std:c++20 /EHsc /O2 /MT /W4 /permissive- /DUNICODE /D_UNICODE /I bin /I $wv\include src\reglages.cpp bin\reglages\reglages.res /Fo:bin\reglages\ /Fe:bin\DoigteReglages.exe /link /SUBSYSTEM:WINDOWS $wv\x64\WebView2LoaderStatic.lib user32.lib gdi32.lib ole32.lib shell32.lib advapi32.lib comdlg32.lib dwmapi.lib version.lib"
if ($LASTEXITCODE -ne 0) { throw "Échec de la compilation de la fenêtre de réglages." }
Write-Host "Compilé : $ici\bin\DoigteProto.exe, $ici\bin\DoigteAgent.exe et $ici\bin\DoigteReglages.exe"

# Signature (phase Bêta) : seulement si un certificat est fourni. DOIGTE_CERTIFICAT : le fichier .pfx ;
# DOIGTE_CERTIFICAT_MDP : son mot de passe. Les deux programmes sont signés avant d'être intégrés à l'installeur.
function Signer($fichiers) {
  if (-not $env:DOIGTE_CERTIFICAT) { return }
  $mdp = if ($env:DOIGTE_CERTIFICAT_MDP) { "/p `"$env:DOIGTE_CERTIFICAT_MDP`"" } else { '' }
  $liste = ($fichiers | ForEach-Object { "`"$_`"" }) -join ' '
  cmd /c "`"$vcvars`" >nul && cd /d `"$ici`" && signtool sign /q /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 /f `"$env:DOIGTE_CERTIFICAT`" $mdp $liste"
  if ($LASTEXITCODE -ne 0) { throw "Échec de la signature." }
}
Signer @('bin\DoigteAgent.exe', 'bin\DoigteReglages.exe')

# L'installeur : un seul fichier, qui intègre l'agent et la fenêtre de réglages (src\installeur.rc).
New-Item -ItemType Directory -Force (Join-Path $ici 'bin\installeur') | Out-Null
cmd /c "`"$vcvars`" >nul && cd /d `"$ici`" && rc /nologo /c 65001 /fo bin\installeur\installeur.res src\installeur.rc && cl /nologo /utf-8 /std:c++20 /EHsc /O2 /MT /W4 /permissive- /DUNICODE /D_UNICODE /I bin src\installeur.cpp bin\installeur\installeur.res /Fo:bin\installeur\ /Fe:bin\DoigteInstallation.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:NO user32.lib ole32.lib oleaut32.lib shell32.lib advapi32.lib comctl32.lib"
if ($LASTEXITCODE -ne 0) { throw "Échec de la compilation de l'installeur." }
Signer @('bin\DoigteInstallation.exe')
Write-Host "Installeur : $ici\bin\DoigteInstallation.exe$(if ($env:DOIGTE_CERTIFICAT) { ' (signé)' } else { ' (non signé : DOIGTE_CERTIFICAT absent)' })"
