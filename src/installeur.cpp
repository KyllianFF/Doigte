// Doigté : l'installeur (DoigteInstallation.exe), qui sait aussi désinstaller.
//
// Un seul fichier à donner : DoigteAgent.exe et DoigteReglages.exe y sont intégrés (ressources 201 et 202).
//   (sans argument)   la fenêtre d'installation ou de mise à jour : trois pages d'une boîte de dialogue Windows
//   --desinstaller    la fenêtre de désinstallation (celle que lance « Applications installées »)
//   --silencieux      sans fenêtre (mises à jour, déploiement) ; avec ou sans --desinstaller
//   --essai <dossier> tout dans ce dossier et sous HKCU\Software\Doigte\EssaiInstallation, sans droits
//                     d'administrateur, sans toucher au Doigté qui tourne ni au démarrage de Windows
//
// La fenêtre reste au niveau normal. Seul le travail sur Program Files (--appliquer, --retirer) est relancé en
// administrateur, après le clic : l'invite de Windows arrive quand on a décidé. Ce qui concerne la personne
// (lancer Doigté, son démarrage avec Windows, ses données) est fait par la fenêtre, donc en son nom.
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <sddl.h>  // ConvertSidToStringSidW : le compte de la tâche de mise à jour

#include <atomic>
#include <filesystem>
#include <string>
#include <thread>

#include "bureau.h"
#include "maj.h"  // la mise à jour automatique : source, téléchargement, signature
#include "version.h"

#pragma comment(lib, "comctl32.lib")

