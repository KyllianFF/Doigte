// Doigté : la fenêtre de réglages (DoigteReglages.exe).
//
// Une fenêtre Windows qui affiche la page des réglages (reglages.html, intégrée à l'exécutable) dans
// WebView2, le moteur web de Windows 11. La page ne touche à rien elle-même : elle demande, et ce
// programme lit ou écrit regles.json, vérifie le fichier avec le même code que l'agent (regles.h),
// et parle à l'agent (pause, relecture immédiate, capture d'un geste) par des messages WM_COPYDATA.
// L'agent relit regles.json à chaud : il n'a pas besoin de cette fenêtre pour fonctionner.
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>  // GET_X_LPARAM : la bande de redimensionnement du haut
#include <wrl.h>

#include <algorithm>
#include <cstdio>
#include <share.h>
#include <map>
#include <set>
#include <string>
#include <memory>
#include <thread>
#include <vector>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"  // options du moteur : sans rebond élastique au défilement
#include "regles.h"
#include "maj.h"    // mises à jour : source, téléchargement vérifié (partagé avec l'agent)
#include "tache.h"  // la tâche planifiée du mode administrateur : son état réel, et la lancer
#include "demarrage_paquet.h"  // installé par le Store : démarrage par la tâche du paquet
#include <winrt/Windows.UI.ViewManagement.h>  // UISettings : les effets de transparence tels que Windows les applique

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

// Les mêmes codes que dans l'agent (doigte_proto.cpp).
enum : ULONG_PTR { REG_ETAT = 1, REG_PAUSE = 2, REG_CAPTURE = 3, REG_FIN_CAPTURE = 4, REG_RECHARGER = 5, REG_SANS_ECHEC = 6,
                   REG_ENREGISTRER = 7, REG_ESSAYER_MACRO = 8,  // assistant de macros : enregistrer, essayer
                   REG_ENREGISTREMENT = 106, REG_FIN_ESSAI = 107,
                   REG_REPONSE_ETAT = 101, REG_REPONSE_RECHARGE = 102, REG_GESTE = 103,
                   REG_CONTACTS = 104,  // les doigts sur le pavé, en direct (pavé miroir)
                   REG_ANNONCE = 105 };  // un changement d'état de l'agent, à montrer en toast
constexpr UINT MSG_DE_AGENT = WM_APP + 1;  // message de l'agent, remis à la page hors de WM_COPYDATA

HWND g_fen = nullptr;
ComPtr<ICoreWebView2Controller> g_ctrl;
ComPtr<ICoreWebView2> g_vue;
std::wstring g_dossier, g_chemin;
bool g_pageChargee = false;
bool g_pagePrete = false;      // la page a demandé ses données : elle reçoit les messages
bool g_mica = false;           // Mica Alt actif derrière le shell (voir appliquerTheme)
bool g_modeBarre = false;      // assistant de macros : la fenêtre réduite à une barre d'enregistrement
constexpr int LARGEUR_MAX = 1280, HAUTEUR_MAX = 900;  // en pixels à 100 % : au-delà, la page flotterait dans le vide
// La bande du haut, hors de la vue, qui garde le redimensionnement par le haut (pas en barre d'enregistrement).
int bordHaut(HWND h) { return g_modeBarre ? 0 : MulDiv(5, int(GetDpiForWindow(h)), 96); }
// Sans WS_CAPTION : avec Mica, le cadre étendu à toute la fenêtre ferait dessiner par Windows ses propres boutons
// (dont « Agrandir », grisé) par-dessus ceux de la page. On garde le bord redimensionnable, le menu système, Réduire.
constexpr DWORD STYLE_FENETRE = (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX & ~WS_CAPTION) | WS_CLIPCHILDREN;
RECT g_rectAvantBarre{};       // et sa place d'avant
std::string g_essaiEnAttente;  // la règle à essayer, envoyée à l'agent une fois la fenêtre effacée
bool g_accueilDemande = false;  // « --accueil » : ouvrir l'accueil de 60 secondes dès que la page est prête
bool g_majDemande = false;      // « --maj » (menu de l'icône) : montrer la ligne Mises à jour dès que la page est prête
constexpr UINT MSG_MAJ_OUVRIR = WM_APP + 5;
constexpr UINT MSG_ACCUEIL = WM_APP + 4;  // envoyé par un second lancement avec « --accueil »
bool g_captureVoulue = false;   // la page attend un geste (éditeur ouvert)
bool g_captureEnCours = false;  // et l'agent le sait
RECT g_captureZone{};           // l'encadré « 2 Geste », en pixels de la zone cliente (ce que l'agent a reçu)
RECT g_captureEnvoyee{};
bool g_copieFaite = false;      // regles.json.avant : copie faite avant le premier enregistrement
std::vector<std::pair<ULONG_PTR, std::string>> g_recus;

FILE* g_journal = nullptr;  // « --journal » : doigte_reglages.log, pour comprendre un souci signalé
void journal(const std::string& ligne) {
  if (!g_journal) return;
  SYSTEMTIME t;
  GetLocalTime(&t);
  fprintf(g_journal, "%02d:%02d:%02d.%03d %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, ligne.c_str());
  fflush(g_journal);
}

std::string utf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

std::string jsonTexte(const std::string& s) {
  std::string r = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') r += '\\', r += char(c);
    else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); r += b; }
    else r += char(c);
  }
  return r + "\"";
}

void versPage(const std::string& json) {
  if (g_vue) g_vue->PostWebMessageAsJson(large(json).c_str());
}

HWND agent() { return FindWindowW(L"DoigteBarre", nullptr); }

// Sans SMTO_BLOCK : l'agent répond par un WM_COPYDATA pendant que nous attendons ; il doit passer.
bool versAgent(ULONG_PTR code, const void* donnees = nullptr, DWORD taille = 0) {
  HWND a = agent();
  if (!a) return false;
  COPYDATASTRUCT cd{code, taille, const_cast<void*>(donnees)};
  DWORD_PTR r = 0;
  return SendMessageTimeoutW(a, WM_COPYDATA, WPARAM(g_fen), LPARAM(&cd), SMTO_ABORTIFHUNG, 1500, &r) != 0;
}

bool lireFichier(const std::wstring& chemin, std::string& texte) {
  FILE* f = nullptr;
  // Lecture partagée : l'agent écrit ses journaux en même temps (statistiques anonymes, retour d'essai).
  if (!(f = _wfsopen(chemin.c_str(), L"rb", _SH_DENYNO))) return false;
  char t[8192];
  texte.clear();
  for (size_t n; (n = fread(t, 1, sizeof t, f)) > 0;) texte.append(t, n);
  fclose(f);
  if (texte.compare(0, 3, "\xEF\xBB\xBF") == 0) texte.erase(0, 3);  // marque du Bloc-notes : JSON.parse la refuse
  return true;
}

// Les balayages à 3 ou 4 doigts de Windows : réglage jamais modifié (valeur absente) = Windows les garde.
std::string reglageWindows(const wchar_t* nom) {
  DWORD v = 0, taille = sizeof v;
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PrecisionTouchPad", nom,
                   RRF_RT_REG_DWORD, nullptr, &v, &taille) != ERROR_SUCCESS)
    return "null";
  return std::to_string(v);
}