namespace {

constexpr int RES_AGENT = 201, RES_REGLAGES = 202, ICONE = 101, BOUTON_ACTION = 100, BOUTON_REESSAYER = 101;
constexpr wchar_t CLE_RUN[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t CLE_APPROUVE[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t CLE_DOIGTE[] = L"Software\\Doigte";
const wchar_t* const FICHIERS[] = {L"DoigteAgent.exe", L"DoigteReglages.exe", L"DoigteDesinstallation.exe"};

// Où va chaque chose. En essai, tout reste dans un dossier, et l'entrée « Applications installées » sous la clé
// de Doigté : rien de Windows n'est touché.
struct Cadre {
  bool essai = false;
  std::wstring essaiDossier, programme, menu, donnees, donneesLocales;
  HKEY racine = HKEY_LOCAL_MACHINE;
  std::wstring cle = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Doigte";
  std::wstring agent() const { return programme + L"\\DoigteAgent.exe"; }
  std::wstring raccourci() const { return menu + L"\\Doigté.lnk"; }
} g;

std::wstring dossierConnu(int csidl) {
  wchar_t v[MAX_PATH];
  return SUCCEEDED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, v)) ? v : L"";
}
void preparerCadre(const std::wstring& essai) {
  if (!essai.empty()) {
    g.essai = true;
    g.essaiDossier = essai;
    g.programme = essai + L"\\Programme";
    g.menu = essai + L"\\Menu";
    g.donnees = essai + L"\\Donnees";
    g.donneesLocales = essai + L"\\DonneesLocales";
    g.racine = HKEY_CURRENT_USER;
    g.cle = L"Software\\Doigte\\EssaiInstallation";
    return;
  }
  g.programme = dossierConnu(CSIDL_PROGRAM_FILES) + L"\\Doigte";
  g.menu = dossierConnu(CSIDL_COMMON_PROGRAMS);
  g.donnees = dossierConnu(CSIDL_APPDATA) + L"\\Doigte";               // regles.json, journaux (regles.h)
  g.donneesLocales = dossierConnu(CSIDL_LOCAL_APPDATA) + L"\\Doigte";  // le moteur de la fenêtre de réglages
}

// ---- Petits outils ---------------------------------------------------------------------------------------
std::wstring exeCourant() {
  wchar_t c[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, c, MAX_PATH);
  return std::wstring(c, n);
}
bool estEleve() {
  HANDLE t = nullptr;
  TOKEN_ELEVATION e{};
  DWORD n = 0;
  bool r = false;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) {
    if (GetTokenInformation(t, TokenElevation, &e, sizeof e, &n)) r = e.TokenIsElevated != 0;
    CloseHandle(t);
  }
  return r;
}
bool commencePar(const std::wstring& texte, const std::wstring& debut) {
  return texte.size() >= debut.size() && _wcsnicmp(texte.c_str(), debut.c_str(), debut.size()) == 0;
}
bool contient(std::wstring texte, std::wstring morceau) {
  CharLowerW(texte.data());
  CharLowerW(morceau.data());
  return !morceau.empty() && texte.find(morceau) != std::wstring::npos;
}
std::wstring lireTexte(HKEY racine, const std::wstring& cle, const wchar_t* nom) {
  wchar_t v[2048];
  DWORD t = sizeof v;
  return RegGetValueW(racine, cle.c_str(), nom, RRF_RT_REG_SZ, nullptr, v, &t) == ERROR_SUCCESS ? v : L"";
}
DWORD lireNombre(HKEY racine, const std::wstring& cle, const wchar_t* nom) {
  DWORD v = 0, t = sizeof v;
  return RegGetValueW(racine, cle.c_str(), nom, RRF_RT_REG_DWORD, nullptr, &v, &t) == ERROR_SUCCESS ? v : 0;
}
// Lance une commande sans fenêtre et attend sa fin (30 s au plus). Rend son code de sortie, ou -1.
int executer(std::wstring ligne) {
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, ligne.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
  DWORD code = DWORD(-1);
  if (WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return int(code);
}
std::wstring systeme(const wchar_t* exe) {
  wchar_t s[MAX_PATH];
  GetSystemDirectoryW(s, MAX_PATH);
  return L"\"" + std::wstring(s) + L"\\" + exe + L"\"";
}
// Lance Doigté au niveau normal, même si ce programme a été lancé en administrateur.
void lancerAuNiveauNormal(const std::wstring& exe, const std::wstring& params) {
  if (estEleve()) lancerParLeBureau(exe, params, g.programme);
  else ShellExecuteW(nullptr, L"open", exe.c_str(), params.empty() ? nullptr : params.c_str(), g.programme.c_str(), SW_SHOWNORMAL);
}

// Ferme toutes les fenêtres d'une classe (l'agent : DoigteBarre ; les réglages : DoigteReglages) et attend que
// leurs programmes se terminent, pour pouvoir remplacer les fichiers. Rend vrai s'il y en avait.
bool fermer(const wchar_t* classe) {
  HANDLE procs[16];
  int n = 0;
  for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, classe, nullptr)) != nullptr;) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (n < 16)
      if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid)) procs[n++] = p;
    PostMessageW(h, WM_CLOSE, 0, 0);
  }
  for (int i = 0; i < n; i++) WaitForSingleObject(procs[i], 8000), CloseHandle(procs[i]);
  return n > 0;
}

// Écrit dans un fichier voisin, puis le met à la place d'un coup : un fichier encore tenu (programme en train
// de se fermer) est réessayé pendant 10 s.
bool remplacer(const std::wstring& tmp, const std::wstring& chemin) {
  for (int i = 0; i < 40; i++) {
    if (MoveFileExW(tmp.c_str(), chemin.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    Sleep(250);
  }
  DeleteFileW(tmp.c_str());
  return false;
}
bool extraire(int id, const std::wstring& chemin) {
  HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));  // RT_RCDATA
  HGLOBAL h = r ? LoadResource(nullptr, r) : nullptr;
  const void* d = h ? LockResource(h) : nullptr;
  DWORD n = r ? SizeofResource(nullptr, r) : 0;
  if (!d || !n) return false;
  std::wstring tmp = chemin + L".nouveau";
  HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD ecrit = 0;
  bool ok = WriteFile(f, d, n, &ecrit, nullptr) && ecrit == n && FlushFileBuffers(f);
  CloseHandle(f);
  return ok ? remplacer(tmp, chemin) : (DeleteFileW(tmp.c_str()), false);
}
bool copier(const std::wstring& source, const std::wstring& chemin) {
  if (_wcsicmp(source.c_str(), chemin.c_str()) == 0) return true;  // lancé depuis le dossier installé : déjà là
  std::wstring tmp = chemin + L".nouveau";
  return CopyFileW(source.c_str(), tmp.c_str(), FALSE) && remplacer(tmp, chemin);
}
bool creerRaccourci() {
  IShellLinkW* lien = nullptr;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&lien)))) return false;
  lien->SetPath(g.agent().c_str());
  lien->SetWorkingDirectory(g.programme.c_str());
  lien->SetDescription(L"Gestes à plusieurs doigts sur le pavé tactile");
  lien->SetIconLocation(g.agent().c_str(), 0);
  bool ok = false;
  IPersistFile* f = nullptr;
  if (SUCCEEDED(lien->QueryInterface(IID_PPV_ARGS(&f)))) {
    ok = SUCCEEDED(f->Save(g.raccourci().c_str(), TRUE));
    f->Release();
  }
  lien->Release();
  return ok;
}
// L'entrée de « Paramètres › Applications installées ».
bool inscrire() {
  HKEY k;
  if (RegCreateKeyExW(g.racine, g.cle.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
  auto texte = [&](const wchar_t* nom, const std::wstring& v) {
    RegSetValueExW(k, nom, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()), DWORD((v.size() + 1) * sizeof(wchar_t)));
  };
  auto nombre = [&](const wchar_t* nom, DWORD v) { RegSetValueExW(k, nom, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof v); };
  std::wstring des = L"\"" + g.programme + L"\\DoigteDesinstallation.exe\" --desinstaller";
  if (g.essai) des += L" --essai \"" + g.essaiDossier + L"\"";
  ULONGLONG octets = 0;
  for (auto f : FICHIERS) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (GetFileAttributesExW((g.programme + L"\\" + f).c_str(), GetFileExInfoStandard, &a)) octets += a.nFileSizeLow;
  }
  SYSTEMTIME t;
  GetLocalTime(&t);
  wchar_t date[16];
  swprintf_s(date, L"%04d%02d%02d", t.wYear, t.wMonth, t.wDay);
  texte(L"DisplayName", L"Doigté");
  texte(L"DisplayVersion", DOIGTE_VERSION);
  texte(L"Publisher", DOIGTE_EDITEUR);
  texte(L"DisplayIcon", g.agent() + L",0");
  texte(L"InstallLocation", g.programme);
  texte(L"InstallDate", date);
  texte(L"UninstallString", des);
  texte(L"QuietUninstallString", des + L" --silencieux");
  nombre(L"EstimatedSize", DWORD(octets / 1024));
  nombre(L"NoModify", 1);
  nombre(L"NoRepair", 1);
  RegCloseKey(k);
  return true;
}

// ---- Le travail en administrateur --------------------------------------------------------------------------
enum : int { OK = 0, ERR_FICHIERS = 10, ERR_RACCOURCI = 11, ERR_REGISTRE = 12, ERR_LANCEMENT = 13, ERR_REFUS = 1223 };
// ---- Mise à jour automatique ---------------------------------------------------------------------------------
// La tâche planifiée « Doigte-MiseAJour » lance « DoigteDesinstallation.exe --maj-auto » avec les droits les plus
// élevés de la personne, sans invite de Windows : l'agent la déclenche quand une version plus récente existe et que
// l'option est cochée. Elle ne lance qu'un programme de Program Files (que seuls les administrateurs modifient), qui
// n'installe qu'une version plus récente, signée par une clé du projet, téléchargée dans un dossier de Program Files.
constexpr wchar_t TACHE_MAJ[] = L"Doigte-MiseAJour";