constexpr wchar_t CLE_DEMARRAGE[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

// Le Gestionnaire des tâches (onglet Démarrage) et Paramètres › Applications › Démarrage ne retirent pas
// l'entrée Run : ils la marquent « désactivée » ici (premier octet impair). Retour d'essai :
// l'interrupteur doit montrer ce que Windows fera vraiment, pas seulement la présence de l'entrée.
constexpr wchar_t CLE_APPROUVE[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t CLE_DOIGTE[] = L"Software\\Doigte";

std::wstring minuscules(std::wstring s) {
  if (!s.empty()) CharLowerBuffW(s.data(), DWORD(s.size()));
  return s;
}

// « oui » : Doigté (cette copie) démarrera avec Windows ; « non » ; « bloque » : entrée présente mais
// désactivée dans le Gestionnaire des tâches ; « autre » : l'entrée lance une autre copie de Doigté.
std::string etatDemarrage(std::wstring* autre) {
  if (paquet::actif()) return paquet::etatDemarrage();  // Store : « oui », « non », « bloque », « politique », « erreur »
  wchar_t v[1024]{};
  DWORD t = sizeof v;
  if (RegGetValueW(HKEY_CURRENT_USER, CLE_DEMARRAGE, L"Doigte", RRF_RT_REG_SZ | RRF_NOEXPAND, nullptr, v, &t) != ERROR_SUCCESS)
    return "non";
  BYTE a[12]{};
  DWORD ta = sizeof a;
  if (RegGetValueW(HKEY_CURRENT_USER, CLE_APPROUVE, L"Doigte", RRF_RT_REG_BINARY, nullptr, a, &ta) == ERROR_SUCCESS &&
      ta >= 1 && (a[0] & 1))
    return "bloque";
  if (minuscules(v).find(minuscules(g_dossier + L"\\DoigteAgent.exe")) == std::wstring::npos) {
    *autre = v;
    return "autre";
  }
  return "oui";
}

DWORD lireDword(const wchar_t* nom) {
  DWORD v = 0, t = sizeof v;
  RegGetValueW(HKEY_CURRENT_USER, CLE_DOIGTE, nom, RRF_RT_REG_DWORD, nullptr, &v, &t);
  return v;
}
bool modeAdminActif() { return lireDword(L"ModeAdmin") == 1; }

bool changerDemarrage(bool oui) {  // la même entrée que « DoigteAgent.exe --demarrage-auto oui »
  HKEY k = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, CLE_DEMARRAGE, 0, KEY_SET_VALUE, &k)) return false;
  LONG r;
  if (oui) {
    std::wstring ligne = L"\"" + g_dossier + L"\\DoigteAgent.exe\" --demarrage";
    r = RegSetValueExW(k, L"Doigte", 0, REG_SZ, reinterpret_cast<const BYTE*>(ligne.c_str()),
                       DWORD((ligne.size() + 1) * sizeof(wchar_t)));
  } else {
    r = RegDeleteValueW(k, L"Doigte");
    if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
  }
  RegCloseKey(k);
  // Réactivé ici après une désactivation dans le Gestionnaire des tâches : on lève aussi sa marque, sinon
  // Windows continuerait de l'ignorer. Retiré : la marque, devenue sans objet, part avec l'entrée.
  if (r == ERROR_SUCCESS) RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_APPROUVE, L"Doigte");
  return r == ERROR_SUCCESS;
}

// Mode administrateur : « DoigteAgent.exe --mode-admin oui|non », lancé avec les droits administrateur
// (une confirmation de Windows). On attend sa fin sur un fil à part, pour ne pas figer la fenêtre.
constexpr UINT MSG_MODE_ADMIN = WM_APP + 3;
void message(const std::string& texte, bool erreur = false);
void demanderModeAdmin(bool oui) {
  if (paquet::actif()) {  // la page cache la ligne ; règle du Store : aucune élévation
    message("Le mode administrateur n'existe pas dans la version du Microsoft Store.", true);
    return;
  }
  std::wstring exe = g_dossier + L"\\DoigteAgent.exe";
  SHELLEXECUTEINFOW e{sizeof e};
  e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
  e.hwnd = g_fen;
  e.lpVerb = L"runas";
  e.lpFile = exe.c_str();
  e.lpParameters = oui ? L"--mode-admin oui" : L"--mode-admin non";
  e.lpDirectory = g_dossier.c_str();
  e.nShow = SW_HIDE;
  if (!ShellExecuteExW(&e)) {
    DWORD err = GetLastError();
    journal("mode administrateur : refusé (" + std::to_string(err) + ")");
    message(err == ERROR_CANCELLED ? "Mode administrateur : rien n'a changé (demande refusée dans la fenêtre de Windows)."
                                   : "Mode administrateur : impossible de lancer la demande (erreur " + std::to_string(err) + ").",
            err != ERROR_CANCELLED);
    return;
  }
  HANDLE p = e.hProcess;
  std::thread([p, oui] {
    DWORD code = 1;
    if (p && WaitForSingleObject(p, 30000) == WAIT_OBJECT_0) GetExitCodeProcess(p, &code);
    if (p) CloseHandle(p);
    PostMessageW(g_fen, MSG_MODE_ADMIN, oui, code);
  }).detach();
}