std::wstring sidCourant() {
  HANDLE t = nullptr;
  std::wstring r;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return r;
  DWORD n = 0;
  GetTokenInformation(t, TokenUser, nullptr, 0, &n);
  std::string b(n, '\0');
  LPWSTR s = nullptr;
  if (n && GetTokenInformation(t, TokenUser, b.data(), n, &n) && ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(b.data())->User.Sid, &s)) {
    r = s;
    LocalFree(s);
  }
  CloseHandle(t);
  return r;
}
bool creerTacheMaj() {
  std::wstring sid = sidCourant();
  if (sid.empty()) return false;
  std::wstring xml =
      L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
      L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
      L"  <RegistrationInfo><Author>" DOIGTE_EDITEUR L"</Author><Description>Installe les mises à jour signées de Doigté quand "
      L"l'option est cochée dans ses réglages (Général › Mises à jour).</Description></RegistrationInfo>\r\n"
      L"  <Principals><Principal id=\"Auteur\"><UserId>" + sid + L"</UserId><LogonType>InteractiveToken</LogonType>"
      L"<RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n"
      L"  <Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
      L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><AllowStartOnDemand>true</AllowStartOnDemand><Enabled>true</Enabled>"
      L"<ExecutionTimeLimit>PT15M</ExecutionTimeLimit><Priority>7</Priority></Settings>\r\n"
      L"  <Actions Context=\"Auteur\"><Exec><Command>\"" + g.programme + L"\\DoigteDesinstallation.exe\"</Command>"
      L"<Arguments>--maj-auto</Arguments></Exec></Actions>\r\n"
      L"</Task>\r\n";
  wchar_t tmp[MAX_PATH];
  GetTempPathW(MAX_PATH, tmp);
  std::wstring f = std::wstring(tmp) + L"doigte_tache_maj.xml";
  HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD e = 0;
  const wchar_t bom = 0xFEFF;
  WriteFile(h, &bom, sizeof bom, &e, nullptr);
  WriteFile(h, xml.c_str(), DWORD(xml.size() * sizeof(wchar_t)), &e, nullptr);
  CloseHandle(h);
  int r = executer(systeme(L"schtasks.exe") + L" /create /tn " + TACHE_MAJ + L" /xml \"" + f + L"\" /f");
  DeleteFileW(f.c_str());
  return r == 0;
}

// --maj-auto : lancé par la tâche. Cherche la source compilée (pas celle de l'environnement, sauf en essai),
// télécharge la version annoncée dans Program Files\Doigte\maj, la vérifie (empreinte, signature, plus récente que
// celle-ci), puis la lance sans fenêtre et rend la main tout de suite : elle remplace ce programme-ci.
int majAuto() {
  if (!g.essai && !estEleve()) return ERR_LANCEMENT;
  maj::Info r = maj::chercher(g.essai);
  if (!r.ok) return 20;
  if (!r.nouvelle) return OK;
  std::wstring dossier = g.programme + L"\\maj";
  SHCreateDirectoryExW(nullptr, dossier.c_str(), nullptr);
  WIN32_FIND_DATAW d;  // les installeurs des fois précédentes
  HANDLE recherche = FindFirstFileW((dossier + L"\\*.exe").c_str(), &d);
  if (recherche != INVALID_HANDLE_VALUE) {
    do DeleteFileW((dossier + L"\\" + d.cFileName).c_str());
    while (FindNextFileW(recherche, &d));
    FindClose(recherche);
  }
  std::string erreur;
  std::wstring f = maj::preparer(r, erreur, dossier);
  if (f.empty()) return 21;
  std::wstring ligne = L"\"" + f + L"\" --silencieux";
  if (g.essai) ligne += L" --essai \"" + g.essaiDossier + L"\"";
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, ligne.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return ERR_LANCEMENT;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return OK;
}


int appliquer() {
  if (!g.essai) fermer(L"DoigteReglages"), fermer(L"DoigteBarre");
  SHCreateDirectoryExW(nullptr, g.programme.c_str(), nullptr);
  if (!extraire(RES_AGENT, g.agent()) || !extraire(RES_REGLAGES, g.programme + L"\\DoigteReglages.exe") ||
      !copier(exeCourant(), g.programme + L"\\DoigteDesinstallation.exe"))
    return ERR_FICHIERS;
  SHCreateDirectoryExW(nullptr, g.menu.c_str(), nullptr);
  if (!creerRaccourci()) return ERR_RACCOURCI;
  if (!inscrire()) return ERR_REGISTRE;
  if (!g.essai) creerTacheMaj();  // facultative : sans elle, les mises à jour restent proposées, pas installées seules
  // Mode administrateur : la tâche planifiée est refaite vers le programme installé, et relance Doigté.
  if (!g.essai && lireNombre(HKEY_CURRENT_USER, CLE_DOIGTE, L"ModeAdmin") == 1)
    executer(L"\"" + g.agent() + L"\" --mode-admin oui");
  return OK;
}

int retirer(const std::wstring& effacerEnsuite) {
  if (!g.essai) {
    // Le mode administrateur d'abord : sa tâche planifiée lancerait un programme disparu.
    if (executer(systeme(L"schtasks.exe") + L" /query /tn Doigte") == 0 && GetFileAttributesW(g.agent().c_str()) != INVALID_FILE_ATTRIBUTES)
      executer(L"\"" + g.agent() + L"\" --mode-admin non");
    fermer(L"DoigteReglages");
    fermer(L"DoigteBarre");
  }
  bool reste = false;
  for (auto f : FICHIERS) {
    std::wstring c = g.programme + L"\\" + f;
    bool parti = false;
    for (int i = 0; i < 40 && !parti; i++) {
      parti = DeleteFileW(c.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
      if (!parti) Sleep(250);
    }
    if (!parti && !(!g.essai && MoveFileExW(c.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT))) reste = true;
  }
  RemoveDirectoryW(g.programme.c_str());
  DeleteFileW(g.raccourci().c_str());
  if (g.essai) RemoveDirectoryW(g.menu.c_str());
  RegDeleteTreeW(g.racine, g.cle.c_str());
  if (!g.essai) executer(systeme(L"schtasks.exe") + L" /delete /tn " + TACHE_MAJ + L" /f");
  if (!g.essai && !effacerEnsuite.empty()) MoveFileExW(effacerEnsuite.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
  return reste ? ERR_FICHIERS : OK;
}

// En essai ou déjà en administrateur : fait sur place. Sinon : ce même programme, relancé en administrateur.
int travailler(HWND parent, bool desinstaller) {
  std::wstring moi = exeCourant();
  if (g.essai || estEleve()) return desinstaller ? retirer(moi) : appliquer();
  std::wstring params = desinstaller ? L"--retirer --effacer-ensuite \"" + moi + L"\"" : L"--appliquer";
  SHELLEXECUTEINFOW e{sizeof e};
  e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
  e.hwnd = parent;
  e.lpVerb = L"runas";
  e.lpFile = moi.c_str();
  e.lpParameters = params.c_str();
  e.nShow = SW_HIDE;
  if (!ShellExecuteExW(&e) || !e.hProcess) return GetLastError() == ERROR_CANCELLED ? ERR_REFUS : ERR_LANCEMENT;
  WaitForSingleObject(e.hProcess, INFINITE);
  DWORD code = ERR_LANCEMENT;
  GetExitCodeProcess(e.hProcess, &code);
  CloseHandle(e.hProcess);
  return int(code);
}

// ---- Ce que la fenêtre fait au nom de la personne ---------------------------------------------------------
bool demarrageActuel(const std::wstring& installee) {
  if (g.essai) return installee.empty() || !lireTexte(g.racine, g.cle, L"Demarrage").empty();
  return installee.empty() || contient(lireTexte(HKEY_CURRENT_USER, CLE_RUN, L"Doigte"), L"DoigteAgent.exe");
}
// Rend vrai si Doigté a repris en mode administrateur (sa tâche l'a relancé).
bool apresInstallation(bool demarrage) {
  if (g.essai) {
    std::wstring v = L"\"" + g.agent() + L"\" --demarrage";
    if (demarrage) RegSetKeyValueW(g.racine, g.cle.c_str(), L"Demarrage", REG_SZ, v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t)));
    else RegDeleteKeyValueW(g.racine, g.cle.c_str(), L"Demarrage");
    return false;
  }
  if (lireNombre(HKEY_CURRENT_USER, CLE_DOIGTE, L"ModeAdmin") == 1) return true;  // le relais au démarrage est au mode
  executer(L"\"" + g.agent() + L"\" --demarrage-auto " + (demarrage ? L"oui" : L"non"));
  lancerAuNiveauNormal(g.agent(), L"");
  return false;
}
void apresDesinstallation(bool donnees) {
  if (!g.essai && contient(lireTexte(HKEY_CURRENT_USER, CLE_RUN, L"Doigte"), g.programme)) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_RUN, L"Doigte");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_APPROUVE, L"Doigte");
  }
  if (!donnees) return;
  std::error_code ec;
  std::filesystem::remove_all(g.donnees, ec);
  std::filesystem::remove_all(g.donneesLocales, ec);
  if (!g.essai) RegDeleteTreeW(HKEY_CURRENT_USER, CLE_DOIGTE);  // marqueurs : accueil vu, mode administrateur…
}