// L'état vu par cette fenêtre ; l'agent, s'il tourne, complète par sa propre réponse (pause).
// ---- Mises à jour (maj.h) ------------------------------------------------------------------------------------
// Ce que sait Doigté (vérification de l'agent ou de cette fenêtre), ajouté à l'état envoyé à la page.
// La tâche « Doigte-MiseAJour » existe-t-elle (créée par l'installeur) ? Lu une fois par ouverture de la fenêtre.
bool tacheMajPresente() {
  static int connu = -1;
  if (connu < 0) connu = tacheDoigte(false, L"Doigte-MiseAJour").etat == 1;
  return connu == 1;
}
std::string etatMaj() {
  return ",\"majSource\":" + std::string(maj::source().empty() ? "false" : "true") + ",\"majVersion\":" + jsonTexte(DOIGTE_VERSION_A) +
         ",\"majDispo\":" + jsonTexte(maj::disponible()) + ",\"majNotes\":" + jsonTexte(maj::lireTexte(L"MajNotes")) +
         ",\"majMinutes\":" + std::to_string(maj::minutesDepuis()) + ",\"majAuto\":" + (maj::automatique() ? "true" : "false") +
         ",\"majAutoPossible\":" + (tacheMajPresente() ? "true" : "false");
}
constexpr UINT MSG_VERS_PAGE = WM_APP + 6;  // lParam : std::string* à remettre à la page (depuis un autre fil)
void versPageDepuisFil(const std::string& json) {
  PostMessageW(g_fen, MSG_VERS_PAGE, 0, reinterpret_cast<LPARAM>(new std::string(json)));
}
// ---- Saisie d'un raccourci ------------------------------------------------------------------------------------
// Retour d'essai : dans un champ « touches », Win n'arrivait pas à la page et Windows agissait (menu
// Démarrer, Win+D…), comme Alt+Tab ou Alt+F4. Tant que la page signale un champ de raccourci actif, un crochet
// clavier capte la combinaison, l'écrit dans le champ et la retient : Windows ne la voit pas. Seules les
// touches réservées par Windows passent quand même (Win+L, Ctrl+Alt+Suppr). Maj et les touches seules restent
// à la page, pour écrire un raccourci à la main.
HHOOK g_crochetTouches = nullptr;
bool g_capCtrl = false, g_capAlt = false, g_capWin = false, g_capMaj = false, g_capWinSeul = false;
bool toucheSpeciale(DWORD vk) {
  return (vk >= VK_F1 && vk <= VK_F24) || vk == VK_SNAPSHOT || vk == VK_APPS || vk == VK_PAUSE ||
         (vk >= VK_VOLUME_MUTE && vk <= VK_MEDIA_PLAY_PAUSE);
}
void signalerTouches(const std::string& t) { versPageDepuisFil("{\"t\":\"touches-saisies\",\"valeur\":" + jsonTexte(t) + "}"); }
LRESULT CALLBACK crochetTouches(int code, WPARAM w, LPARAM l) {
  auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(l);
  if (code != HC_ACTION || (k->flags & LLKHF_INJECTED) || GetForegroundWindow() != g_fen)
    return CallNextHookEx(nullptr, code, w, l);
  bool bas = w == WM_KEYDOWN || w == WM_SYSKEYDOWN;
  DWORD vk = k->vkCode;
  switch (vk) {
    case VK_LCONTROL: case VK_RCONTROL: g_capCtrl = bas; if (bas) g_capWinSeul = false; return 1;
    case VK_LMENU: case VK_RMENU: g_capAlt = bas; if (bas) g_capWinSeul = false; return 1;
    case VK_LSHIFT: case VK_RSHIFT: g_capMaj = bas; return CallNextHookEx(nullptr, code, w, l);
    case VK_LWIN: case VK_RWIN:
      if (bas) {
        if (!g_capWin) g_capWinSeul = true;
        g_capWin = true;
      } else {
        g_capWin = false;
        if (g_capWinSeul) signalerTouches("Win");
        g_capWinSeul = false;
      }
      return 1;  // le menu Démarrer ne s'ouvre pas
  }
  if (!(g_capCtrl || g_capAlt || g_capWin || toucheSpeciale(vk))) return CallNextHookEx(nullptr, code, w, l);
  if (bas) {
    g_capWinSeul = false;
    std::string nom = nomTouche(vk);
    if (!nom.empty())
      signalerTouches(std::string(g_capCtrl ? "Ctrl+" : "") + (g_capAlt ? "Alt+" : "") + (g_capMaj ? "Maj+" : "") +
                      (g_capWin ? "Win+" : "") + nom);
  }
  return 1;
}
void saisieTouches(bool oui) {
  if (oui && !g_crochetTouches) {
    g_capCtrl = g_capAlt = g_capWin = g_capWinSeul = false;
    g_capMaj = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    g_crochetTouches = SetWindowsHookExW(WH_KEYBOARD_LL, crochetTouches, GetModuleHandleW(nullptr), 0);
  } else if (!oui && g_crochetTouches) {
    UnhookWindowsHookEx(g_crochetTouches);
    g_crochetTouches = nullptr;
  }
}
bool g_majEnCours = false;
// « Rechercher » (installer = false) ou « Installer la mise à jour » : la source est relue, puis l'installeur
// téléchargé, vérifié et ouvert. Son propre écran demande l'accord : rien ne s'installe sans qu'on le voie.
void travaillerMaj(bool installer) {
  if (g_majEnCours) return;
  g_majEnCours = true;
  std::thread([installer] {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    maj::Info r = maj::chercher();
    maj::noter(r);
    std::string rep;
    if (!r.ok) rep = "{\"t\":\"maj\",\"etat\":\"erreur\",\"erreur\":" + jsonTexte(r.erreur) + "}";
    else if (!installer || !r.nouvelle) rep = "{\"t\":\"maj\",\"etat\":\"" + std::string(r.nouvelle ? "dispo" : "a-jour") + "\"}";
    else {
      std::string erreur;
      std::wstring f = maj::preparer(r, erreur);
      if (f.empty()) rep = "{\"t\":\"maj\",\"etat\":\"erreur\",\"erreur\":" + jsonTexte(erreur) + "}";
      else {
        bool ok = INT_PTR(ShellExecuteW(nullptr, L"open", f.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
        rep = ok ? "{\"t\":\"maj\",\"etat\":\"lance\",\"version\":" + jsonTexte(r.version) + "}"
                 : "{\"t\":\"maj\",\"etat\":\"erreur\",\"erreur\":\"l'installeur n'a pas pu s'ouvrir\"}";
      }
    }
    CoUninitialize();
    journal("mise à jour : " + rep);
    versPageDepuisFil(rep);
  }).detach();
}

// ---- Statistiques anonymes (phase Bêta) ----------------------------------------------------------------------
// Rien n'est envoyé tout seul : sur demande, Doigté résume ses journaux, la personne relit le texte, puis choisit
// de le copier dans un ticket GitHub. Le résumé ne garde que des catégories et des nombres : ni programme, ni titre
// de fenêtre, ni nom de règle, ni heure (les actions inconnues deviennent « autre »).
std::vector<std::string> champsCsv(const std::string& ligne) {
  std::vector<std::string> c;
  size_t d = 0;
  for (size_t p; (p = ligne.find(';', d)) != std::string::npos; d = p + 1) c.push_back(ligne.substr(d, p - d));
  c.push_back(ligne.substr(d));
  if (!c.empty() && !c.back().empty() && c.back().back() == '\r') c.back().pop_back();
  return c;
}
std::string categorieAction(const std::string& a) {
  auto debut = [&](const char* p) { return a.rfind(p, 0) == 0; };
  if (debut("aucune")) {
    if (a.find("annulé") != std::string::npos) return "sans effet : geste annulé ou trop petit";
    if (a.find("pas de règle") != std::string::npos) return "sans effet : pas de règle à cet endroit";
    if (a.find("F11") != std::string::npos) return "sans effet : application hors liste F11";
    return "sans effet : autre raison";
  }
  static const char* connues[] = {"réduire", "agrandir", "moitié gauche", "moitié droite", "taille d'avant", "plein écran",
                                  "quitter le plein écran", "sortir du plein écran", "fermer l'onglet", "fermer", "forcer la fermeture",
                                  "touches", "lancer", "ouvrir", "macro"};
  for (const char* k : connues)
    if (debut(k)) return std::string(k) == "ouvrir" ? "rouvrir depuis la barre des tâches" : k;
  return "autre";
}
std::string versionWindows() {
  wchar_t v[64], b[16];
  DWORD t = sizeof v, u = 0, tu = sizeof u, tb = sizeof b;
  std::string r = "Windows";
  const wchar_t* cle = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
  if (RegGetValueW(HKEY_LOCAL_MACHINE, cle, L"DisplayVersion", RRF_RT_REG_SZ, nullptr, v, &t) == ERROR_SUCCESS) r += " " + utf8(v);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, cle, L"CurrentBuild", RRF_RT_REG_SZ, nullptr, b, &tb) == ERROR_SUCCESS) {
    r += " (build " + utf8(b);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, cle, L"UBR", RRF_RT_REG_DWORD, nullptr, &u, &tu) == ERROR_SUCCESS) r += "." + std::to_string(u);
    r += ")";
  }
  return r;
}
std::string rapportStatistiques() {
  std::string texte;
  if (!lireFichier(fichierDonnees(L"journal_gestes_v4.csv"), texte) || texte.empty())
    return "";
  static const std::set<std::string> GESTES = {"aucun", "glisser vers le haut", "glisser vers le bas", "glisser à gauche",
                                               "glisser à droite", "pincer", "resserrer (2e cran)", "écarter",
                                               "toucher", "toucher long"};
  static const std::set<std::string> ZONES_CONNUES = {"barre de titre", "haut du plein écran", "barre des tâches", "bureau",
                                              "application", "partout"};
  std::map<std::string, int> combos, sansEffet;
  std::vector<double> durees, analyses;
  std::string premier, dernier;
  int total = 0, reconnus = 0;
  size_t d = 0;
  for (size_t p; d < texte.size(); d = p + 1) {
    p = texte.find('\n', d);
    if (p == std::string::npos) p = texte.size();
    auto c = champsCsv(texte.substr(d, p - d));
    if (c.size() < 17 || c[1] == "doigts" || c[0].size() < 10 || !isdigit(static_cast<unsigned char>(c[0][0]))) continue;
    total++;
    if (premier.empty()) premier = c[0].substr(0, 10);
    dernier = c[0].substr(0, 10);
    std::string action = categorieAction(c[16]);
    if (action.rfind("sans effet", 0) == 0) { sansEffet[action.substr(13)]++; continue; }
    reconnus++;
    std::string geste = GESTES.count(c[2]) ? c[2] : "autre", zone = ZONES_CONNUES.count(c[3]) ? c[3] : "autre";
    std::string doigts = c[1].size() == 1 && c[1][0] >= '1' && c[1][0] <= '5' ? c[1] : "?";
    combos[doigts + " doigts · " + geste + " · " + zone + " → " + action]++;
    durees.push_back(atof(c[12].c_str()));
    analyses.push_back(atof(c[14].c_str()));
  }
  if (!total) return "";
  auto mediane = [](std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
  };
  char ligne[256];
  std::string r = "Doigté " DOIGTE_VERSION_A " · " + versionWindows() + "\n";
  r += "Période : " + premier + " → " + dernier + " · " + std::to_string(total) + " gestes, dont " + std::to_string(reconnus) + " suivis d'une action\n\n";
  r += "Gestes suivis d'une action :\n";
  std::vector<std::pair<int, std::string>> tri;
  for (auto& [k, n] : combos) tri.push_back({n, k});
  std::sort(tri.rbegin(), tri.rend());
  for (auto& [n, k] : tri) r += "  " + std::to_string(n) + " × " + k + "\n";
  if (!sansEffet.empty()) {
    r += "\nGestes sans effet :\n";
    for (auto& [k, n] : sansEffet) r += "  " + std::to_string(n) + " × " + k + "\n";
  }
  snprintf(ligne, sizeof ligne, "\nDurée médiane d'un geste : %.0f ms · analyse : %.1f µs par trame (médiane)\n", mediane(durees), mediane(analyses));
  r += ligne;
  std::string conso;
  if (lireFichier(fichierDonnees(L"conso_minutes.csv"), conso)) {
    std::vector<double> coeur, memoire;
    size_t e = 0;
    for (size_t p; e < conso.size(); e = p + 1) {
      p = conso.find('\n', e);
      if (p == std::string::npos) p = conso.size();
      auto c = champsCsv(conso.substr(e, p - e));
      if (c.size() < 8 || !isdigit(static_cast<unsigned char>(c[0].empty() ? 'x' : c[0][0]))) continue;
      coeur.push_back(atof(c[5].c_str()));
      memoire.push_back(atof(c[6].c_str()));
    }
    if (!coeur.empty()) {
      double somme = 0;
      for (double x : coeur) somme += x;
      snprintf(ligne, sizeof ligne, "Processeur : %.3f %% d'un cœur en moyenne · mémoire : %.1f Mo (médiane)\n", somme / coeur.size(), mediane(memoire));
      r += ligne;
    }
  }
  return r;
}