// ---- La fenêtre : une boîte de dialogue Windows en trois pages ---------------------------------------------
enum class Page { Accueil, Travail, Fin };
struct Fenetre {
  bool desinstaller = false, coche = false, admin = false;
  std::wstring installee;  // version déjà installée (vide : première installation)
  std::atomic<int> resultat{-1};
  std::thread fil;
  Page page = Page::Accueil;
  HICON icone = nullptr;
  std::wstring titre, consigne, texte, verification, action;  // gardés vivants tant que la page est affichée
  std::wstring autre;              // le second bouton (Annuler, Fermer) : écrit ici en français, quelle que soit la langue de Windows
  TASKDIALOG_BUTTON boutons[2]{};
  TASKDIALOGCONFIG c{};
} f;

HRESULT CALLBACK rappel(HWND h, UINT n, WPARAM w, LPARAM, LONG_PTR);

std::wstring messageErreur(int r) {
  switch (r) {
    case ERR_REFUS: return L"L'autorisation d'administrateur n'a pas été donnée : rien n'a changé.";
    case ERR_FICHIERS: return L"Les fichiers de Doigté n'ont pas pu être écrits ou retirés dans\n" + g.programme + L".\nFermez Doigté, puis réessayez.";
    case ERR_RACCOURCI: return L"Le raccourci du menu Démarrer n'a pas pu être créé.";
    case ERR_REGISTRE: return L"Doigté n'a pas pu s'inscrire dans les applications installées.";
    default: return L"Erreur " + std::to_wstring(r) + L".";
  }
}