void envoyerEtat() {
  bool present = agent() != nullptr;
  bool admin = modeAdminActif();
  // Le mode administrateur tel qu'il est vraiment (retour d'essai) : la marque seule
  // pouvait dire « activé » alors que rien ne relançait Doigté en administrateur.
  std::string tache;
  if (admin) {
    InfoTache t = tacheDoigte(false);
    if (t.etat == 0) {  // supprimée dans le Planificateur de tâches : le mode n'existe plus
      journal("mode administrateur : la tâche planifiée a disparu, retour au mode normal");
      if (!lireDword(L"DemarrageAvantAdmin")) RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_DEMARRAGE, L"Doigte");
      RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_DOIGTE, L"DemarrageAvantAdmin");
      RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_DOIGTE, L"ModeAdmin");
      admin = false;
    } else {
      char code[16];
      sprintf_s(code, "0x%lX", static_cast<unsigned long>(t.resultat));
      tache = std::string(",\"tache\":") + (t.etat == 1 ? "true" : "null") +
              ",\"tacheDernier\":" + jsonTexte(utf8(dateTache(t.dernier))) + ",\"tacheCode\":\"" + code + "\"" +
              ",\"tacheAutre\":" + jsonTexte(t.etat == 1 && !tacheLance(t, g_dossier + L"\\DoigteAgent.exe") ? utf8(t.programme) : "");
    }
  }
  std::wstring autre;
  std::string dem = etatDemarrage(&autre);
  versPage(std::string("{\"t\":\"etat\",\"agent\":") + (present ? "true" : "false") +
           ",\"demarrage\":" + (dem == "oui" || admin ? "true" : "false") + ",\"demarrageEtat\":\"" + dem + "\"" +
           ",\"demarrageAutre\":" + jsonTexte(utf8(autre)) + ",\"modeAdmin\":" + (admin ? "true" : "false") + tache +
           ",\"windows3\":" + reglageWindows(L"ThreeFingerSlideEnabled") +
           ",\"windows4\":" + reglageWindows(L"FourFingerSlideEnabled") +
           ",\"tap3\":" + reglageWindows(L"ThreeFingerTapEnabled") + ",\"tap4\":" + reglageWindows(L"FourFingerTapEnabled") +
           ",\"paquet\":" + (paquet::actif() ? "true" : "false") + etatMaj() + "}");
  if (present) versAgent(REG_ETAT);
}

// Les programmes qui ont une fenêtre ouverte : pour proposer « dans quelle application ? ».
std::string applicationsOuvertes() {
  std::set<std::string> noms;
  EnumWindows(
      [](HWND h, LPARAM l) -> BOOL {
        if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) ||
            GetWindowTextLengthW(h) == 0)
          return TRUE;
        DWORD cache = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cache, sizeof cache)) && cache) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!p) return TRUE;
        wchar_t chemin[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, chemin, &n)) {
          const wchar_t* nom = wcsrchr(chemin, L'\\');
          std::string s = nomProgramme(utf8(nom ? nom + 1 : chemin));
          if (s != "doigtereglages.exe" && s != "msedgewebview2.exe" && s != "applicationframehost.exe")
            reinterpret_cast<std::set<std::string>*>(l)->insert(s);
        }
        CloseHandle(p);
        return TRUE;
      },
      LPARAM(&noms));
  std::string r = "[";
  for (const std::string& s : noms) r += (r.size() > 1 ? "," : "") + jsonTexte(s);
  return r + "]";
}

ULONGLONG dateFichier(const std::wstring& chemin) {
  WIN32_FILE_ATTRIBUTE_DATA a{};
  if (!GetFileAttributesExW(chemin.c_str(), GetFileExInfoStandard, &a)) return 0;
  return (ULONGLONG(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
}
ULONGLONG g_dateConnue = 0;  // date de regles.json la dernière fois que la page l'a reçu

// Envoie à la page regles.json tel qu'il est sur le disque, avec le verdict de l'agent (regles.h) :
// au chargement, après chaque enregistrement, à la demande, et dès qu'il change en dehors d'ici.
// La liste affichée est ainsi toujours celle que l'agent lit (correctif : un geste ajouté
// semblait absent de la liste).
void envoyerRegles(const char* source) {
  std::string contenu, erreur;
  bool existe = lireFichier(g_chemin, contenu);
  if (!existe) contenu = REGLES_PAR_DEFAUT;
  std::vector<Regle> rs;
  bool ok = lireRegles(contenu, rs, erreur);
  g_dateConnue = dateFichier(g_chemin);
  journal(std::string("regles.json → page (") + source + ") : " + (ok ? std::to_string(rs.size()) + " règles" : "ERREUR " + erreur));
  versPage("{\"t\":\"regles\",\"texte\":" + jsonTexte(contenu) + ",\"chemin\":" + jsonTexte(utf8(g_chemin)) +
           ",\"nouveau\":" + (existe ? "false" : "true") + ",\"ok\":" + (ok ? "true" : "false") +
           ",\"erreur\":" + jsonTexte(erreur) + ",\"source\":" + jsonTexte(source) + "}");
}

void message(const std::string& texte, bool erreur) {
  versPage("{\"t\":\"message\",\"texte\":" + jsonTexte(texte) + ",\"erreur\":" + (erreur ? "true" : "false") + "}");
}

// Écrit regles.json d'un seul bloc (fichier temporaire puis remplacement) : l'agent ne peut jamais
// lire un fichier à moitié écrit. « copie » : garder d'abord l'ancien dans regles.json.avant.
bool ecrireRegles(const std::string& texte, bool copie, std::string& erreur) {
  if (copie && GetFileAttributesW(g_chemin.c_str()) != INVALID_FILE_ATTRIBUTES)
    CopyFileW(g_chemin.c_str(), (g_chemin + L".avant").c_str(), FALSE);
  std::wstring tmp = g_chemin + L".tmp";
  FILE* f = nullptr;
  bool ok = !_wfopen_s(&f, tmp.c_str(), L"wb") && f;
  if (ok) {
    ok = fwrite(texte.data(), 1, texte.size(), f) == texte.size();
    ok = fclose(f) == 0 && ok;
  }
  ok = ok && MoveFileExW(tmp.c_str(), g_chemin.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  if (!ok) {
    erreur = "impossible d'écrire regles.json (erreur " + std::to_string(GetLastError()) + ")";
    DeleteFileW(tmp.c_str());
  }
  return ok;
}

void enregistrer(const std::string& texte) {
  std::vector<Regle> rs;
  std::string erreur;
  if (!lireRegles(texte, rs, erreur)) {  // ce que l'agent refuserait, on ne l'écrit pas
    versPage("{\"t\":\"enregistre\",\"ok\":false,\"erreur\":" + jsonTexte(erreur) + "}");
    return;
  }
  if (!ecrireRegles(texte, !g_copieFaite, erreur)) {  // la copie : le fichier d'avant cette session
    versPage("{\"t\":\"enregistre\",\"ok\":false,\"erreur\":" + jsonTexte(erreur) + "}");
    return;
  }
  g_copieFaite = true;
  bool agentPresent = versAgent(REG_RECHARGER);  // l'agent relit tout de suite et renvoie son résultat
  journal("regles.json enregistré (" + std::to_string(texte.size()) + " octets), agent " + (agentPresent ? "prévenu" : "absent"));
  versPage(std::string("{\"t\":\"enregistre\",\"ok\":true,\"agent\":") + (agentPresent ? "true" : "false") + "}");
  envoyerRegles("enregistre");
}

// Importer : un fichier choisi dans la boîte de dialogue de Windows, vérifié comme l'agent le lirait,
// qui remplace regles.json (l'ancien est gardé dans regles.json.avant).
void importer() {
  wchar_t nom[MAX_PATH] = L"";
  OPENFILENAMEW o{sizeof o};
  o.hwndOwner = g_fen;
  o.lpstrFilter = L"Règles Doigté (*.json)\0*.json\0Tous les fichiers\0*.*\0";
  o.lpstrFile = nom;
  o.nMaxFile = MAX_PATH;
  o.lpstrTitle = L"Importer des règles";
  o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (!GetOpenFileNameW(&o)) return;
  std::string texte, erreur;
  if (!lireFichier(nom, texte)) return message("Impossible de lire ce fichier.", true);
  std::vector<Regle> rs;
  if (!lireRegles(texte, rs, erreur)) return message("Fichier non importé : " + erreur + ".", true);
  if (!ecrireRegles(texte, true, erreur)) return message("Fichier non importé : " + erreur + ".", true);
  g_copieFaite = true;
  versAgent(REG_RECHARGER);
  journal("règles importées (" + std::to_string(rs.size()) + ")");
  envoyerRegles("import");
}

void exporter() {
  SYSTEMTIME t;
  GetLocalTime(&t);
  wchar_t nom[MAX_PATH];
  swprintf_s(nom, L"regles-doigte-%04d-%02d-%02d.json", t.wYear, t.wMonth, t.wDay);
  OPENFILENAMEW o{sizeof o};
  o.hwndOwner = g_fen;
  o.lpstrFilter = L"Règles Doigté (*.json)\0*.json\0";
  o.lpstrFile = nom;
  o.nMaxFile = MAX_PATH;
  o.lpstrDefExt = L"json";
  o.lpstrTitle = L"Exporter les règles";
  o.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (!GetSaveFileNameW(&o)) return;
  if (!CopyFileW(g_chemin.c_str(), nom, FALSE)) return message("Export impossible (erreur " + std::to_string(GetLastError()) + ").", true);
  const wchar_t* court = wcsrchr(nom, L'\\');
  message("Règles exportées : " + utf8(court ? court + 1 : nom) + ".");
}

// Toutes les 1,5 s : regles.json a-t-il changé en dehors de cette fenêtre (Bloc-notes, autre copie) ?
void surveillerFichier() {
  ULONGLONG d = dateFichier(g_chemin);
  if (!d || d == g_dateConnue) return;
  envoyerRegles("externe");
  versAgent(REG_RECHARGER);
}

// Retour d'essai : la fenêtre entière captait les gestes dès qu'elle était devant, si bien que sa
// barre de titre ne répondait plus aux gestes. L'agent reçoit maintenant l'encadré « 2 Geste » : seul un
// geste commencé dessus est décrit ; partout ailleurs (barre de titre comprise), les gestes agissent.
void majCapture() {
  bool voulue = g_captureVoulue && !IsRectEmpty(&g_captureZone);
  if (voulue == g_captureEnCours && (!voulue || EqualRect(&g_captureZone, &g_captureEnvoyee))) return;
  g_captureEnCours = voulue;
  if (voulue) {
    versAgent(REG_CAPTURE, &g_captureZone, sizeof g_captureZone);
    g_captureEnvoyee = g_captureZone;
  } else {
    versAgent(REG_FIN_CAPTURE);
    SetRectEmpty(&g_captureEnvoyee);
  }
}

void surMessagePage(const std::string& texte) {
  json::Valeur m;
  json::Erreur e;
  if (!json::lire(texte, m, e) || m.type != json::Valeur::Objet) return;
  std::string t = m.texte("t");
  journal("page → " + t);
  if (t == "charger") {
    g_pagePrete = true;
    versPage(std::string("{\"t\":\"theme\",\"mica\":") + (g_mica ? "true" : "false") + "}");
    envoyerRegles("charge");
    envoyerEtat();
    if (g_accueilDemande) {  // « --accueil » : la page est prête, l'accueil peut s'ouvrir
      g_accueilDemande = false;
      versPage("{\"t\":\"accueil\"}");
    }
    if (g_majDemande) {  // « --maj » : Général, ligne Mises à jour
      g_majDemande = false;
      versPage("{\"t\":\"aller-maj\"}");
    }
  } else if (t == "accueil-vu") {  // terminé ou passé : l'agent ne le proposera plus de lui-même
    DWORD un = 1;
    RegSetKeyValueW(HKEY_CURRENT_USER, CLE_DOIGTE, L"AccueilVu", REG_DWORD, &un, sizeof un);
  } else if (t == "recharger") {
    envoyerRegles("recharge");
    versAgent(REG_RECHARGER);
  } else if (t == "importer") {
    importer();
  } else if (t == "exporter") {
    exporter();
  } else if (t == "etat") {
    envoyerEtat();
  } else if (t == "enregistrer") {
    enregistrer(m.texte("texte"));
  } else if (t == "enregistreur") {  // assistant de macros : « debut », « pause », « reprise », « fin » (pas « enregistrer » : c'est la sauvegarde du fichier)
    std::string quoi = m.texte("quoi");
    if (!versAgent(REG_ENREGISTRER, quoi.data(), DWORD(quoi.size())) && quoi == "debut")
      versPage("{\"t\":\"enregistrement\",\"donnees\":{\"etapes\":[],\"fini\":true,\"erreur\":\"Doigté n'est pas lancé\"}}");
  } else if (t == "barre") {
    // Pendant l'enregistrement, la fenêtre devient une petite barre flottante en bas de l'écran (Pause,
    // Terminer), au-dessus des autres : on montre l'action dans l'application voulue, pas ici.
    bool actif = m.booleen("actif", false);
    if (actif && !g_modeBarre) {
      GetWindowRect(g_fen, &g_rectAvantBarre);
      g_modeBarre = true;
      UINT dpi = GetDpiForWindow(g_fen);
      MONITORINFO mi{sizeof mi};
      GetMonitorInfoW(MonitorFromWindow(g_fen, MONITOR_DEFAULTTONEAREST), &mi);
      int l = MulDiv(520, int(dpi), 96), hau = MulDiv(108, int(dpi), 96);
      int x = (mi.rcWork.left + mi.rcWork.right - l) / 2, y = mi.rcWork.bottom - hau - MulDiv(24, int(dpi), 96);
      if (IsZoomed(g_fen)) ShowWindow(g_fen, SW_RESTORE);
      SetWindowPos(g_fen, HWND_TOPMOST, x, y, l, hau, SWP_SHOWWINDOW);
    } else if (!actif && g_modeBarre) {
      g_modeBarre = false;
      const RECT& r = g_rectAvantBarre;
      SetWindowPos(g_fen, HWND_NOTOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_SHOWWINDOW);
      SetForegroundWindow(g_fen);
    }
  } else if (t == "essayer-macro") {
    // « Essayez ! » : la fenêtre s'efface pour que la macro agisse sur l'application d'avant ; l'agent la
    // joue un instant après, puis la fenêtre revient (fin-essai).
    g_essaiEnAttente = m.texte("regle");
    ShowWindow(g_fen, SW_MINIMIZE);
    SetTimer(g_fen, 7, 600, nullptr);
  } else if (t == "fenetre") {  // les boutons de la barre de titre de la page
    std::string quoi = m.texte("quoi");
    if (quoi == "reduire") ShowWindow(g_fen, SW_MINIMIZE);
    else if (quoi == "fermer") PostMessageW(g_fen, WM_CLOSE, 0, 0);
  } else if (t == "statistiques") {  // le résumé anonyme, à relire dans la page
    versPage("{\"t\":\"statistiques\",\"texte\":" + jsonTexte(rapportStatistiques()) + "}");
  } else if (t == "copier") {  // presse-papiers de Windows (la page n'y a pas accès elle-même)
    std::wstring w = maj::large(m.texte("texte"));
    bool ok = false;
    if (OpenClipboard(g_fen)) {
      EmptyClipboard();
      if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t))) {
        memcpy(GlobalLock(h), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(h);
        ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
        if (!ok) GlobalFree(h);
      }
      CloseClipboard();
    }
    versPage(std::string("{\"t\":\"copie\",\"ok\":") + (ok ? "true" : "false") + "}");
  } else if (t == "maj-auto") {  // « Installer automatiquement les mises à jour »
    bool oui = m.booleen("actif", false);
    if (oui) { DWORD un = 1; RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Doigte", L"MajAuto", REG_DWORD, &un, sizeof un); }
    else RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Doigte", L"MajAuto");
    envoyerEtat();
  } else if (t == "maj-chercher" || t == "maj-installer") {
    travaillerMaj(t == "maj-installer");
  } else if (t == "sans-echec") {  // « Réactiver les gestes de fermeture » (mode sans échec)
    versAgent(REG_SANS_ECHEC);
  } else if (t == "pause") {
    versAgent(REG_PAUSE);
  } else if (t == "capture") {
    // L'encadré arrive en pixels CSS ; × devicePixelRatio = pixels de la zone cliente (la vue la couvre).
    g_captureVoulue = m.booleen("actif", false);
    double r = m.nombre("echelle", 1);
    auto px = [&](const char* k) { return LONG(m.nombre(k, 0) * r + 0.5); };
    g_captureZone = {px("x"), px("y"), px("x") + px("l"), px("y") + px("h")};
    journal("encadré Geste : " + std::to_string(g_captureZone.left) + "," + std::to_string(g_captureZone.top) + " → " +
            std::to_string(g_captureZone.right) + "," + std::to_string(g_captureZone.bottom));
    majCapture();
  } else if (t == "saisie-touches") {  // un champ de raccourci prend ou perd le focus
    saisieTouches(m.booleen("actif", false));
  } else if (t == "applications") {
    versPage("{\"t\":\"applications\",\"liste\":" + applicationsOuvertes() + "}");
  } else if (t == "demarrage" && paquet::actif()) {  // Store : la tâche de démarrage du paquet
    bool oui = m.booleen("actif", false);
    std::string ed = paquet::changerDemarrage(oui);
    journal("démarrage avec Windows (paquet) : " + ed);
    if (ed == "bloque") message("Windows garde le démarrage coupé : il a été désactivé dans Paramètres › Applications › Démarrage. Réactivez-le là.", true);
    else if (ed == "politique") message("Le démarrage de Doigté est réglé par votre organisation.", true);
    else if (ed == "erreur") message("Impossible de modifier le démarrage avec Windows.", true);
    else message(ed == "oui" ? "Doigté démarrera avec Windows." : "Doigté ne démarrera plus avec Windows.");
    envoyerEtat();
  } else if (t == "demarrage") {
    bool ok = changerDemarrage(m.booleen("actif", false));
    journal(std::string("démarrage avec Windows : ") + (ok ? "modifié" : "ÉCHEC"));
    if (!ok) message("Impossible de modifier le démarrage avec Windows.", true);
    else message(m.booleen("actif", false) ? "Doigté démarrera avec Windows." : "Doigté ne démarrera plus avec Windows.");
    envoyerEtat();
  } else if (t == "mode-admin") {
    demanderModeAdmin(m.booleen("actif", false));
  } else if (t == "lancer-agent") {
    // En mode administrateur, on passe par la tâche planifiée (droits élevés, sans confirmation) ;
    // si Windows refuse, Doigté démarre au niveau normal plutôt que pas du tout.
    // (Doigté lancé au niveau normal passe lui-même la main à la tâche : le repli reste donc correct.)
    bool parTache = false;
    if (modeAdminActif()) {
      InfoTache l = tacheDoigte(true);
      parTache = l.etat == 1 && SUCCEEDED(l.lancement);
      char code[16];
      sprintf_s(code, "0x%08lX", static_cast<unsigned long>(l.etat == 1 ? l.lancement : l.erreur));
      journal(std::string("lancement par la tâche planifiée : ") + (parTache ? "fait" : "refusé") + " (" + code + ")");
    }
    if (!parTache)
      ShellExecuteW(nullptr, L"open", (g_dossier + L"\\DoigteAgent.exe").c_str(), nullptr, g_dossier.c_str(), SW_SHOWNORMAL);
    SetTimer(g_fen, 1, 1500, nullptr);  // le temps qu'il démarre, puis l'état est redemandé
    SetTimer(g_fen, 3, 4500, nullptr);  // et une seconde fois, s'il a dû passer la main à la tâche
  } else if (t == "relancer-admin") {
    // Mode administrateur réglé mais Doigté au niveau normal : la tâche lance un Doigté administrateur,
    // qui remplace de lui-même celui qui tourne. Aucune confirmation : elle a été donnée à l'activation.
    InfoTache l = tacheDoigte(true);
    bool ok = l.etat == 1 && SUCCEEDED(l.lancement);
    char code[16];
    sprintf_s(code, "0x%08lX", static_cast<unsigned long>(l.etat == 1 ? l.lancement : l.erreur));
    journal(std::string("relance en administrateur : ") + (ok ? "demandée" : "refusée") + " (" + code + ")");
    if (ok) message("Doigté redémarre en administrateur…");
    else message(std::string("Windows refuse de lancer la tâche planifiée (") + code +
                 "). Revenez au mode normal, puis réactivez le mode administrateur.", true);
    SetTimer(g_fen, 1, 1500, nullptr);
    SetTimer(g_fen, 3, 4500, nullptr);
  } else if (t == "ouvrir") {
    std::string quoi = m.texte("quoi");
    if (quoi == "pave") ShellExecuteW(nullptr, L"open", L"ms-settings:devices-touchpad", nullptr, nullptr, SW_SHOWNORMAL);
    else if (quoi == "fichier") ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + g_chemin + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    else if (quoi == "dossier") ShellExecuteW(nullptr, L"open", dossierDonnees().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    else if (quoi == "novice")  // l'essai avec un débutant (docs/NOVICES.md) : son résumé se colle dans ce formulaire
      ShellExecuteW(nullptr, L"open", L"https://github.com/KyllianFF/Doigte/issues/new?template=novice.yml", nullptr, nullptr, SW_SHOWNORMAL);
    else if (quoi == "statistiques")  // le formulaire de ticket du dépôt : la personne y colle le résumé qu'elle a relu
      ShellExecuteW(nullptr, L"open", L"https://github.com/KyllianFF/Doigte/issues/new?template=statistiques.yml", nullptr, nullptr, SW_SHOWNORMAL);
  }
}

std::wstring pageIntegree() {
  HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(10));  // 10 = RT_RCDATA
  if (!r) return L"<p>Page des réglages introuvable dans l'exécutable.</p>";
  const char* d = static_cast<const char*>(LockResource(LoadResource(nullptr, r)));
  std::string s(d, SizeofResource(nullptr, r));
  if (s.compare(0, 3, "\xEF\xBB\xBF") == 0) s.erase(0, 3);
  return large(s);
}

void appliquerTheme(HWND h);
void demarrerVue() {
  PWSTR local = nullptr;
  std::wstring donnees;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) donnees = std::wstring(local) + L"\\Doigte\\Reglages";
  CoTaskMemFree(local);
  if (paquet::actif()) donnees = paquet::dossierLocal() + L"\\Reglages";  // Store : dans le dossier du paquet
  // Retour d'essai : au pavé, toute l'interface « rebondissait » hors de son cadre en fin de
  // défilement. Le rebond élastique du moteur est coupé ici ; la page, elle, borne le défilement à sa zone.
  auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
  options->put_AdditionalBrowserArguments(L"--disable-features=ElasticOverscroll");
  HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, donnees.empty() ? nullptr : donnees.c_str(), options.Get(),
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          [](HRESULT res, ICoreWebView2Environment* env) -> HRESULT {
            if (FAILED(res) || !env) {
              MessageBoxW(g_fen, L"Le moteur WebView2 de Windows est introuvable. Il est fourni avec Windows 11 ; "
                                 L"sur Windows 10, installez « Microsoft Edge WebView2 Runtime ».",
                          L"Doigté · Réglages", MB_ICONERROR);
              DestroyWindow(g_fen);
              return S_OK;
            }
            return env->CreateCoreWebView2Controller(
                g_fen, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                           [](HRESULT res2, ICoreWebView2Controller* ctrl) -> HRESULT {
                             if (FAILED(res2) || !ctrl) return S_OK;
                             g_ctrl = ctrl;
                             g_ctrl->get_CoreWebView2(&g_vue);
                             appliquerTheme(g_fen);  // fond de la vue : celui de la page, clair ou sombre
                             ComPtr<ICoreWebView2Settings> s;
                             g_vue->get_Settings(&s);
                             s->put_IsStatusBarEnabled(FALSE);
                             // Retour d'essai : pas de menu « Retour, Actualiser, Enregistrer sous… » de navigateur.
                             s->put_AreDefaultContextMenusEnabled(FALSE);
                             s->put_AreDevToolsEnabled(wcsstr(GetCommandLineW(), L"--outils") != nullptr);
                             s->put_IsWebMessageEnabled(TRUE);
                             // Retour d'essai : pincer au-dessus des réglages zoomait toute la page.
                             // Ni Ctrl + molette, ni pincement : l'échelle reste celle de Windows.
                             s->put_IsZoomControlEnabled(FALSE);
                             ComPtr<ICoreWebView2Settings5> s5;
                             if (SUCCEEDED(s.As(&s5))) s5->put_IsPinchZoomEnabled(FALSE);
                             // La barre de titre de la page se déplace comme celle de Windows (CSS app-region: drag).
                             ComPtr<ICoreWebView2Settings9> s9;
                             if (SUCCEEDED(s.As(&s9))) s9->put_IsNonClientRegionSupportEnabled(TRUE);
                             g_ctrl->put_ZoomFactor(1.0);
                             RECT rc;
                             GetClientRect(g_fen, &rc);  // jusqu'au bord haut (voir WM_SIZE)
                             g_ctrl->put_Bounds(rc);
                             // La page ne va nulle part ailleurs, et n'ouvre aucune fenêtre.
                             g_vue->add_NavigationStarting(
                                 Callback<ICoreWebView2NavigationStartingEventHandler>(
                                     [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* a) -> HRESULT {
                                       if (g_pageChargee) a->put_Cancel(TRUE);
                                       g_pageChargee = true;
                                       return S_OK;
                                     }).Get(),
                                 nullptr);
                             g_vue->add_NewWindowRequested(
                                 Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                                     [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* a) -> HRESULT {
                                       a->put_Handled(TRUE);
                                       return S_OK;
                                     }).Get(),
                                 nullptr);
                             g_vue->add_WebMessageReceived(
                                 Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                     [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* a) -> HRESULT {
                                       LPWSTR j = nullptr;
                                       if (SUCCEEDED(a->get_WebMessageAsJson(&j)) && j) surMessagePage(utf8(j));
                                       CoTaskMemFree(j);
                                       return S_OK;
                                     }).Get(),
                                 nullptr);
                             g_vue->NavigateToString(pageIntegree().c_str());
                             return S_OK;
                           })
                           .Get());
          })
          .Get());
  if (FAILED(hr))
    MessageBoxW(g_fen, L"Le moteur WebView2 de Windows est introuvable.", L"Doigté · Réglages", MB_ICONERROR);
}