// Une phrase courte par ligne, retours à la ligne écrits (\n) : la boîte de Windows coupe sinon des mots en fin de
// ligne juste avant une lettre accentuée (« gard / és »), même en texte bien encodé.
void construire(Page p) {
  f.page = p;
  f.c = TASKDIALOGCONFIG{sizeof(TASKDIALOGCONFIG)};
  f.c.hInstance = GetModuleHandleW(nullptr);
  f.c.pfCallback = rappel;
  f.c.dwFlags = TDF_USE_HICON_MAIN | TDF_ALLOW_DIALOG_CANCELLATION;
  f.c.hMainIcon = f.icone;
  f.c.cxWidth = 250;  // en unités de boîte de dialogue : assez large pour que les phrases ne se coupent pas n'importe où
  f.titre = f.desinstaller ? L"Désinstallation de Doigté" : L"Installation de Doigté";
  f.c.pszWindowTitle = f.titre.c_str();
  f.verification.clear();
  f.c.cButtons = 0;
  bool nouvelle = f.installee.empty(), meme = f.installee == DOIGTE_VERSION;
  if (p == Page::Accueil) {
    if (f.desinstaller) {
      f.consigne = L"Désinstaller Doigté ?";
      f.texte = L"Les gestes du pavé tactile ne fonctionneront plus.\nDoigté sera fermé et retiré de cet ordinateur.";
      f.verification = L"Supprimer aussi mes gestes et mes journaux";
      f.action = L"Désinstaller";
    } else {
      f.consigne = nouvelle ? L"Installer Doigté" : meme ? L"Réinstaller Doigté" : L"Mettre à jour Doigté";
      f.texte = nouvelle ? L"Des gestes à plusieurs doigts sur le pavé tactile pour vos fenêtres.\n\n"
                           L"Doigté s'installe dans " + g.programme + L".\nVos gestes et vos journaux restent dans votre dossier personnel."
                         : L"Version installée : " + f.installee + L". Cette version : " DOIGTE_VERSION L".\n\n"
                           L"Doigté sera fermé le temps de la copie, puis relancé.\nVos gestes sont gardés.";
      f.verification = L"Lancer Doigté à l'ouverture de session";
      f.action = nouvelle ? L"Installer" : meme ? L"Réinstaller" : L"Mettre à jour";
    }
    f.boutons[0] = {BOUTON_ACTION, f.action.c_str()};
    f.c.pButtons = f.boutons;
    f.c.cButtons = 2;
    f.c.nDefaultButton = BOUTON_ACTION;
    f.autre = L"Annuler";
    f.boutons[1] = {IDCANCEL, f.autre.c_str()};
    if (f.coche) f.c.dwFlags |= TDF_VERIFICATION_FLAG_CHECKED;
  } else if (p == Page::Travail) {
    f.consigne = f.desinstaller ? L"Désinstallation…" : nouvelle ? L"Installation…" : L"Mise à jour…";
    f.texte = g.essai ? L"Essai : rien n'est fermé ni lancé." : L"Doigté est fermé le temps de copier ses fichiers.";
    f.c.dwFlags |= TDF_SHOW_MARQUEE_PROGRESS_BAR | TDF_CALLBACK_TIMER;
    f.autre = L"Annuler";  // grisé : on ne s'arrête pas au milieu
    f.boutons[0] = {IDCANCEL, f.autre.c_str()};
    f.c.pButtons = f.boutons;
    f.c.cButtons = 1;
  } else if (f.resultat == OK) {
    if (f.desinstaller) {
      f.consigne = L"Doigté est désinstallé";
      f.texte = f.coche ? L"Vos gestes et vos journaux ont été supprimés aussi."
                        : L"Vos gestes restent dans " + g.donnees + L".\nIls reviendront si vous réinstallez Doigté.";
    } else {
      f.consigne = nouvelle ? L"Doigté est installé" : L"Doigté est à jour";
      f.texte = g.essai   ? L"Essai : fichiers dans " + g.programme + L".\nDoigté n'a pas été lancé."
                : f.admin ? L"Il a repris en mode administrateur, près de l'horloge.\nVos gestes sont gardés."
                          : L"Il tourne maintenant près de l'horloge.\nSes réglages : menu Démarrer › Doigté.";
    }
    f.autre = L"Fermer";
    f.boutons[0] = {IDCANCEL, f.autre.c_str()};
    f.c.pButtons = f.boutons;
    f.c.cButtons = 1;
  } else {
    f.consigne = f.desinstaller ? L"La désinstallation n'a pas abouti" : L"L'installation n'a pas abouti";
    f.texte = messageErreur(f.resultat);
    f.c.dwFlags &= ~TDF_USE_HICON_MAIN;
    f.c.pszMainIcon = TD_WARNING_ICON;
    f.action = L"Réessayer";
    f.boutons[0] = {BOUTON_REESSAYER, f.action.c_str()};
    f.c.pButtons = f.boutons;
    f.c.cButtons = 2;
    f.c.nDefaultButton = BOUTON_REESSAYER;
    f.autre = L"Fermer";
    f.boutons[1] = {IDCANCEL, f.autre.c_str()};
  }
  f.c.pszMainInstruction = f.consigne.c_str();
  f.c.pszContent = f.texte.c_str();
  f.c.pszVerificationText = f.verification.empty() ? nullptr : f.verification.c_str();
}
void naviguer(HWND h, Page p) {
  construire(p);
  SendMessageW(h, TDM_NAVIGATE_PAGE, 0, reinterpret_cast<LPARAM>(&f.c));
}
void commencer(HWND h) {
  f.resultat = -1;
  bool desinstaller = f.desinstaller, coche = f.coche;
  f.fil = std::thread([h, desinstaller, coche] {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int r = travailler(h, desinstaller);
    if (r == OK) {
      if (desinstaller) apresDesinstallation(coche);
      else f.admin = apresInstallation(coche);
    }
    CoUninitialize();
    f.resultat = r;
  });
}

HRESULT CALLBACK rappel(HWND h, UINT n, WPARAM w, LPARAM, LONG_PTR) {
  switch (n) {
    case TDN_CREATED:
    case TDN_NAVIGATED:
      if (f.page == Page::Accueil && !g.essai && !estEleve())
        SendMessageW(h, TDM_SET_BUTTON_ELEVATION_REQUIRED_STATE, BOUTON_ACTION, TRUE);  // le bouclier de Windows
      if (f.page == Page::Travail) {
        SendMessageW(h, TDM_ENABLE_BUTTON, IDCANCEL, FALSE);
        SendMessageW(h, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 30);
      }
      break;
    case TDN_VERIFICATION_CLICKED:
      f.coche = w != 0;
      break;
    case TDN_BUTTON_CLICKED:
      if (w == BOUTON_ACTION) {
        commencer(h);
        naviguer(h, Page::Travail);
        return S_FALSE;
      }
      if (w == BOUTON_REESSAYER) {
        naviguer(h, Page::Accueil);
        return S_FALSE;
      }
      if (f.page == Page::Travail) return S_FALSE;  // ni Échap ni la croix pendant le travail
      break;
    case TDN_TIMER:
      if (f.page == Page::Travail && f.resultat >= 0) {
        if (f.fil.joinable()) f.fil.join();
        naviguer(h, Page::Fin);
      }
      break;
  }
  return S_OK;
}

int fenetre(bool desinstaller) {
  f.desinstaller = desinstaller;
  f.installee = lireTexte(g.racine, g.cle, L"DisplayVersion");
  f.coche = desinstaller ? false : demarrageActuel(f.installee);
  LoadIconWithScaleDown(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(ICONE), GetSystemMetrics(SM_CXICON),
                        GetSystemMetrics(SM_CYICON), &f.icone);
  construire(Page::Accueil);
  BOOL coche = FALSE;  // sans ce pointeur, Windows grise la case à cocher (documentation de TaskDialogIndirect)
  TaskDialogIndirect(&f.c, nullptr, nullptr, &coche);
  if (f.fil.joinable()) f.fil.join();
  int r = f.resultat;
  return r < 0 ? 0 : r;
}

int silencieux(bool desinstaller) {
  std::wstring installee = lireTexte(g.racine, g.cle, L"DisplayVersion");
  int r = travailler(nullptr, desinstaller);
  if (r == OK) {
    if (desinstaller) apresDesinstallation(false);
    else apresInstallation(demarrageActuel(installee));
  }
  return r;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  bool desinstaller = false, muet = false, appliquerSeul = false, retirerSeul = false, copie = false, auto_ = false;
  std::wstring essai, effacerEnsuite;
  for (int i = 1; i < argc; i++) {
    std::wstring a = argv[i];
    if (a == L"--desinstaller") desinstaller = true;
    else if (a == L"--silencieux") muet = true;
    else if (a == L"--appliquer") appliquerSeul = true;
    else if (a == L"--retirer") retirerSeul = true;
    else if (a == L"--maj-auto") auto_ = true;
    else if (a == L"--copie") copie = true;
    else if (a == L"--essai" && i + 1 < argc) essai = std::filesystem::absolute(argv[++i]).wstring();
    else if (a == L"--effacer-ensuite" && i + 1 < argc) effacerEnsuite = argv[++i];
  }
  LocalFree(argv);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  preparerCadre(essai);
  if (appliquerSeul) return appliquer();
  if (retirerSeul) return retirer(effacerEnsuite);
  if (auto_) return majAuto();
  if (desinstaller && !copie) {
    // Lancé depuis le dossier installé, le programme ne pourrait pas s'effacer : une copie dans le dossier
    // temporaire fait le travail (et s'efface au prochain démarrage).
    std::wstring moi = exeCourant();
    if (commencePar(moi, g.programme + L"\\")) {
      wchar_t tmp[MAX_PATH];
      GetTempPathW(MAX_PATH, tmp);
      std::wstring autre = std::wstring(tmp) + L"DoigteDesinstallation-" + std::to_wstring(GetTickCount64()) + L".exe";
      std::wstring params = L"--desinstaller --copie";
      if (g.essai) params += L" --essai \"" + g.essaiDossier + L"\"";
      if (muet) params += L" --silencieux";
      if (CopyFileW(moi.c_str(), autre.c_str(), FALSE) &&
          INT_PTR(ShellExecuteW(nullptr, L"open", autre.c_str(), params.c_str(), tmp, SW_SHOWNORMAL)) > 32)
        return 0;
    }
  }
  return muet ? silencieux(desinstaller) : fenetre(desinstaller);
}