bool appsClair() {  // le thème des applications de Windows (la page suit le même, par prefers-color-scheme)
  DWORD v = 1, t = sizeof v;
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
               L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &t);
  return v != 0;
}

// Barre de titre claire ou sombre comme Windows, Mica derrière (Windows 11 ; ignoré ailleurs), et un
// fond de fenêtre de la couleur de la page pour qu'aucun éclair blanc ne passe au redimensionnement.
// Retour d'essai : Mica Alt derrière le shell et un plan de contenu opaque faisaient une cassure.
// Comme les Paramètres de Windows 11 : Mica (DWMSBT_MAINWINDOW) sous toute la fenêtre, et la page pose son contenu
// sur un calque translucide (voir reglages.html). Ancienne note : Mica Alt (DWMSBT_TABBEDWINDOW), plus contrasté que le Mica
// simple, derrière le shell (barre latérale et en-tête) ; la page garde son plan de contenu opaque. Il faut la
// transparence de Windows (Personnalisation › Couleurs) et Windows 11 22H2 ; sinon, tout reste opaque.
// Retour d'essai : « Effets de transparence » activé ne suffit pas. Windows coupe lui-même la
// transparence (économiseur d'énergie, sur batterie) sans changer ce réglage : la page passait en mode Mica
// (calques translucides) sur un fond que Windows ne dessinait plus, d'où un gris plat. L'état réel est celui
// d'UISettings.AdvancedEffectsEnabled ; le registre ne sert que si WinRT ne répond pas.
constexpr UINT MSG_EFFETS = WM_APP + 9;  // les effets de transparence de Windows ont changé (fil WinRT → fenêtre)
bool transparenceWindows() {
  static winrt::Windows::UI::ViewManagement::UISettings reglagesUi{nullptr};
  try {
    if (!reglagesUi) {
      reglagesUi = winrt::Windows::UI::ViewManagement::UISettings();
      reglagesUi.AdvancedEffectsEnabledChanged([](auto&&, auto&&) { if (g_fen) PostMessageW(g_fen, MSG_EFFETS, 0, 0); });
    }
    return reglagesUi.AdvancedEffectsEnabled();
  } catch (...) {
    DWORD v = 1, t = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &v, &t);
    return v != 0;
  }
}
void appliquerTheme(HWND h) {
  const bool clair = appsClair();
  BOOL sombre = !clair;
  DwmSetWindowAttribute(h, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &sombre, sizeof sombre);
  int fond = transparenceWindows() ? 2 /* DWMSBT_MAINWINDOW : Mica */ : 1 /* DWMSBT_NONE */;
  g_mica = fond == 2 && SUCCEEDED(DwmSetWindowAttribute(h, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &fond, sizeof fond));
  if (!g_mica) {
    fond = 1;
    DwmSetWindowAttribute(h, 38, &fond, sizeof fond);
  }
  // Mica : la zone cliente laisse passer le fond (cadre étendu, pinceau noir, vue transparente). Sinon, la
  // couleur du shell de la page, pour qu'aucun éclair blanc ne passe au redimensionnement.
  MARGINS m = g_mica ? MARGINS{-1, -1, -1, -1} : MARGINS{0, 0, 0, 0};
  DwmExtendFrameIntoClientArea(h, &m);
  COLORREF c = clair ? RGB(236, 238, 242) : RGB(8, 9, 12);
  HBRUSH pinceau = g_mica ? static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)) : CreateSolidBrush(c);
  HBRUSH ancien = reinterpret_cast<HBRUSH>(SetClassLongPtrW(h, GCLP_HBRBACKGROUND, LONG_PTR(pinceau)));
  if (ancien && ancien != GetStockObject(BLACK_BRUSH)) DeleteObject(ancien);
  ComPtr<ICoreWebView2Controller2> c2;
  if (g_ctrl && SUCCEEDED(g_ctrl.As(&c2)))
    c2->put_DefaultBackgroundColor(g_mica ? COREWEBVIEW2_COLOR{0, 0, 0, 0} : COREWEBVIEW2_COLOR{255, GetRValue(c), GetGValue(c), GetBValue(c)});
  if (g_pagePrete) versPage(std::string("{\"t\":\"theme\",\"mica\":") + (g_mica ? "true" : "false") + "}");
  InvalidateRect(h, nullptr, TRUE);
}


LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_GETMINMAXINFO: {  // en dessous, la mise en page deviendrait trop serrée
      auto* mm = reinterpret_cast<MINMAXINFO*>(l);
      UINT dpi = GetDpiForWindow(h);
      if (!g_modeBarre) mm->ptMinTrackSize = {MulDiv(760, int(dpi), 96), MulDiv(560, int(dpi), 96)};  // la barre d'enregistrement est plus petite
      // Retour d'essai : l'interface n'est pas faite pour un grand écran. Une taille maximale, et
      // jamais agrandie (même par un geste « Agrandir » de Doigté : ce serait cette taille, en haut à gauche).
      if (!g_modeBarre) mm->ptMaxTrackSize = mm->ptMaxSize = {MulDiv(LARGEUR_MAX, int(dpi), 96), MulDiv(HAUTEUR_MAX, int(dpi), 96)};
      return 0;
    }
    case WM_SETTINGCHANGE:  // passage de Windows en clair ou en sombre
      if (l && !wcscmp(reinterpret_cast<const wchar_t*>(l), L"ImmersiveColorSet")) appliquerTheme(h);
      break;
    case MSG_EFFETS:  // transparence coupée ou rétablie par Windows (économiseur d'énergie, Paramètres)
      appliquerTheme(h);
      return 0;
    // Barre de titre personnalisée (retour d'essai) : plus de légende Windows, la page dessine la sienne
    // (Réduire, Fermer) et WebView2 la rend déplaçable (app-region: drag). Les bords restent redimensionnables ; en
    // haut, une bande de BORD_HAUT pixels hors de la vue garde le redimensionnement par le haut.
    case WM_NCCALCSIZE:
      if (w) {
        auto* p = reinterpret_cast<NCCALCSIZE_PARAMS*>(l);
        LONG haut = p->rgrc[0].top;
        DefWindowProcW(h, m, w, l);
        p->rgrc[0].top = haut;
        return 0;
      }
      break;
    case WM_NCHITTEST: {
      LRESULT r = DefWindowProcW(h, m, w, l);
      if (r == HTCLIENT && !g_modeBarre) {
        POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(h, &pt);
        RECT c;
        GetClientRect(h, &c);
        int bord = bordHaut(h);
        // Retour d'essai : Réduire et Fermer doivent aller jusqu'au bord haut, comme ceux de Windows (on
        // les atteint en jetant le pointeur en haut à droite). La bande de redimensionnement s'arrête avant eux.
        int boutons = MulDiv(2 * 46, int(GetDpiForWindow(h)), 96);
        if (pt.y < bord && pt.x < c.right - boutons) return pt.x < bord * 2 ? HTTOPLEFT : HTTOP;
      }
      return r;
    }
    case WM_NCACTIVATE:  // retour d'essai : sans légende, Windows redessinait parfois une bande blanche en haut
      return DefWindowProcW(h, m, w, -1);  // -1 : l'état actif change, mais rien n'est repeint dans le cadre
    case WM_SYSCOMMAND:
      if ((w & 0xFFF0) == SC_MAXIMIZE) return 0;  // ni double-clic, ni Win + Haut
      break;
    case WM_ACTIVATE:  // la barre de titre de la page s'estompe quand la fenêtre n'est plus active
      if (g_pagePrete) versPage(std::string("{\"t\":\"actif\",\"oui\":") + (LOWORD(w) != WA_INACTIVE ? "true" : "false") + "}");
      break;
    case WM_SIZE:
      if (w == SIZE_MAXIMIZED) {  // agrandie malgré tout (par un autre programme) : on revient à la taille normale
        PostMessageW(h, WM_SYSCOMMAND, SC_RESTORE, 0);
        return 0;
      }
      if (g_ctrl) {
        RECT rc;
        GetClientRect(h, &rc);
        // Retour d'essai : la page va jusqu'au bord haut, sans bande au-dessus de Réduire et Fermer.
        // La zone de déplacement (app-region) laisse passer le pointeur à cette fenêtre, qui y garde le
        // redimensionnement par le haut (WM_NCHITTEST) ; les boutons, eux, restent à la page.
        g_ctrl->put_Bounds(rc);
      }
      return 0;
    case WM_DPICHANGED: {
      const RECT* r = reinterpret_cast<const RECT*>(l);
      SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case MSG_VERS_PAGE: {  // réponse d'un fil (mises à jour)
      std::unique_ptr<std::string> s(reinterpret_cast<std::string*>(l));
      g_majEnCours = false;
      if (g_pagePrete) versPage(*s);
      return 0;
    }
    case MSG_MAJ_OUVRIR:  // « DoigteReglages.exe --maj » (menu de l'icône) alors que cette fenêtre était ouverte
      if (g_pagePrete) versPage("{\"t\":\"aller-maj\"}");
      else g_majDemande = true;
      return 0;
    case MSG_ACCUEIL:  // « DoigteReglages.exe --accueil » alors que cette fenêtre était déjà ouverte
      if (g_pagePrete) versPage("{\"t\":\"accueil\"}");
      else g_accueilDemande = true;
      return 0;
    case MSG_MODE_ADMIN: {  // wParam : activé ou retiré ; lParam : code de sortie de « --mode-admin »
      bool oui = w != 0;
      DWORD code = DWORD(l);
      journal("mode administrateur " + std::string(oui ? "activé" : "retiré") + " : code " + std::to_string(code));
      if (code) {
        message("Mode administrateur : l'opération a échoué (code " + std::to_string(code) + ").", true);
      } else if (oui) {
        message("Mode administrateur activé : Doigté redémarre avec les droits administrateur.");
      } else {  // Doigté repart au niveau normal, lancé par cette fenêtre (elle-même au niveau normal)
        ShellExecuteW(nullptr, L"open", (g_dossier + L"\\DoigteAgent.exe").c_str(), nullptr, g_dossier.c_str(), SW_SHOWNORMAL);
        message("Mode administrateur retiré : Doigté tourne de nouveau avec les droits normaux.");
      }
      SetTimer(h, 1, 1500, nullptr);  // l'état est redemandé quand Doigté a redémarré
      SetTimer(h, 3, 4500, nullptr);
      envoyerEtat();
      return 0;
    }
    case WM_APP + 2:
      majCapture();
      return 0;
    case WM_TIMER:
      if (w == 2) {  // surveillance de regles.json
        if (g_pageChargee) surveillerFichier();
        return 0;
      }
      if (w == 7) {  // « Essayez ! » : la fenêtre s'est effacée, l'application d'avant a repris la main
        KillTimer(h, w);
        if (!versAgent(REG_ESSAYER_MACRO, g_essaiEnAttente.data(), DWORD(g_essaiEnAttente.size()))) {
          ShowWindow(h, SW_RESTORE);
          versPage("{\"t\":\"fin-essai\",\"donnees\":{\"ok\":false,\"raison\":\"Doigté n'est pas lancé\"}}");
        }
        return 0;
      }
      KillTimer(h, w);  // 1 : l'agent vient d'être lancé, l'état est redemandé
      envoyerEtat();
      return 0;
    case WM_COPYDATA: {  // réponse de l'agent : remise à la page juste après, hors de cet appel bloquant
      const auto* cd = reinterpret_cast<const COPYDATASTRUCT*>(l);
      if (!cd || cd->cbData > 65536) return FALSE;
      g_recus.push_back({cd->dwData, std::string(static_cast<const char*>(cd->lpData), cd->cbData)});
      PostMessageW(h, MSG_DE_AGENT, 0, 0);
      return TRUE;
    }
    case MSG_DE_AGENT: {
      auto recus = std::move(g_recus);
      g_recus.clear();
      for (auto& [code, texte] : recus) {
        journal("agent → " + std::to_string(code) + " " + texte);
        json::Valeur v;
        json::Erreur e;
        if (!json::lire(texte, v, e)) continue;  // seulement du JSON valide vers la page
        const char* t = code == REG_REPONSE_ETAT ? "etat-agent" : code == REG_REPONSE_RECHARGE ? "recharge"
                        : code == REG_GESTE                     ? "geste"
                        : code == REG_CONTACTS                  ? "contacts"
                        : code == REG_ANNONCE                   ? "annonce"
                        : code == REG_ENREGISTREMENT            ? "enregistrement"
                        : code == REG_FIN_ESSAI                 ? "fin-essai"
                                                                : nullptr;
        if (code == REG_FIN_ESSAI) {  // la macro d'essai est jouée : la fenêtre revient
          ShowWindow(h, SW_RESTORE);
          SetForegroundWindow(h);
        }
        if (t) versPage(std::string("{\"t\":\"") + t + "\",\"donnees\":" + texte + "}");
      }
      return 0;
    }
    case WM_CLOSE:
      if (g_captureEnCours) versAgent(REG_FIN_CAPTURE);
      g_captureEnCours = false;
      DestroyWindow(h);
      return 0;
    case WM_DESTROY:
      saisieTouches(false);
      if (g_ctrl) g_ctrl->Close();
      g_ctrl.Reset();
      g_vue.Reset();
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int montrer) {
  HANDLE unique = CreateMutexW(nullptr, TRUE, L"Local\\Doigte.Reglages");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {  // déjà ouverte : on la ramène devant
    if (HWND h = FindWindowW(L"DoigteReglages", nullptr)) {
      if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
      SetForegroundWindow(h);
      if (wcsstr(GetCommandLineW(), L"--accueil")) PostMessageW(h, MSG_ACCUEIL, 0, 0);
      if (wcsstr(GetCommandLineW(), L"--maj")) PostMessageW(h, MSG_MAJ_OUVRIR, 0, 0);
    }
    return 0;
  }
  g_accueilDemande = wcsstr(GetCommandLineW(), L"--accueil") != nullptr;
  g_majDemande = wcsstr(GetCommandLineW(), L"--maj") != nullptr;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  wchar_t chemin[MAX_PATH];
  GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  g_dossier = chemin;
  g_dossier.erase(g_dossier.find_last_of(L'\\'));
  // Le même fichier que l'agent, dans %APPDATA%\Doigte (repris d'à côté du programme s'il y était encore).
  std::wstring repris = reprendreAnciennesRegles();
  g_chemin = fichierDonnees(L"regles.json");
  if (wcsstr(GetCommandLineW(), L"--journal")) g_journal = _wfsopen(fichierDonnees(L"doigte_reglages.log").c_str(), L"a", _SH_DENYNO);
  journal("Doigté · Réglages : ouverture");
  if (!repris.empty()) journal("Règles reprises de " + utf8(repris));

  UINT dpi = GetDpiForSystem();
  WNDCLASSEXW wc{sizeof wc};
  wc.lpfnWndProc = proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = CreateSolidBrush(RGB(245, 246, 247));
  wc.lpszClassName = L"DoigteReglages";
  // L'icône de l'exécutable (src\icones\doigte.ico), aux bonnes tailles pour l'écran.
  wc.hIcon = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(101), IMAGE_ICON, GetSystemMetricsForDpi(SM_CXICON, dpi),
                                           GetSystemMetricsForDpi(SM_CYICON, dpi), 0));
  wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(101), IMAGE_ICON, GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                                             GetSystemMetricsForDpi(SM_CYSMICON, dpi), 0));
  RegisterClassExW(&wc);
  g_fen = CreateWindowExW(0, wc.lpszClassName, L"Doigté · Réglages", STYLE_FENETRE, CW_USEDEFAULT, CW_USEDEFAULT,
                          MulDiv(1180, int(dpi), 96), MulDiv(820, int(dpi), 96), nullptr, nullptr, inst, nullptr);
  if (!g_fen) return 1;
  appliquerTheme(g_fen);
  // CreateWindowEx rajoute d'office WS_CAPTION à une fenêtre « overlapped » : on le retire après coup.
  SetWindowLongW(g_fen, GWL_STYLE, LONG(STYLE_FENETRE));
  DWORD coins = 2;  // DWMWCP_ROUND : les coins arrondis de Windows 11, que le style sans légende ne donne plus de lui-même
  DwmSetWindowAttribute(g_fen, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &coins, sizeof coins);
  // Retour d'essai : rien au-dessus de Réduire et Fermer, pas même le liseré de 1 px que Windows 11
  // trace autour des fenêtres. L'ombre et les coins arrondis restent.
  COLORREF sansBord = 0xFFFFFFFE;  // DWMWA_COLOR_NONE
  DwmSetWindowAttribute(g_fen, 34 /* DWMWA_BORDER_COLOR */, &sansBord, sizeof sansBord);
  SetWindowPos(g_fen, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);  // sans la légende Windows
  SetTimer(g_fen, 2, 1500, nullptr);  // surveillance de regles.json (modifié dans le Bloc-notes, par exemple)
  ShowWindow(g_fen, montrer);
  UpdateWindow(g_fen);
  demarrerVue();

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  CoUninitialize();
  if (unique) CloseHandle(unique);
  return 0;
}
