// Doigté (nom de code GestureOS) : prototype de la phase 0.
//
// Ce prototype doit prouver trois choses sur un vrai pavé tactile de précision :
//   1. lire les contacts des doigts en Raw Input (HID), en arrière-plan ;
//   2. reconnaître écarter / pincer / glisser à 2 doigts, validés au relâchement
//      (revenir au neutre avant de lever les doigts annule) ;
//   3. neutraliser le défilement natif de Windows pendant un geste sur une barre de titre.
//
// Par défaut, il ne touche à aucune fenêtre : il écrit ce qu'il ferait.
// --agir exécute les actions du MVP, y compris la fermeture forcée (2e cran du pincement).

#define NOMINMAX  // pas de WIN32_LEAN_AND_MEAN : UIAutomation a besoin des en-têtes OLE complets
#define OEMRESOURCE  // OCR_NORMAL : la flèche système que le pointeur Doigté remplace pendant un geste
#include <windows.h>
#include <winternl.h>  // NTSTATUS, dont hidpi.h a besoin
#include <hidusage.h>
#include <hidpi.h>
#include <dwmapi.h>
#include <psapi.h>
#include <shellscalingapi.h>  // GetDpiForMonitor : la bulle à la bonne taille sur chaque écran
#include <UIAutomation.h>
#include <shlobj.h>     // SHGetKnownFolderPath, IShellWindows : identifiants d'application, lancement sans droits
#include <propkey.h>    // PKEY_AppUserModel_ID : à quel bouton de la barre des tâches une fenêtre appartient
#include <appmodel.h>   // GetApplicationUserModelId (applications du Store)
#include <exdisp.h>
#include <shldisp.h>
#include <sddl.h>       // ConvertSidToStringSidW : la tâche planifiée du mode administrateur
#include <tlhelp32.h>   // essais : retrouver le programme ouvert par --test-lancer

#include "maj.h"     // mises à jour : source, téléchargement vérifié (partagé avec la fenêtre de réglages)
#include "bureau.h"  // lancer au niveau normal depuis un programme élevé (partagé avec l'installeur)
#include "regles.h"  // regles.json : lecture et vérification, partagées avec la fenêtre de réglages
#include "tache.h"   // la tâche planifiée du mode administrateur, partagée avec la fenêtre de réglages
#include "demarrage_paquet.h"  // installé par le Store : la tâche de démarrage du paquet (WinRT)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <share.h>
#include <map>
#include <string>
#include <vector>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <deque>
#include <mutex>
#include <thread>
#include <array>
#include <memory>

namespace Gdiplus {  // gdiplus.h attend les macros min/max que NOMINMAX retire
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

#include "icones.h"  // le jeu d'icônes partagé (bulle, menu, fenêtre de réglages)

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "shcore.lib")
#pragma comment(lib, "uuid.lib")

namespace {

// --- Usages HID (Precision Touchpad) ---------------------------------------
constexpr USAGE PAGE_GENERIQUE = 0x01, PAGE_NUMERISEUR = 0x0D;
constexpr USAGE U_X = 0x30, U_Y = 0x31, U_PAVE = 0x05;
constexpr USAGE U_POINTE = 0x42, U_ID_CONTACT = 0x51, U_NB_CONTACTS = 0x54;

// --- Réglages du reconnaisseur (en largeurs de pavé) ------------------------
constexpr double SEUIL_ECARTER = 1.30;    // distance entre les doigts × 1,30
constexpr double SEUIL_PINCER = 0.75;     // distance × 0,75
constexpr double SEUIL_GLISSER = 0.12;    // 12 % de la largeur du pavé
constexpr double DOMINANCE = 1.5;         // un glissement : le déplacement l'emporte 1,5 fois sur la variation d'écart
constexpr double VARIATION_MIN = 0.05;    // un pincement : l'écart varie d'au moins 5 % de la largeur
// Le double cran se fait dans UN pincement par un SECOND SERRAGE
// (revu après des essais au pavé) : serrer = 1er cran (fermeture normale) ; desserrer un peu puis
// resserrer = 2e cran (fermeture forcée). Plus simple que « doigts joints et tenus 300 ms », et
// indépendant de la taille des doigts. Pour qu'un tremblement ne passe pas pour un second serrage,
// il faut rouvrir d'au moins g_relanceForcer, puis refermer d'autant. Constaté à l'essai : entre
// deux serrages, on ne desserre « qu'un peu », moins que les 7 mm (0,06) d'abord choisis. Ramené à
// 0,035 (≈ 4 mm sur un pavé de 117 mm). La courbe de chaque pincement est enregistrée
// (trace_pincements.csv) pour régler cette valeur sur de vrais mouvements.
double g_relanceForcer = 0.035;
constexpr double ECART_MIN = 0.03;        // évite un rapport énorme si les doigts sont collés
constexpr UINT DELAI_RELACHE_MS = 200;    // plus de données : on considère les doigts levés
constexpr UINT DELAI_NCHITTEST_MS = 50;   // une appli figée ne bloque jamais l'agent
constexpr UINT QUEUE_BOUCLIER_MS = 400;   // l'inertie du défilement continue après le relâchement
constexpr UINT_PTR MINUTEUR_RELACHE = 1, MINUTEUR_QUEUE = 2;

struct Options { bool agir = false, brut = false, repli = false, testBouclier = false, sansPointeur = false; } g_opt;
Reglages g_reglages;  // écran « Général » des réglages, lu dans regles.json (pointeur, 2e cran, liste F11)
double g_msPointeur = 0;  // temps passé à changer ou rétablir le pointeur (ventilation du coût)
bool g_unDoigt = false;   // la trame en cours ne portait qu'un doigt, hors geste : écartée tout de suite
double g_rapportPave = 0;  // hauteur/largeur du dernier pavé lu : les proportions du pavé miroir des réglages
double g_msImbrique = 0;  // temps des contextes, pointeurs et actions, à retirer de la lecture du pavé
#ifdef DOIGTE_AGENT  // DoigteAgent.exe (sans console) ; sinon le prototype de console DoigteProto.exe
constexpr bool AGENT = true;
#else
constexpr bool AGENT = false;
#endif
bool g_pause = false;  // pause d'urgence (Ctrl+Alt+Échap, menu de l'icône) : aucun geste n'est traité
HWND g_capture = nullptr;  // fenêtre de réglages qui attend un geste : il lui est envoyé au lieu d'être exécuté
// Retour d'essai : toute la fenêtre de réglages captait les gestes, si bien que sa propre barre
// de titre ne répondait plus. Seul l'encadré « 2 Geste » de l'éditeur capte : ses coordonnées (en
// pixels, relatives à la zone cliente de g_capture) arrivent avec REG_CAPTURE.
RECT g_captureZone{};
bool lancerCommeUtilisateur(const std::wstring& cible, const std::wstring& params, const std::wstring& dossier,
                            bool parLeBureau = false);
// Les programmes de Doigté (la fenêtre de réglages) : installé par le Store, lancés directement pour rester
// dans le paquet (mêmes données, même registre) ; sinon comme n'importe quel programme.
bool lancerDoigte(const std::wstring& exe, const std::wstring& params, const std::wstring& dossier) {
  if (paquet::actif())
    return INT_PTR(ShellExecuteW(nullptr, L"open", exe.c_str(), params.empty() ? nullptr : params.c_str(), dossier.c_str(),
                                 SW_SHOWNORMAL)) > 32;
  return lancerCommeUtilisateur(exe, params, dossier);
}

// Fenêtre de réglages (DoigteReglages.exe) ↔ Doigté : messages WM_COPYDATA, texte JSON en UTF-8.
// Le code est dans dwData ; wParam porte la fenêtre de l'expéditeur, à qui Doigté répond.
enum : ULONG_PTR { REG_ETAT = 1, REG_PAUSE = 2, REG_CAPTURE = 3, REG_FIN_CAPTURE = 4, REG_RECHARGER = 5, REG_SANS_ECHEC = 6,
                   REG_ENREGISTRER = 7, REG_ESSAYER_MACRO = 8,  // assistant de macros : enregistrer, essayer
                   REG_ENREGISTREMENT = 106, REG_FIN_ESSAI = 107,
                   REG_REPONSE_ETAT = 101, REG_REPONSE_RECHARGE = 102, REG_GESTE = 103,
                   REG_CONTACTS = 104,  // les doigts sur le pavé, en direct, pour le pavé miroir des réglages
                   REG_ANNONCE = 105 };  // un changement d'état à annoncer en toast dans la fenêtre de réglages
std::string jsonTexte(const std::string& s) {  // un texte entre guillemets, échappé pour JSON
  std::string r = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') r += '\\', r += char(c);
    else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); r += b; }
    else r += char(c);
  }
  return r + "\"";
}
void envoyerAuxReglages(HWND f, ULONG_PTR code, const std::string& json) {
  COPYDATASTRUCT cd{code, DWORD(json.size()), const_cast<char*>(json.data())};
  DWORD_PTR r = 0;
  SendMessageTimeoutW(f, WM_COPYDATA, 0, LPARAM(&cd), SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &r);
}

HWND g_hwnd = nullptr;
DWORD g_fil = 0;
IUIAutomation* g_uia = nullptr;

// --- Utilitaires -------------------------------------------------------------
std::string utf8(const wchar_t* w) {
  if (!w || !*w) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(n > 0 ? n - 1 : 0, '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}

double maintenantMs() {
  static LARGE_INTEGER f{};
  if (!f.QuadPart) QueryPerformanceFrequency(&f);
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return double(t.QuadPart) * 1000.0 / double(f.QuadPart);
}

// Chronomètre la portée où il vit et ajoute sa durée à un total (et au temps « imbriqué », qui sera
// retiré de la lecture du pavé pour ne pas compter deux fois).
struct Chrono {
  double& total;
  double& imbrique;
  double t0 = maintenantMs();
  ~Chrono() {
    double d = maintenantMs() - t0;
    total += d;
    imbrique += d;
  }
};

std::string horodatage() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  char b[32];
  snprintf(b, sizeof b, "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour,
           st.wMinute, st.wSecond);
  return b;
}

std::string cellule(const std::string& s) {
  if (s.find_first_of(";\"\r\n") == std::string::npos) return s;
  std::string r = "\"";
  for (char c : s) r += (c == '"') ? std::string("\"\"") : std::string(1, c);
  return r + "\"";
}

std::string nomExe(HWND w) {
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!p) return "?";
  wchar_t chemin[MAX_PATH];
  DWORD n = MAX_PATH;
  std::string r = "?";
  if (QueryFullProcessImageNameW(p, 0, chemin, &n)) {
    const wchar_t* base = wcsrchr(chemin, L'\\');
    r = utf8(base ? base + 1 : chemin);
    std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return char(tolower(c)); });
  }
  CloseHandle(p);
  return r;
}

// --- Écriture : console et journal sur un fil à part --------------------------
// Le fil d'entrée ne doit jamais attendre la console (un terminal peut être lent ou en pause).
// Il dépose les lignes dans une file ; si la file déborde, on jette plutôt que d'attendre.
enum Cible { CONSOLE = 0, JOURNAL = 1, TRACE = 2, CONSO = 3 };
struct Ligne { int cible; std::string texte; };
std::mutex g_mx;
std::condition_variable g_cv;
std::deque<Ligne> g_lignes;
bool g_finEcriture = false;
std::thread g_filEcriture;
FILE* g_journal = nullptr;
FILE* g_trace = nullptr;  // trace_pincements.csv : la courbe de l'écart entre les doigts de chaque pincement
FILE* g_conso = nullptr;  // conso_minutes.csv : processeur, mémoire et gestes de chaque minute
FILE* g_sortie = stdout;  // la console du prototype, ou doigte_agent.log pour l'agent (sans console)
constexpr size_t FILE_MAX = 2000;

void deposer(int cible, std::string s) {
  {
    std::lock_guard<std::mutex> v(g_mx);
    if (g_lignes.size() >= FILE_MAX) return;
    g_lignes.push_back({cible, std::move(s)});
  }
  g_cv.notify_one();
}

void ecrire(const char* fmt, ...) {
  char b[2048];
  va_list a;
  va_start(a, fmt);
  vsnprintf(b, sizeof b, fmt, a);
  va_end(a);
  deposer(false, b);
}

void boucleEcriture() {
  std::unique_lock<std::mutex> v(g_mx);
  for (;;) {
    g_cv.wait(v, [] { return g_finEcriture || !g_lignes.empty(); });
    while (!g_lignes.empty()) {
      Ligne l = std::move(g_lignes.front());
      g_lignes.pop_front();
      v.unlock();
      if (l.cible != CONSOLE) {
        if (FILE* f = l.cible == JOURNAL ? g_journal : l.cible == TRACE ? g_trace : g_conso) {
          fputs(l.texte.c_str(), f);
          fflush(f);
        }
      } else {
        if (g_sortie) fputs(l.texte.c_str(), g_sortie);
      }
      v.lock();
    }
    if (g_finEcriture) return;
  }
}

void arreterEcriture() {
  if (!g_filEcriture.joinable()) return;
  {
    std::lock_guard<std::mutex> v(g_mx);
    g_finEcriture = true;
  }
  g_cv.notify_one();
  g_filEcriture.join();
}

// --- Pavé tactile : description HID ----------------------------------------
struct Pave {
  bool ok = false;
  std::string nom;
  std::vector<BYTE> donnees;          // données préanalysées
  std::vector<USHORT> doigts;         // une collection liée par doigt
  bool aNbContacts = false;
  USHORT lcNbContacts = 0;
  LONG xMin = 0, xMax = 1, yMin = 0, yMax = 1;
  double hauteurSurLargeur = 1;
  double largeurMm = 0;  // largeur physique déclarée par le pavé (0 : inconnue)
  PHIDP_PREPARSED_DATA pp() { return reinterpret_cast<PHIDP_PREPARSED_DATA>(donnees.data()); }
};
std::map<HANDLE, Pave> g_paves;
double g_largeurMm = 0;  // celle du dernier pavé utilisé : pour afficher les écarts en millimètres

LONG maxLogique(const HIDP_VALUE_CAPS& v) {
  if (v.LogicalMax > v.LogicalMin) return v.LogicalMax;
  return LONG((1ull << std::min<USHORT>(v.BitSize, 31)) - 1);
}

// Unités HID : quartet 0 = système (1 : SI linéaire, en cm ; 3 : anglais linéaire, en pouces),
// quartet 1 = exposant de la longueur (1) ; UnitsExp = puissance de 10, sur 4 bits signés.
double largeurPhysiqueMm(const HIDP_VALUE_CAPS& v) {
  ULONG systeme = v.Units & 0xF, longueur = (v.Units >> 4) & 0xF;
  if (longueur != 1 || v.PhysicalMax <= v.PhysicalMin) return 0;
  int e = int(v.UnitsExp & 0xF);
  if (e > 7) e -= 16;
  double val = double(v.PhysicalMax - v.PhysicalMin) * std::pow(10.0, e);
  if (systeme == 1) return val * 10.0;
  if (systeme == 3) return val * 25.4;
  return 0;
}

// Test bloquant n° 2 (défini plus bas, avec la veille et les écrans).
bool noterSignaturePave(const std::string& cle, const std::string& signature, std::string* avant);
extern std::map<std::string, std::string> g_signaturesEnAttente;
extern std::string g_changementPave;
Pave* pave(HANDLE h) {
  if (auto it = g_paves.find(h); it != g_paves.end()) return it->second.ok ? &it->second : nullptr;
  Pave& p = g_paves[h];

  RID_DEVICE_INFO info{};
  info.cbSize = sizeof info;
  UINT n = sizeof info;
  if (GetRawInputDeviceInfoW(h, RIDI_DEVICEINFO, &info, &n) == UINT(-1) || info.dwType != RIM_TYPEHID ||
      info.hid.usUsagePage != PAGE_NUMERISEUR || info.hid.usUsage != U_PAVE)
    return nullptr;

  n = 0;
  GetRawInputDeviceInfoW(h, RIDI_DEVICENAME, nullptr, &n);
  std::wstring nom(n + 1, L'\0');
  if (n && GetRawInputDeviceInfoW(h, RIDI_DEVICENAME, nom.data(), &n) != UINT(-1)) p.nom = utf8(nom.c_str());

  n = 0;
  GetRawInputDeviceInfoW(h, RIDI_PREPARSEDDATA, nullptr, &n);
  if (!n) return nullptr;
  p.donnees.resize(n);
  if (GetRawInputDeviceInfoW(h, RIDI_PREPARSEDDATA, p.donnees.data(), &n) == UINT(-1)) return nullptr;

  HIDP_CAPS caps{};
  if (HidP_GetCaps(p.pp(), &caps) != HIDP_STATUS_SUCCESS) return nullptr;
  USHORT nv = caps.NumberInputValueCaps;
  std::vector<HIDP_VALUE_CAPS> vc(nv);
  if (nv && HidP_GetValueCaps(HidP_Input, vc.data(), &nv, p.pp()) != HIDP_STATUS_SUCCESS) return nullptr;

  std::map<USHORT, int> axes;  // bit 1 : X, bit 2 : Y
  LONG pxMin = 0, pxMax = 0, pyMin = 0, pyMax = 0;
  for (USHORT i = 0; i < nv; i++) {
    const HIDP_VALUE_CAPS& v = vc[i];
    USAGE u = v.IsRange ? v.Range.UsageMin : v.NotRange.Usage;
    if (v.UsagePage == PAGE_GENERIQUE && u == U_X) {
      axes[v.LinkCollection] |= 1;
      p.xMin = v.LogicalMin; p.xMax = maxLogique(v); pxMin = v.PhysicalMin; pxMax = v.PhysicalMax;
      p.largeurMm = largeurPhysiqueMm(v);
    } else if (v.UsagePage == PAGE_GENERIQUE && u == U_Y) {
      axes[v.LinkCollection] |= 2;
      p.yMin = v.LogicalMin; p.yMax = maxLogique(v); pyMin = v.PhysicalMin; pyMax = v.PhysicalMax;
    } else if (v.UsagePage == PAGE_NUMERISEUR && u == U_NB_CONTACTS) {
      p.aNbContacts = true;
      p.lcNbContacts = v.LinkCollection;
    }
  }
  for (auto& [lc, m] : axes)
    if (m == 3) p.doigts.push_back(lc);
  if (p.doigts.empty()) return nullptr;

  double r = (pxMax > pxMin && pyMax > pyMin)
                 ? double(pyMax - pyMin) / double(pxMax - pxMin)
                 : double(p.yMax - p.yMin) / double(std::max<LONG>(1, p.xMax - p.xMin));
  p.hauteurSurLargeur = r > 0 ? r : 1;
  g_rapportPave = p.hauteurSurLargeur;
  p.ok = true;
  g_largeurMm = p.largeurMm;
  ecrire("  Pavé : %s\n    %zu doigts au maximum, X %ld à %ld, Y %ld à %ld, hauteur/largeur %.2f, compte des contacts %s\n",
         p.nom.c_str(), p.doigts.size(), p.xMin, p.xMax, p.yMin, p.yMax, p.hauteurSurLargeur,
         p.aNbContacts ? "présent" : "absent");
  if (p.largeurMm > 0)
    ecrire("    largeur physique %.0f mm · 2e cran de fermeture : serrer, pause, serrer encore d'au moins %.3f (≈ %.0f mm)\n",
           p.largeurMm, g_relanceForcer, g_relanceForcer * p.largeurMm);
  else
    ecrire("    largeur physique non déclarée · 2e cran de fermeture : serrer, pause, serrer encore d'au moins %.3f\n",
           g_relanceForcer);
  // Test bloquant n° 2 : la description de ce modèle de pavé a-t-elle changé depuis la dernière fois (pilote mis à
  // jour) ? Alors pause et explication, plutôt que des contacts mal lus.
  char cle[32], sig[200];
  snprintf(cle, sizeof cle, "%04lX_%04lX", info.hid.dwVendorId, info.hid.dwProductId);
  snprintf(sig, sizeof sig, "%zu doigts · X %ld à %ld · Y %ld à %ld · %.0f mm · compte des contacts %s", p.doigts.size(),
           p.xMin, p.xMax, p.yMin, p.yMax, p.largeurMm, p.aNbContacts ? "oui" : "non");
  std::string avant;
  if (AGENT && noterSignaturePave(cle, sig, &avant)) {
    g_signaturesEnAttente[cle] = sig;
    g_changementPave = "La description du pavé tactile a changé (pilote mis à jour ?) : Doigté s'est mis en pause pour ne pas "
                       "mal lire vos doigts. Reprenez avec Ctrl + Alt + Échap ou le menu de l'icône ; si un geste est ensuite "
                       "mal reconnu, signalez-le.";
    ecrire("  ! Pavé %s : description changée.\n    avant : %s\n    après : %s\n    Doigté se met en pause ; la reprise "
           "retiendra la nouvelle description.\n", cle, avant.c_str(), sig);
  }
  return &p;
}

// --- Bouclier : hook souris bas niveau ------------------------------------------
// Constaté à l'essai : la souris s'est figée en faisant défiler le terminal du prototype.
// Cause : le hook était servi par le fil principal, qui écrivait aussi dans la console ; quand le
// terminal tardait à afficher, chaque événement souris du système attendait ce fil.
// Désormais : un fil qui ne fait QUE servir le hook, un hook posé seulement sur une barre de titre,
// et un retrait automatique au bout de 5 s quoi qu'il arrive.
constexpr UINT MSG_POSER = WM_APP + 1, MSG_RETIRER = WM_APP + 2;
constexpr UINT SECURITE_BOUCLIER_MS = 5000;

std::atomic<bool> g_bloquer{false};
std::atomic<bool> g_bouclierPose{false};
std::atomic<long> g_molVue{0}, g_molBloquee{0};
long g_bloqueeAvantQueue = 0;
DWORD g_filCrochet = 0;
HANDLE g_crochetPret = nullptr;

LRESULT CALLBACK crochetSouris(int code, WPARAM w, LPARAM l) {
  // Doit répondre en bien moins de 1 ms : aucune écriture, aucun appel système bloquant ici.
  if (code == HC_ACTION && (w == WM_MOUSEWHEEL || w == WM_MOUSEHWHEEL)) {
    g_molVue++;
    if (g_bloquer) {
      g_molBloquee++;
      return 1;
    }
  }
  return CallNextHookEx(nullptr, code, w, l);
}

DWORD WINAPI filCrochet(LPVOID) {
  MSG m;
  PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);  // crée la file de messages du fil
  SetEvent(g_crochetPret);
  HHOOK h = nullptr;
  UINT_PTR securite = 0;
  auto retirer = [&] {
    g_bloquer = false;
    if (h) UnhookWindowsHookEx(h);
    h = nullptr;
    g_bouclierPose = false;
    if (securite) KillTimer(nullptr, securite);
    securite = 0;
  };
  while (GetMessageW(&m, nullptr, 0, 0) > 0) {  // les rappels du hook sont servis ici
    if (m.message == MSG_POSER) {
      if (!h) h = SetWindowsHookExW(WH_MOUSE_LL, crochetSouris, GetModuleHandleW(nullptr), 0);
      if (!h) ecrire("  ! Impossible de poser le bouclier (erreur %lu)\n", GetLastError());
      g_bouclierPose = h != nullptr;
      g_bloquer = h != nullptr;
      if (securite) KillTimer(nullptr, securite);
      securite = SetTimer(nullptr, 0, SECURITE_BOUCLIER_MS, nullptr);
    } else if (m.message == MSG_RETIRER) {
      retirer();
    } else if (m.message == WM_TIMER && m.wParam == securite) {
      if (h) ecrire("  ! Bouclier retiré par sécurité après 5 s\n");
      retirer();
    } else {
      DispatchMessageW(&m);
    }
  }
  retirer();
  return 0;
}

void bouclier(bool poser) {
  if (!g_filCrochet) return;
  if (!poser) g_bloquer = false;  // effet immédiat, avant même que le fil traite le message
  PostThreadMessageW(g_filCrochet, poser ? MSG_POSER : MSG_RETIRER, 0, 0);
}

// --- Contexte : qu'y a-t-il sous le curseur au début du geste ? --------------
struct Contexte {
  std::string zone = "aucune";
  HWND racine = nullptr;
  std::string titre, exe, element;
  LRESULT hit = HTNOWHERE;
  DWORD pid = 0;
  std::string refusForcer;  // vide : la fermeture forcée est permise pour cette fenêtre
  IUIAutomationElement* el = nullptr;
  // Barre des tâches : le bouton d'application sous le pointeur, et les fenêtres qui lui appartiennent.
  // Retour d'essai : pincer sur un bouton fermait la barre des tâches elle-même (Windows
  // proposait alors d'arrêter l'ordinateur). Les actions visent désormais ces fenêtres, jamais la barre.
  bool boutonAppli = false;
  bool cibleAdmin = false;  // l'application du bouton tourne en administrateur : hors de portée (UIPI)
  std::vector<HWND> fenetresBouton;
  std::string trouveePar;  // « identifiant » (exact) ou « nom » (repli)
  bool estTitre() const { return zone.rfind("barre de titre", 0) == 0; }
  // L'onglet sous le pointeur (navigateur, Explorateur…) : pincer ne ferme que lui. ongletVise : un pincement y a
  // commencé ; le bouclier n'est posé qu'à ce moment, pour que deux doigts fassent toujours défiler la barre d'onglets.
  IUIAutomationElement* onglet = nullptr;
  bool ongletVise = false;
  void liberer() {
    if (el) el->Release();
    if (onglet) onglet->Release();
    el = onglet = nullptr;
  }
  bool estHautPleinEcran() const { return zone == "haut du plein écran"; }
  bool bouclierUtile() const { return estTitre() || estHautPleinEcran() || ongletVise; }
};

// Plein écran (F11, vidéo…) : la fenêtre couvre tout le moniteur, barre des tâches comprise, sans être
// « agrandie ». Une fenêtre agrandie avec barre des tâches masquée couvre aussi l'écran, mais IsZoomed
// la distingue : elle garde sa vraie barre de titre, où pincer doit continuer de fermer.
//
// Constaté à l'essai : la sonde n'a pas vu Brave en plein écran (2560×1600) alors que le geste,
// lui, l'a vu un peu plus tard. Hypothèse : passé en F11 depuis l'état agrandi, Brave reste « agrandi »
// pour Windows. Quand la barre des tâches est visible, une fenêtre agrandie ne couvre que la zone de
// travail : couvrir tout le moniteur suffit alors à prouver le plein écran. IsZoomed ne départage
// que le cas de la barre des tâches masquée.
bool pleinEcran(HWND r, RECT* moniteur) {
  if (IsIconic(r)) return false;
  MONITORINFO mi{sizeof mi};
  if (!GetMonitorInfoW(MonitorFromWindow(r, MONITOR_DEFAULTTONEAREST), &mi)) return false;
  RECT f{};
  if (FAILED(DwmGetWindowAttribute(r, DWMWA_EXTENDED_FRAME_BOUNDS, &f, sizeof f))) GetWindowRect(r, &f);
  *moniteur = mi.rcMonitor;
  bool couvre = f.left <= mi.rcMonitor.left && f.top <= mi.rcMonitor.top && f.right >= mi.rcMonitor.right &&
                f.bottom >= mi.rcMonitor.bottom;
  if (!couvre) return false;
  bool barreVisible = !EqualRect(&mi.rcWork, &mi.rcMonitor);
  return barreVisible || !IsZoomed(r);
}

LRESULT testerZone(HWND w, POINT pt) {
  DWORD_PTR res = HTNOWHERE;
  if (!SendMessageTimeoutW(w, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y), SMTO_ABORTIFHUNG, DELAI_NCHITTEST_MS, &res))
    return -99;  // figée ou trop lente
  return LRESULT(res);
}

LRESULT zoneEffective(HWND h, HWND r, POINT pt) {
  LRESULT hit = testerZone(h, pt);
  for (HWND w = h; hit == HTTRANSPARENT && w != r;) {
    w = GetParent(w);
    if (!w) break;
    hit = testerZone(w, pt);
  }
  // Retour d'essai : rien ne marchait sur la barre de titre de Paramètres. Dans les applications
  // du Store, le contenu (Windows.UI.Core.CoreWindow) répond « contenu » jusqu'en haut ; seul le cadre
  // qui l'héberge (ApplicationFrameWindow) sait où est sa barre de titre. On ne lui pose la question que
  // dans ce cas précis : ailleurs, la racine peut répondre « barre de titre » partout (Windows Terminal).
  if (hit == HTCLIENT && h != r) {
    wchar_t cl[64]{};
    GetClassNameW(r, cl, 64);
    if (!wcscmp(cl, L"ApplicationFrameWindow") && testerZone(r, pt) == HTCAPTION) hit = HTCAPTION;
  }
  return hit;
}

bool dansBandeHaute(HWND r, POINT pt, int hauteur = 32) {
  if (IsIconic(r)) return false;
  RECT f{};
  if (FAILED(DwmGetWindowAttribute(r, DWMWA_EXTENDED_FRAME_BOUNDS, &f, sizeof f))) GetWindowRect(r, &f);
  int bande = MulDiv(hauteur, int(GetDpiForWindow(r)), 96);
  return pt.y >= f.top && pt.y < f.top + bande;
}

// Garde-fous du 2e cran : jamais l'Explorateur (la barre des tâches
// disparaîtrait), ni l'hôte des applis du Store (il les porte toutes), ni un processus système, ni une
// application administrateur (droits insuffisants), ni Doigté lui-même. Dans ces cas, le 2e cran se
// comporte comme le 1er : fermeture normale.
void completerForcer(Contexte& c) {
  if (!c.racine) return;
  GetWindowThreadProcessId(c.racine, &c.pid);
  static const char* proteges[] = {"explorer.exe", "applicationframehost.exe", "dwm.exe", "csrss.exe",
                                   "winlogon.exe", "lsass.exe", "services.exe", "smss.exe", "wininit.exe",
                                   "svchost.exe", "sihost.exe", "shellexperiencehost.exe",
                                   "startmenuexperiencehost.exe", "searchhost.exe", "textinputhost.exe"};
  if (!g_reglages.forcer) { c.refusForcer = "désactivé dans les réglages"; return; }
  if (c.pid == GetCurrentProcessId()) { c.refusForcer = "c'est Doigté lui-même"; return; }
  for (const char* p : proteges)
    if (c.exe == p) { c.refusForcer = c.exe + " est protégé"; return; }
  HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, c.pid);
  if (!h) { c.refusForcer = "droits insuffisants (application administrateur ?)"; return; }
  CloseHandle(h);
}

std::vector<HWND> fenetresDuBouton(IUIAutomationElement* el, const std::string& nomBouton, bool* boutonAppli,
                                   std::string* trouveePar);  // plus bas, avec « rouvrir »
bool fenetreInaccessible(HWND w, std::string* exe);              // plus bas, avec la bulle

// --- Onglets : pincer un onglet ne ferme que lui ------------------------------------------------------------
// Les programmes dont le haut de la fenêtre porte des onglets qui se ferment. Une liste, car ailleurs un « onglet »
// peut être autre chose : ceux du ruban d'Office, par exemple, ne se ferment pas.
bool appliAOnglets(const std::string& exe) {
  static const char* connues[] = {"chrome.exe", "msedge.exe", "brave.exe", "opera.exe", "vivaldi.exe", "firefox.exe",
                                  "explorer.exe", "windowsterminal.exe", "notepad.exe"};
  for (const char* x : connues)
    if (exe == x) return true;
  return false;
}

// L'onglet sous ce point (à libérer), ou nullptr. Le bouton Fermer d'un onglet fait partie de l'onglet.
IUIAutomationElement* ongletSous(POINT pt) {
  if (!g_uia) return nullptr;
  IUIAutomationElement* cur = nullptr;
  IUIAutomationTreeWalker* marche = nullptr;
  g_uia->get_ControlViewWalker(&marche);
  if (FAILED(g_uia->ElementFromPoint(pt, &cur))) cur = nullptr;
  for (int i = 0; cur && i < 6; i++) {
    CONTROLTYPEID type = 0;
    cur->get_CurrentControlType(&type);
    if (type == UIA_TabItemControlTypeId) break;
    IUIAutomationElement* parent = nullptr;
    if (marche && type != UIA_WindowControlTypeId && type != UIA_DocumentControlTypeId && i < 5) marche->GetParentElement(cur, &parent);
    cur->Release();
    cur = parent;
  }
  if (marche) marche->Release();
  if (cur) return cur;
  // Explorateur, Terminal, Bloc-notes : la barre d'onglets est un îlot dans sa propre fenêtre, que ElementFromPoint ne
  // détaille pas toujours. On cherche alors, dans cet îlot seulement, l'onglet dont le rectangle contient le point.
  HWND h = WindowFromPoint(pt);
  wchar_t classe[128]{};
  if (h) GetClassNameW(h, classe, 128);
  if (!wcsstr(classe, L"DesktopChildSiteBridge") && !wcsstr(classe, L"DesktopWindowContentBridge")) return nullptr;
  IUIAutomationElement *ilot = nullptr, *trouve = nullptr;
  IUIAutomationCondition* cond = nullptr;
  IUIAutomationElementArray* liste = nullptr;
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_I4;
  v.lVal = UIA_TabItemControlTypeId;
  if (SUCCEEDED(g_uia->ElementFromHandle(h, &ilot)) && ilot &&
      SUCCEEDED(g_uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &cond)) && cond &&
      SUCCEEDED(ilot->FindAll(TreeScope_Descendants, cond, &liste)) && liste) {
    int n = 0;
    liste->get_Length(&n);
    for (int i = 0; i < n && !trouve; i++) {
      IUIAutomationElement* e = nullptr;
      RECT z{};
      if (FAILED(liste->GetElement(i, &e)) || !e) continue;
      if (SUCCEEDED(e->get_CurrentBoundingRectangle(&z)) && PtInRect(&z, pt)) trouve = e;
      else e->Release();
    }
  }
  if (liste) liste->Release();
  if (cond) cond->Release();
  if (ilot) ilot->Release();
  return trouve;
}

// Ferme cet onglet : son bouton Fermer d'abord, reconnu par son identifiant (son nom dépend de la langue). Sinon (onglet
// trop étroit pour montrer son bouton, Firefox), le clic du milieu, qui ferme un onglet dans tous ces programmes ; et
// seulement si le pointeur est encore sur ce même onglet.
bool fermerOnglet(IUIAutomationElement* onglet, std::string* comment) {
  IUIAutomationCondition* cond = nullptr;
  IUIAutomationElementArray* boutons = nullptr;
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_I4;
  v.lVal = UIA_ButtonControlTypeId;
  bool ok = false;
  if (SUCCEEDED(g_uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &cond)) && cond &&
      SUCCEEDED(onglet->FindAll(TreeScope_Descendants, cond, &boutons)) && boutons) {
    int n = 0;
    boutons->get_Length(&n);
    for (int i = 0; i < n && !ok; i++) {
      IUIAutomationElement* b = nullptr;
      if (FAILED(boutons->GetElement(i, &b)) || !b) continue;
      BSTR id = nullptr, classe = nullptr;
      b->get_CurrentAutomationId(&id);
      b->get_CurrentClassName(&classe);
      if ((id && wcsstr(id, L"Close")) || (classe && wcsstr(classe, L"Close"))) {
        IUIAutomationInvokePattern* inv = nullptr;
        if (SUCCEEDED(b->GetCurrentPatternAs(UIA_InvokePatternId, __uuidof(IUIAutomationInvokePattern),
                                             reinterpret_cast<void**>(&inv))) && inv) {
          HRESULT hr = inv->Invoke();
          ok = SUCCEEDED(hr);
          if (!ok) ecrire("    onglet : le bouton Fermer a refusé (0x%08lX)\n", static_cast<unsigned long>(hr));
          inv->Release();
        }
      }
      SysFreeString(id);
      SysFreeString(classe);
      b->Release();
    }
  }
  if (boutons) boutons->Release();
  if (cond) cond->Release();
  if (ok) return *comment = "bouton Fermer", true;
  POINT pt;
  GetCursorPos(&pt);
  BOOL meme = FALSE;
  if (IUIAutomationElement* ici = ongletSous(pt)) {
    g_uia->CompareElements(ici, onglet, &meme);
    ici->Release();
  }
  if (!meme) return *comment = "le pointeur n'est plus sur cet onglet", false;
  INPUT in[2]{};
  in[0].type = in[1].type = INPUT_MOUSE;
  in[0].mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
  in[1].mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
  *comment = "clic du milieu";
  return SendInput(2, in, sizeof(INPUT)) == 2;
}

Contexte resoudreContexte() {
  Contexte c;
  POINT pt;
  GetCursorPos(&pt);
  HWND h = WindowFromPoint(pt);
  if (!h) return c;
  HWND r = GetAncestor(h, GA_ROOT);
  c.racine = r;
  wchar_t classe[128]{}, titre[256]{};
  GetClassNameW(r, classe, 128);
  GetWindowTextW(r, titre, 256);
  c.titre = utf8(titre);
  c.exe = nomExe(r);
  completerForcer(c);

  if (!wcscmp(classe, L"Shell_TrayWnd") || !wcscmp(classe, L"Shell_SecondaryTrayWnd")) {
    c.zone = "barre des tâches";
    if (g_uia && SUCCEEDED(g_uia->ElementFromPoint(pt, &c.el)) && c.el) {
      BSTR b = nullptr;
      if (SUCCEEDED(c.el->get_CurrentName(&b)) && b) {
        c.element = utf8(b);
        SysFreeString(b);
      }
    }
    // Les actions de fenêtre visent l'application du bouton survolé, jamais la barre elle-même ; sans
    // bouton d'application (zone vide, horloge, icônes près de l'horloge), elles ne font rien.
    c.fenetresBouton = fenetresDuBouton(c.el, c.element, &c.boutonAppli, &c.trouveePar);
    c.pid = 0;
    c.refusForcer.clear();
    if (c.fenetresBouton.empty()) {
      c.racine = nullptr;
    } else {
      c.racine = c.fenetresBouton.front();
      c.exe = nomExe(c.racine);
      GetWindowTextW(c.racine, titre, 256);
      c.titre = utf8(titre);
      completerForcer(c);
      std::string e;
      c.cibleAdmin = fenetreInaccessible(c.racine, &e);
    }
    return c;
  }
  if (!wcscmp(classe, L"Progman") || !wcscmp(classe, L"WorkerW")) {
    c.zone = "bureau";
    return c;
  }

  // En plein écran, il n'y a plus de barre de titre : les 32 px du haut de l'écran deviennent une zone
  // à part, où seul pincer agit (sortir du plein écran). Ailleurs, c'est le contenu de l'application,
  // même si elle répond HTCAPTION (Windows Terminal le fait) : aucun geste de barre de titre en plein écran.
  // Constaté à l'essai : la vue des tâches (Win+Tab), qui appartient à explorer.exe, couvre tout
  // l'écran et passait pour un plein écran, où pincer en haut aurait envoyé F11. Pour explorer.exe,
  // seule une fenêtre de l'Explorateur de fichiers (CabinetWClass) peut être en plein écran.
  bool coucheDuShell = c.exe == "explorer.exe" && wcscmp(classe, L"CabinetWClass") != 0;
  if (RECT mon{}; !coucheDuShell && pleinEcran(r, &mon)) {
    c.hit = zoneEffective(h, r, pt);
    c.zone = pt.y < mon.top + MulDiv(32, int(GetDpiForWindow(r)), 96) ? "haut du plein écran" : "application";
    return c;
  }

  // Seule la fenêtre sous le point fait foi. On ne remonte au parent que si elle répond
  // HTTRANSPARENT (« pas moi »). Constaté à l'essai : en reposant la question à la racine
  // quand l'enfant répondait HTCLIENT, Windows Terminal (dont la racine répond HTCAPTION partout)
  // faisait passer tout son texte pour une barre de titre ; défiler vers le bas réduisait la fenêtre.
  c.hit = zoneEffective(h, r, pt);

  std::string exeAdmin;
  if (c.hit == HTCAPTION) c.zone = "barre de titre";
  else if (c.hit == -99 && fenetreInaccessible(r, &exeAdmin)) c.zone = "fenêtre administrateur";  // UIPI, pas figée
  else if (c.hit == -99) c.zone = "application figée";
  else if (g_opt.repli && c.hit == HTCLIENT && dansBandeHaute(r, pt)) c.zone = "barre de titre (repli)";
  else c.zone = "application";
  // UI Automation n'est interrogée que dans la bande des onglets : jamais sur le contenu d'une page web.
  if (g_reglages.ongletSeul && (c.hit == HTCAPTION || c.hit == HTCLIENT) && appliAOnglets(c.exe) && dansBandeHaute(r, pt, 48))
    c.onglet = ongletSous(pt);
  return c;
}

// --- Sonde : comment chaque fenêtre répond au test de zone, de haut en bas ------
HWND enfantProfond(HWND r, POINT ecran) {
  HWND cur = r;
  for (int i = 0; i < 16; i++) {
    POINT p = ecran;
    ScreenToClient(cur, &p);
    HWND c = ChildWindowFromPointEx(cur, p, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT);
    if (!c || c == cur) break;
    cur = c;
  }
  return cur;
}

void sonder(const char* exe) {
  struct Ctx { const char* exe; std::vector<HWND> f; } ctx{exe, {}};
  EnumWindows([](HWND w, LPARAM l) -> BOOL {
    auto* c = reinterpret_cast<Ctx*>(l);
    if (IsWindowVisible(w) && !IsIconic(w) && nomExe(w) == c->exe && GetWindowTextLengthW(w) > 0) c->f.push_back(w);
    return TRUE;
  }, reinterpret_cast<LPARAM>(&ctx));
  if (ctx.f.empty()) printf("Aucune fenêtre visible pour %s\n", exe);
  for (HWND r : ctx.f) {
    RECT f{};
    if (FAILED(DwmGetWindowAttribute(r, DWMWA_EXTENDED_FRAME_BOUNDS, &f, sizeof f))) GetWindowRect(r, &f);
    wchar_t cr[128]{}, t[128]{};
    GetClassNameW(r, cr, 128);
    GetWindowTextW(r, t, 128);
    printf("\n%s · classe %s · « %s » · %ld×%ld\n  y   | enfant sous le point            | zone enfant | zone racine | décision\n", exe,
           utf8(cr).c_str(), utf8(t).c_str(), f.right - f.left, f.bottom - f.top);
    RECT mon{};
    bool pe = pleinEcran(r, &mon);
    if (pe) printf("  (fenêtre en plein écran : seuls les 32 px du haut de l'écran comptent, pour en sortir)\n");
    int ys[] = {4, 12, 20, 28, 36, 44, 52, 64, 80, 100, 140, 200, 300};
    for (int dy : ys) {
      POINT pt{f.left + (f.right - f.left) / 2, f.top + dy};
      if (pt.y >= f.bottom) break;
      HWND h = enfantProfond(r, pt);
      wchar_t ch[128]{};
      GetClassNameW(h, ch, 128);
      LRESULT z = zoneEffective(h, r, pt);
      printf("  %-3d | %-31.31s | %11lld | %11lld | %s\n", dy, h == r ? "(la racine)" : utf8(ch).c_str(),
             (long long)testerZone(h, pt), (long long)(h == r ? 0 : testerZone(r, pt)),
             pe ? (pt.y < mon.top + MulDiv(32, int(GetDpiForWindow(r)), 96) ? "haut du plein écran" : "application")
                : (z == HTCAPTION ? "barre de titre" : "application"));
    }
  }
}

// Liste les boutons de la barre des tâches et les actions UI Automation qu'ils acceptent.
void sonderBarre() {
  if (!g_uia) return;
  HWND tb = FindWindowW(L"Shell_TrayWnd", nullptr);
  IUIAutomationElement* racine = nullptr;
  IUIAutomationCondition* tout = nullptr;
  IUIAutomationElementArray* els = nullptr;
  if (!tb || FAILED(g_uia->ElementFromHandle(tb, &racine)) || !racine) return;
  g_uia->CreateTrueCondition(&tout);
  // Windows 11 : les boutons vivent dans un îlot XAML que FindAll ne parcourt pas ; ElementFromPoint, si.
  RECT rb{};
  GetWindowRect(tb, &rb);
  std::vector<IUIAutomationElement*> vus;
  for (LONG x = rb.left + 8; x < rb.right; x += 24) {
    IUIAutomationElement* e = nullptr;
    if (FAILED(g_uia->ElementFromPoint(POINT{x, (rb.top + rb.bottom) / 2}, &e)) || !e) continue;
    bool deja = false;
    for (auto* v : vus) {
      BOOL meme = FALSE;
      g_uia->CompareElements(v, e, &meme);
      deja |= meme != FALSE;
    }
    if (deja) e->Release();
    else vus.push_back(e);
  }
  int n = int(vus.size());
  printf("Barre des tâches : %d éléments distincts sous la ligne médiane\n", n);
  struct { PATTERNID id; const char* nom; } motifs[] = {{UIA_InvokePatternId, "Invoke"},
                                                        {UIA_TogglePatternId, "Toggle"},
                                                        {UIA_ExpandCollapsePatternId, "ExpandCollapse"},
                                                        {UIA_SelectionItemPatternId, "SelectionItem"},
                                                        {UIA_LegacyIAccessiblePatternId, "LegacyIAccessible"}};
  for (int i = 0; i < n; i++) {
    IUIAutomationElement* e = vus[i];
    BSTR nom = nullptr, classe = nullptr, id = nullptr;
    e->get_CurrentName(&nom);
    e->get_CurrentClassName(&classe);
    e->get_CurrentAutomationId(&id);
    if (nom && *nom) {
      std::string m;
      for (auto& p : motifs) {
        IUnknown* u = nullptr;
        if (SUCCEEDED(e->GetCurrentPattern(p.id, &u)) && u) {
          m += std::string(m.empty() ? "" : ", ") + p.nom;
          u->Release();
        }
      }
      printf("  %s | classe=%s | id=%s | %s\n", utf8(nom).c_str(), utf8(classe).c_str(), utf8(id).c_str(), m.c_str());
    }
    SysFreeString(nom);
    SysFreeString(classe);
    SysFreeString(id);
    e->Release();
  }
  if (els) els->Release();
  if (tout) tout->Release();
  racine->Release();
}

// --- Actions ------------------------------------------------------------------
enum class Geste { Aucun, Ecarter, Pincer, PincerFort, Haut, Bas, Gauche, Droite, Toucher, ToucherLong,
                   HautGauche, HautDroite, BasGauche, BasDroite };  // diagonales : retour d'essai
// Toucher : posés puis levés en moins de 250 ms ; toucher long : immobiles au moins 700 ms, validé au
// relâchement comme les autres gestes. « Immobiles » : moins de 0,03 largeur de pavé (≈ 3,5 mm) de
// déplacement et de variation d'écart pendant tout le geste.
constexpr double TOUCHER_MAX_MS = 250, TOUCHER_LONG_MS = 700, TOUCHER_IMMOBILE = 0.03;
// Au relâchement : un geste resté « aucun » devient un toucher ou un toucher long s'il est resté immobile.
inline Geste gesteAuRelachement(Geste candidat, int phaseSerrage, double depMax, double varMax, double dureeMs) {
  if (candidat != Geste::Aucun || phaseSerrage != 0 || depMax >= TOUCHER_IMMOBILE || varMax >= TOUCHER_IMMOBILE) return candidat;
  if (dureeMs < TOUCHER_MAX_MS) return Geste::Toucher;
  if (dureeMs >= TOUCHER_LONG_MS) return Geste::ToucherLong;
  return Geste::Aucun;  // entre les deux : ni bref ni long, on ne devine pas
}

const char* nomGeste(Geste g) {
  switch (g) {
    case Geste::Ecarter: return "écarter";
    case Geste::Pincer: return "pincer";
    case Geste::PincerFort: return "resserrer (2e cran)";
    case Geste::Haut: return "glisser vers le haut";
    case Geste::Bas: return "glisser vers le bas";
    case Geste::Gauche: return "glisser à gauche";
    case Geste::Droite: return "glisser à droite";
    case Geste::Toucher: return "toucher";
    case Geste::ToucherLong: return "toucher long";
    case Geste::HautGauche: return "glisser en haut à gauche";
    case Geste::HautDroite: return "glisser en haut à droite";
    case Geste::BasGauche: return "glisser en bas à gauche";
    case Geste::BasDroite: return "glisser en bas à droite";
    default: return "aucun";
  }
}


bool connuPourF11(const std::string& exe) {
  for (const std::string& e : g_reglages.pleinEcran)
    if (exe == e) return true;
  return false;
}

// Taille de chaque fenêtre avant sa première mise en moitié d'écran, pour pouvoir y revenir.
std::map<HWND, WINDOWPLACEMENT> g_avantMoitie;
std::map<HWND, RECT> g_rectMoitie;  // la moitié où Doigté a placé la fenêtre (position « normale »)
// Où Doigté a placé la fenêtre : 0 moitié gauche, 1 moitié droite, 2 quart haut gauche, 3 haut droite,
// 4 bas gauche, 5 bas droite, 6 centrée, 7 rétrécie. Refaire le même geste rend la taille d'avant.
std::map<HWND, int> g_coteMoitie;

// La fenêtre est-elle toujours dans la moitié où Doigté l'a mise ? Si on l'a déplacée ou
// redimensionnée à la main depuis, ce n'est plus une moitié. On compare le rectangle à l'écran ;
// agrandie ou réduite entre-temps, on ne peut pas le vérifier : on garde le souvenir.
bool aUneTailleAvantMoitie(HWND w) {
  auto it = g_avantMoitie.find(w);
  if (it == g_avantMoitie.end()) return false;
  bool toujours = IsWindow(w) != FALSE;
  if (toujours && !IsZoomed(w) && !IsIconic(w)) {
    RECT f{};
    auto r = g_rectMoitie.find(w);
    toujours = r != g_rectMoitie.end() && GetWindowRect(w, &f) && std::abs(f.left - r->second.left) <= 4 &&
               std::abs(f.top - r->second.top) <= 4 && std::abs(f.right - r->second.right) <= 4 &&
               std::abs(f.bottom - r->second.bottom) <= 4;
  }
  if (!toujours) {
    g_avantMoitie.erase(it);
    g_rectMoitie.erase(w);
  }
  return toujours;
}

// Où est la fenêtre ? -1 : nulle part de connu (ou agrandie, ou réduite) ; sinon la position ci-dessus.
int coteMoitie(HWND w) {
  if (IsZoomed(w) || IsIconic(w) || !aUneTailleAvantMoitie(w)) return -1;
  return g_coteMoitie[w];
}

bool retablirAvantMoitie(HWND w) {
  WINDOWPLACEMENT wp = g_avantMoitie[w];
  g_avantMoitie.erase(w);
  g_rectMoitie.erase(w);
  wp.showCmd = SW_SHOWNORMAL;  // toujours la taille normale d'avant, jamais agrandie
  wp.flags = SWP_ASYNCWINDOWPOS;  // sans attendre que l'application ait fini de se redessiner
  return SetWindowPlacement(w, &wp) != FALSE;
}

// Le rectangle visible voulu pour une position, dans la zone de travail de l'écran de la fenêtre.
RECT rectAncrage(int code, const RECT& z, const RECT& visible, int pourcent) {
  LONG l = z.left, t = z.top, r = z.right, b = z.bottom, mx = l + (r - l) / 2, my = t + (b - t) / 2, W = r - l, H = b - t;
  auto centre = [&](LONG w, LONG h) { w = std::min(w, W), h = std::min(h, H); return RECT{l + (W - w) / 2, t + (H - h) / 2, l + (W - w) / 2 + w, t + (H - h) / 2 + h}; };
  switch (code) {
    case 0: return {l, t, mx, b};
    case 1: return {mx, t, r, b};
    case 2: return {l, t, mx, my};
    case 3: return {mx, t, r, my};
    case 4: return {l, my, mx, b};
    case 5: return {mx, my, r, b};
    case 6: return centre(visible.right - visible.left, visible.bottom - visible.top);  // même taille, au centre
    default: return centre(W * pourcent / 100, H * 85 / 100);  // rétrécie : une colonne de lecture, centrée
  }
}

// Place une fenêtre de taille normale à une position, sans attendre l'application (SWP_ASYNCWINDOWPOS).
bool placerAncrage(HWND w, int code, int pourcent = 60) {
  MONITORINFO mi{sizeof mi};
  if (!GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi)) return false;
  RECT z = mi.rcWork;
  RECT fen{}, cadre{};
  GetWindowRect(w, &fen);
  bool dwm = SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &cadre, sizeof cadre));
  RECT cible = rectAncrage(code, z, dwm ? cadre : fen, pourcent);
  if (dwm) {
    // Corrige les bordures invisibles de Windows 10/11 pour que la fenêtre touche les bords.
    cible.left -= cadre.left - fen.left;
    cible.top -= cadre.top - fen.top;
    cible.right += fen.right - cadre.right;
    cible.bottom += fen.bottom - cadre.bottom;
  }
  bool ok = SetWindowPos(w, nullptr, cible.left, cible.top, cible.right - cible.left, cible.bottom - cible.top,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS) != FALSE;
  if (ok) g_rectMoitie[w] = cible, g_coteMoitie[w] = code;
  return ok;
}

// Une fenêtre agrandie ou réduite doit d'abord revenir à sa taille normale pour que ses bordures
// invisibles soient les bonnes. Mesuré sur un vrai pavé : attendre ce retour bloquait
// Doigté 70 à 110 ms. On le demande sans attendre, puis on vérifie toutes les 15 ms (au plus 25 fois).
struct MoitieEnAttente { HWND w = nullptr; int code = 0, pourcent = 60, essais = 0; } g_moitieEnAttente;
UINT_PTR g_minuteurMoitie = 0;

void CALLBACK surMinuteurMoitie(HWND, UINT, UINT_PTR id, DWORD) {
  auto& m = g_moitieEnAttente;
  if (IsWindow(m.w) && (IsZoomed(m.w) || IsIconic(m.w)) && ++m.essais < 25) return;
  KillTimer(nullptr, id);
  g_minuteurMoitie = 0;
  if (IsWindow(m.w)) placerAncrage(m.w, m.code, m.pourcent);
  m.w = nullptr;
}

bool ancrer(HWND w, int code, int pourcent = 60) {
  if (!g_avantMoitie.count(w)) {  // gauche puis droite, ou un coin puis un autre : on garde la taille d'origine
    WINDOWPLACEMENT wp{sizeof wp};
    if (GetWindowPlacement(w, &wp)) g_avantMoitie[w] = wp;
  }
  if (IsZoomed(w) || IsIconic(w)) {
    ShowWindowAsync(w, SW_RESTORE);
    g_moitieEnAttente = {w, code, pourcent, 0};
    if (g_minuteurMoitie) KillTimer(nullptr, g_minuteurMoitie);
    g_minuteurMoitie = SetTimer(nullptr, 0, 15, surMinuteurMoitie);
    return g_minuteurMoitie != 0;
  }
  return placerAncrage(w, code, pourcent);
}
bool moitie(HWND w, bool gauche) { return ancrer(w, gauche ? 0 : 1); }

// « Brave - 1 fenêtre en cours d'exécution épinglé » → « brave » ; on cherche une fenêtre principale
// dont le titre contient ce nom ou dont le programme porte ce nom. L'ordre d'EnumWindows suit le
// premier plan : la plus récente l'emporte, et une fenêtre réduite passe devant une fenêtre visible.
HWND fenetreDuBouton(const std::string& nomBouton) {
  std::string nom = nomBouton.substr(0, nomBouton.find(" - "));
  std::transform(nom.begin(), nom.end(), nom.begin(), [](unsigned char ch) { return char(tolower(ch)); });
  if (nom.empty()) return nullptr;
  // Constaté à l'essai : « Terminal » n'a ni le titre (« cmd - … ») ni le programme
  // (windowsterminal.exe) à l'identique. On accepte aussi un nom de programme qui CONTIENT le nom du
  // bouton, sans espaces ni tirets, dès 4 lettres : « terminal » ⊂ « windowsterminal ».
  std::string compact;
  for (char ch : nom)
    if (ch != ' ' && ch != '-') compact += ch;
  struct Ctx { std::string nom, compact; HWND reduite = nullptr, visible = nullptr; } ctx{nom, compact};
  EnumWindows([](HWND w, LPARAM l) -> BOOL {
    auto* c = reinterpret_cast<Ctx*>(l);
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) || GetWindowTextLengthW(w) == 0) return TRUE;
    wchar_t t[256]{};
    GetWindowTextW(w, t, 256);
    std::string titre = utf8(t), exe = nomExe(w);
    std::transform(titre.begin(), titre.end(), titre.begin(), [](unsigned char ch) { return char(tolower(ch)); });
    std::string programme = exe.size() > 4 ? exe.substr(0, exe.size() - 4) : exe;  // sans « .exe »
    bool ok = titre.find(c->nom) != std::string::npos || exe == c->nom + ".exe" ||
              (c->compact.size() >= 4 && programme.find(c->compact) != std::string::npos);
    if (ok && IsIconic(w) && !c->reduite) c->reduite = w;
    if (ok && !IsIconic(w) && !c->visible) c->visible = w;
    return TRUE;
  }, reinterpret_cast<LPARAM>(&ctx));
  return ctx.reduite ? ctx.reduite : ctx.visible;
}

std::wstring minuscules(std::wstring s) {
  if (!s.empty()) CharLowerBuffW(s.data(), DWORD(s.size()));
  return s;
}

std::wstring cheminProcessus(DWORD pid) {
  std::wstring r;
  if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
    wchar_t c[MAX_PATH * 2];
    DWORD n = DWORD(std::size(c));
    if (QueryFullProcessImageNameW(h, 0, c, &n)) r.assign(c, n);
    CloseHandle(h);
  }
  return r;
}

// L'identifiant d'application (AppUserModelID) d'une fenêtre : celui qu'elle déclare elle-même (Brave,
// les cadres des applications du Store), sinon celui de son paquet (applications du Store). Vide pour
// la plupart des programmes classiques : la barre des tâches les reconnaît alors à leur chemin.
std::wstring idAppliFenetre(HWND w, DWORD pid) {
  std::wstring id;
  IPropertyStore* ps = nullptr;
  if (SUCCEEDED(SHGetPropertyStoreForWindow(w, IID_PPV_ARGS(&ps))) && ps) {
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(ps->GetValue(PKEY_AppUserModel_ID, &v)) && v.vt == VT_LPWSTR && v.pwszVal) id = v.pwszVal;
    PropVariantClear(&v);
    ps->Release();
  }
  if (!id.empty()) return id;
  if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
    wchar_t t[APPLICATION_USER_MODEL_ID_MAX_LENGTH]{};
    UINT32 n = APPLICATION_USER_MODEL_ID_MAX_LENGTH;
    if (GetApplicationUserModelId(h, &n, t) == ERROR_SUCCESS) id = t;
    CloseHandle(h);
  }
  return id;
}

// « {6D809377-…}\LocalSend\localsend_app.exe » (dossier connu + chemin) → chemin complet ; sinon tel quel.
std::wstring cheminDeLId(const std::wstring& id) {
  if (id.size() > 38 && id[0] == L'{' && id[37] == L'}') {
    GUID g;
    PWSTR p = nullptr;
    if (SUCCEEDED(CLSIDFromString(id.substr(0, 38).c_str(), &g)) && SUCCEEDED(SHGetKnownFolderPath(g, 0, nullptr, &p))) {
      std::wstring r = std::wstring(p) + id.substr(38);
      CoTaskMemFree(p);
      return r;
    }
    CoTaskMemFree(p);
  }
  return id;
}

// Les fenêtres d'un bouton de la barre des tâches. Windows 11 donne à chaque bouton d'application un
// identifiant « Appid: … » : celui que la barre a calculé pour ses fenêtres. On retrouve ainsi exactement
// les fenêtres du groupe. Faute d'identifiant reconnu (programme qui déclare le sien sans l'afficher sur
// ses fenêtres, Discord par exemple), on retombe sur le nom du bouton, limité à une seule fenêtre.
std::vector<HWND> fenetresDuBouton(IUIAutomationElement* el, const std::string& nomBouton, bool* boutonAppli,
                                   std::string* trouveePar) {
  *boutonAppli = false;
  trouveePar->clear();
  if (!el || nomBouton.empty()) return {};
  std::wstring id, classe;
  BSTR b = nullptr;
  if (SUCCEEDED(el->get_CurrentAutomationId(&b)) && b) {
    id = b;
    SysFreeString(b);
  }
  b = nullptr;
  if (SUCCEEDED(el->get_CurrentClassName(&b)) && b) {
    classe = b;
    SysFreeString(b);
  }
  bool appid = id.rfind(L"Appid: ", 0) == 0;
  *boutonAppli = appid || classe.find(L"TaskList") != std::wstring::npos;
  if (!*boutonAppli) return {};  // Démarrer, Recherche, horloge, icônes près de l'horloge : pas une application

  std::vector<HWND> r;
  if (appid) {
    struct Ctx { std::wstring id, chemin; std::vector<HWND>* r; } ctx{minuscules(id.substr(7)), {}, &r};
    ctx.chemin = minuscules(cheminDeLId(id.substr(7)));
    EnumWindows([](HWND w, LPARAM l) -> BOOL {
      auto* c = reinterpret_cast<Ctx*>(l);
      if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) || GetWindowTextLengthW(w) == 0) return TRUE;
      if (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
      DWORD masque = 0;  // masquée par l'application elle-même (cadre d'appli du Store en sommeil) : ignorée
      if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &masque, sizeof masque)) && (masque & DWM_CLOAKED_APP))
        return TRUE;
      DWORD pid = 0;
      GetWindowThreadProcessId(w, &pid);
      std::wstring a = minuscules(idAppliFenetre(w, pid));
      if (!a.empty() ? a == c->id : minuscules(cheminProcessus(pid)) == c->chemin) c->r->push_back(w);
      return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    if (!r.empty()) {
      *trouveePar = "identifiant";
      return r;
    }
  }
  // Repli : le programme doit porter le nom du bouton. Un simple titre ne suffit pas ici, car fermer
  // est destructif : un onglet de navigateur titré « … Claude » ne doit pas passer pour l'application Claude.
  if (HWND f = fenetreDuBouton(nomBouton)) {
    std::string nom = nomBouton.substr(0, nomBouton.find(" - ")), compact, programme = nomExe(f);
    for (char ch : nom)
      if (ch != ' ' && ch != '-') compact += char(tolower(static_cast<unsigned char>(ch)));
    if (programme.size() > 4) programme.resize(programme.size() - 4);
    wchar_t t[256]{};
    GetWindowTextW(f, t, 256);
    // Ou un titre identique au nom du bouton : « Task Manager » (identifiant généré, programme taskmgr.exe).
    bool memeTitre = utf8(t) == nom;
    if (memeTitre || (compact.size() >= 3 && programme.size() >= 3 &&
                      (programme.find(compact) != std::string::npos || compact.find(programme) != std::string::npos))) {
      *trouveePar = "nom";
      r.push_back(f);
    }
  }
  return r;
}

bool ramenerAuPremierPlan(HWND w) {
  if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
  if (SetForegroundWindow(w)) return true;
  // Windows refuse le premier plan à un programme qui n'a pas reçu la dernière entrée : une frappe
  // Alt synthétique lui donne ce droit (méthode employée aussi par PowerToys).
  INPUT alt[2]{};
  alt[0].type = alt[1].type = INPUT_KEYBOARD;
  alt[0].ki.wVk = alt[1].ki.wVk = VK_MENU;
  alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(2, alt, sizeof(INPUT));
  return SetForegroundWindow(w) != FALSE || GetForegroundWindow() == w;
}

// --- Règles : regles.json (phase Moteur) -------------------------------------------
// Les gestes ne sont plus écrits en dur : chaque règle dit « contexte + geste = action », au format
// de la conception. Le fichier est créé au premier lancement avec les gestes du MVP, relu à
// chaud au geste suivant toute modification, et une erreur garde les règles précédentes.
void annoncerEtat(const std::string& texte, const std::string& court, const char* icone, int style, bool critique);  // plus bas


std::vector<Regle> g_regles;
bool g_reglesChargees = false;
std::wstring g_cheminRegles;
ULONGLONG g_dateRegles = 0;

const std::vector<Regle>& reglesActives() {
  if (g_reglesChargees) return g_regles;
  static std::vector<Regle> defaut;  // sans fichier (auto-tests) : les gestes du MVP
  if (defaut.empty()) {
    std::string e;
    lireRegles(REGLES_PAR_DEFAUT, defaut, e);
  }
  return defaut;
}
bool diagonalesUtilisees() {
  for (const Regle& r : reglesActives())
    if (r.actif && r.mouvement == "glisser" && r.direction.find('-') != std::string::npos) return true;
  return false;
}

ULONGLONG dateFichier(const std::wstring& chemin) {
  WIN32_FILE_ATTRIBUTE_DATA a{};
  if (!GetFileAttributesExW(chemin.c_str(), GetFileExInfoStandard, &a)) return 0;
  return (ULONGLONG(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
}

// Charge regles.json (le crée s'il manque et que creer est vrai). En cas d'erreur, garde les règles
// d'avant, l'écrit dans le journal de bord et prévient par une bulle.
std::string g_erreurRegles;  // la dernière erreur de lecture de regles.json (vide : fichier lu)

// silencieux : rechargement demandé par la fenêtre de réglages, qui affiche elle-même le résultat.
bool chargerRegles(bool creer, bool silencieux = false) {
  if (g_cheminRegles.empty()) {
    std::wstring repris = reprendreAnciennesRegles();  // versions d'avant : regles.json à côté du programme
    g_cheminRegles = fichierDonnees(L"regles.json");
    if (!repris.empty())
      ecrire("Règles : reprises de %s (renommé regles.json.ancien, il n'est plus lu).\n", utf8(repris.c_str()).c_str());
  }
  if (creer && GetFileAttributesW(g_cheminRegles.c_str()) == INVALID_FILE_ATTRIBUTES) {
    FILE* f = nullptr;
    if (!_wfopen_s(&f, g_cheminRegles.c_str(), L"wb") && f) {
      fputs(REGLES_PAR_DEFAUT, f);
      fclose(f);
      ecrire("Règles : %s créé avec les gestes du MVP.\n", utf8(g_cheminRegles.c_str()).c_str());
    }
  }
  g_dateRegles = dateFichier(g_cheminRegles);
  FILE* f = nullptr;
  if (_wfopen_s(&f, g_cheminRegles.c_str(), L"rb") || !f) return false;
  std::string texte;
  char tampon[4096];
  for (size_t n; (n = fread(tampon, 1, sizeof tampon, f)) > 0;) texte.append(tampon, n);
  fclose(f);
  std::vector<Regle> rs;
  Reglages rg;
  std::string erreur;
  if (!lireRegles(texte, rs, erreur, &rg)) {
    ecrire("  ! regles.json n'a pas été pris en compte, %s. Les règles d'avant restent actives.\n", erreur.c_str());
    g_erreurRegles = erreur;
    if (!silencieux)  // la fenêtre de réglages, si elle est ouverte, montre déjà l'erreur en bandeau
      annoncerEtat("", "regles.json : erreur", "alerte", 3, true);
    return false;
  }
  int actives = 0;
  for (auto& r : rs) actives += r.actif;
  // Constaté à l'essai : les règles à 3 doigts marchaient, mais Windows faisait aussi son propre
  // geste (bureau, vue des tâches, changer d'application), si bien que les deux s'annulaient souvent.
  // Doigté ne peut pas bloquer ces gestes : il prévient. Une valeur absente du registre veut dire que
  // le réglage n'a jamais été changé, donc que Windows garde ses gestes. Une valeur présente n'est pas
  // interprétée : son codage diffère selon les sources, à confirmer sur une machine réglée sur « Rien ».
  for (int n : {3, 4}) {
    bool utilise = false;
    for (auto& r : rs) utilise |= r.actif && r.doigts == n && r.mouvement != "toucher" && r.mouvement != "toucher-long";
    if (!utilise) continue;
    DWORD v = 0, taille = sizeof v;
    bool reglee = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PrecisionTouchPad",
                               n == 3 ? L"ThreeFingerSlideEnabled" : L"FourFingerSlideEnabled", RRF_RT_REG_DWORD,
                               nullptr, &v, &taille) == ERROR_SUCCESS;
    // Constaté : après « Balayages : Rien », la valeur lue est 0. Toute autre valeur
    // (ou son absence) veut dire que Windows garde ses balayages.
    if (reglee && v == 0) {
      ecrire("Règles : balayages à %d doigts de Windows réglés sur « Rien » (valeur 0).\n", n);
      continue;
    }
    static bool dejaPrevenu[6] = {};
    if (dejaPrevenu[n]) continue;  // une fois par session suffit
    dejaPrevenu[n] = true;
    ecrire("  ! Des règles utilisent %d doigts, mais Windows garde ses propres balayages à %d doigts : les deux "
           "agiront. Paramètres › Bluetooth et appareils › Pavé tactile › Gestes à %s doigts › Balayages : Rien.\n",
           n, n, n == 3 ? "trois" : "quatre");
  }
  // Même chose pour les tapotements : à 3 doigts Windows ouvre la recherche, à 4 le centre de notifications
  // (Paramètres › Pavé tactile › Gestes à trois / quatre doigts › Tapotements). 0 : « Rien ».
  for (int n : {3, 4}) {
    bool utilise = false;
    for (auto& r : rs) utilise |= r.actif && r.doigts == n && r.mouvement == "toucher";
    if (!utilise) continue;
    DWORD v = 0, taille = sizeof v;
    bool reglee = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PrecisionTouchPad",
                               n == 3 ? L"ThreeFingerTapEnabled" : L"FourFingerTapEnabled", RRF_RT_REG_DWORD, nullptr, &v,
                               &taille) == ERROR_SUCCESS;
    static bool dejaPrevenuTap[6] = {};
    if ((reglee && v == 0) || dejaPrevenuTap[n]) continue;
    dejaPrevenuTap[n] = true;
    ecrire("  ! Des règles utilisent un toucher à %d doigts, mais Windows garde son propre tapotement à %d doigts : les "
           "deux agiront. Paramètres › Pavé tactile › Gestes à %s doigts › Tapotements : Rien.\n", n, n, n == 3 ? "trois" : "quatre");
  }
  g_regles = std::move(rs);
  g_reglages = rg;
  g_reglesChargees = true;
  ecrire("Règles : %d actives sur %zu (%s).\n", actives, g_regles.size(), utf8(g_cheminRegles.c_str()).c_str());
  g_erreurRegles.clear();
  // (Plus de notification « Règles mises à jour » : la fenêtre de réglages le dit elle-même ; sinon, le journal.)
  return true;
}

// Appelé au début de chaque geste : relit le fichier s'il a changé depuis (coût : une date de fichier).
void verifierRegles() {
  if (g_cheminRegles.empty() || !g_reglesChargees) return;
  ULONGLONG d = dateFichier(g_cheminRegles);
  if (d && d != g_dateRegles) chargerRegles(false);
}

std::string zoneDeRegle(const std::string& zone) {
  std::string z = normaliser(zone);
  return z.rfind("barre-de-titre", 0) == 0 ? "barre-de-titre" : z;  // « barre de titre (repli) » aussi
}

// La règle la plus précise pour ce geste ici : une application nommée l'emporte sur une zone, qui
// l'emporte sur « partout » ; à égalité, la première du fichier. Le 2e cran de pincement, sans règle
// à lui, se comporte comme un pincement simple.
// Les diagonales (retour d'essai). Pour ne rien changer aux gestes existants, elles ne sont reconnues
// que si une règle active en utilise une, et seulement entre 30° et 60° ; sans règle diagonale à cet endroit, le
// geste vaut la direction la plus proche (g_dernierGlissement garde le vecteur du dernier glissement diagonal).
bool diagonalesUtilisees();
double g_dernierGlissementX = 0, g_dernierGlissementY = 0;
Geste directionProche(Geste diagonale) {
  bool haut = diagonale == Geste::HautGauche || diagonale == Geste::HautDroite;
  bool gauche = diagonale == Geste::HautGauche || diagonale == Geste::BasGauche;
  if (std::fabs(g_dernierGlissementX) > std::fabs(g_dernierGlissementY)) return gauche ? Geste::Gauche : Geste::Droite;
  return haut ? Geste::Haut : Geste::Bas;
}
const Regle* trouverRegle(Geste g, const Contexte& c, size_t doigts) {
  const std::string z = zoneDeRegle(c.zone);
  auto cherche = [&](const char* mvt, const char* dir) -> const Regle* {
    const Regle* meilleure = nullptr;
    int score = -1;
    for (const Regle& r : reglesActives()) {
      if (!r.actif || r.doigts != int(doigts) || r.mouvement != mvt || (dir && r.direction != dir)) continue;
      if (r.zone != "partout" && r.zone != z) continue;
      if (!r.application.empty() && r.application != c.exe) continue;
      int s = (r.application.empty() ? 0 : 2) + (r.zone == "partout" ? 0 : 1);
      if (s > score) score = s, meilleure = &r;
    }
    return meilleure;
  };
  switch (g) {
    case Geste::Haut: return cherche("glisser", "haut");
    case Geste::Bas: return cherche("glisser", "bas");
    case Geste::Gauche: return cherche("glisser", "gauche");
    case Geste::Droite: return cherche("glisser", "droite");
    case Geste::Ecarter: return cherche("ecarter", nullptr);
    case Geste::Pincer: return cherche("pincer", nullptr);
    case Geste::Toucher: return cherche("toucher", nullptr);
    case Geste::ToucherLong: return cherche("toucher-long", nullptr);
    case Geste::HautGauche:
    case Geste::HautDroite:
    case Geste::BasGauche:
    case Geste::BasDroite: {
      static const char* noms[] = {"haut-gauche", "haut-droite", "bas-gauche", "bas-droite"};
      if (const Regle* r = cherche("glisser", noms[int(g) - int(Geste::HautGauche)])) return r;
      return trouverRegle(directionProche(g), c, doigts);
    }
    case Geste::PincerFort: {
      const Regle* r = cherche("pincer-2e-cran", nullptr);
      return r ? r : cherche("pincer", nullptr);
    }
    default: return nullptr;
  }
}


// Ce que ferait le geste, sans rien faire : sert à l'exécution au relâchement ET au pointeur, qui
// montre l'action pendant le geste. La règle vient de regles.json ; l'état de la fenêtre précise
// l'action (agrandie ou non, déjà sur un côté, application connue pour F11…).
enum Action { RIEN, AGRANDIR, F11, SORTIR_F11, FERMER, FORCER, REDUIRE, RESTAURER, RETABLIR, GAUCHE, DROITE, OUVRIR,
              TOUCHES, LANCER, MACRO, HAUT_GAUCHE, HAUT_DROITE, BAS_GAUCHE, BAS_DROITE, CENTRER, RETRECIR,
              FERMER_ONGLET, RAMENER };  // RAMENER, test bloquant n° 5 : ramener la question en attente (« Enregistrer ? ») au lieu de fermer ou forcer
// Les positions de ancrer() des actions de fenêtre (quarts d'écran, centre, colonne de lecture).
int codeAncrage(Action a) {
  return a == HAUT_GAUCHE ? 2 : a == HAUT_DROITE ? 3 : a == BAS_GAUCHE ? 4 : a == BAS_DROITE ? 5 : a == CENTRER ? 6 : 7;
}
struct Plan {
  Action a = RIEN;
  std::string quoi;
  std::string valeur;  // raccourci à envoyer, ou programme à lancer
  std::vector<Etape> etapes;  // MACRO : les étapes à jouer
  std::string nom;            // MACRO : le nom de la règle, pour le journal
};

// --- Mode sans échec automatique -------------------
// Si l'agent plante 3 fois en 10 minutes, ou si des gestes ferment 3 fenêtres en moins de 5 secondes, les
// gestes destructeurs (fermer, forcer la fermeture) se coupent seuls et Doigté le dit en une phrase. Le mode
// est gardé (registre) jusqu'à ce que l'utilisateur réactive la fermeture : menu de l'icône ou Réglages.
constexpr wchar_t CLE_SURETE[] = L"Software\\Doigte";
bool g_sansEchec = false;
std::string g_raisonSansEchec;
bool g_sureteEcrit = true;        // faux pendant --test-sans-echec : rien n'est écrit ni annoncé
std::deque<double> g_fermetures;  // instants (ms) des dernières fenêtres fermées par un geste

ULONGLONG maintenantFt() {
  FILETIME f;
  GetSystemTimeAsFileTime(&f);
  return (ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime;
}
void activerSansEchec(const std::string& raison) {
  if (g_sansEchec) return;
  g_sansEchec = true;
  g_raisonSansEchec = raison;
  if (!g_sureteEcrit || !AGENT) return;  // le prototype de console et les essais n'écrivent rien
  ecrire("  ! Mode sans échec : %s. Les gestes de fermeture sont coupés jusqu'à leur réactivation.\n", raison.c_str());
  DWORD un = 1;
  RegSetKeyValueW(HKEY_CURRENT_USER, CLE_SURETE, L"SansEchec", REG_DWORD, &un, sizeof un);
  std::wstring r = large(raison);
  RegSetKeyValueW(HKEY_CURRENT_USER, CLE_SURETE, L"SansEchecRaison", REG_SZ, r.c_str(), DWORD((r.size() + 1) * sizeof(wchar_t)));
  annoncerEtat("Mode sans échec : " + raison + ". Les gestes de fermeture sont coupés.", "Fermeture coupée", "alerte", 3, true);
}
void desactiverSansEchec() {
  bool etait = g_sansEchec;
  g_sansEchec = false;
  g_raisonSansEchec.clear();
  g_fermetures.clear();
  if (!g_sureteEcrit || !AGENT) return;  // le prototype de console et les essais n'écrivent rien
  RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_SURETE, L"SansEchec");
  RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_SURETE, L"SansEchecRaison");
  RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_SURETE, L"Plantages");
  if (etait) {
    ecrire("Mode sans échec retiré : les gestes de fermeture fonctionnent de nouveau.\n");
    annoncerEtat("Les gestes de fermeture fonctionnent de nouveau.", "Fermeture réactivée", "coche", 0, true);
  }
}
// n fenêtres viennent d'être fermées par un geste (un pincement sur un bouton de la barre en ferme parfois plusieurs).
void noterFermetures(size_t n, double t) {
  for (size_t i = 0; i < n; i++) g_fermetures.push_back(t);
  while (!g_fermetures.empty() && t - g_fermetures.front() > 5000) g_fermetures.pop_front();
  if (g_fermetures.size() >= 3) activerSansEchec("3 fermetures par geste en moins de 5 secondes");
}
// Plantages : les instants des 3 derniers, gardés dans le registre par le filtre de plantage.
int plantagesRecents(const std::vector<ULONGLONG>& p, ULONGLONG maintenant) {
  int n = 0;
  for (ULONGLONG t : p) n += t <= maintenant && maintenant - t <= 10ULL * 60 * 10000000ULL;  // 10 min (unités de 100 ns)
  return n;
}
std::vector<ULONGLONG> lirePlantages() {
  ULONGLONG v[3]{};
  DWORD t = sizeof v;
  std::vector<ULONGLONG> r;
  if (RegGetValueW(HKEY_CURRENT_USER, CLE_SURETE, L"Plantages", RRF_RT_REG_BINARY, nullptr, v, &t) == ERROR_SUCCESS)
    for (DWORD i = 0; i < t / sizeof(ULONGLONG); i++)
      if (v[i]) r.push_back(v[i]);
  return r;
}
void noterPlantage() {  // depuis le filtre de plantage : registre seulement
  std::vector<ULONGLONG> p = lirePlantages();
  p.push_back(maintenantFt());
  while (p.size() > 3) p.erase(p.begin());
  RegSetKeyValueW(HKEY_CURRENT_USER, CLE_SURETE, L"Plantages", REG_BINARY, p.data(), DWORD(p.size() * sizeof(ULONGLONG)));
}
void chargerSurete() {  // au démarrage de l'agent
  DWORD v = 0, t = sizeof v;
  if (RegGetValueW(HKEY_CURRENT_USER, CLE_SURETE, L"SansEchec", RRF_RT_REG_DWORD, nullptr, &v, &t) == ERROR_SUCCESS && v) {
    wchar_t r[256]{};
    DWORD tr = sizeof r;
    RegGetValueW(HKEY_CURRENT_USER, CLE_SURETE, L"SansEchecRaison", RRF_RT_REG_SZ, nullptr, r, &tr);
    g_sansEchec = true;
    g_raisonSansEchec = r[0] ? utf8(r) : "activé auparavant";
    ecrire("  ! Mode sans échec toujours actif (%s) : gestes de fermeture coupés. Réglages ou menu de l'icône pour les "
           "réactiver.\n", g_raisonSansEchec.c_str());
  } else if (plantagesRecents(lirePlantages(), maintenantFt()) >= 3) {
    activerSansEchec("Doigté s'est arrêté 3 fois en 10 minutes");
  }
}

// --- Macros : jouer les étapes (phase Macros) ------------------------------------------------------------
// Sur un fil à part, pour ne jamais retenir le fil du pavé. Une seule macro à la fois ; la pause d'urgence
// l'arrête entre deux étapes. Les boutons sont retrouvés par leur nom dans la fenêtre au premier plan (UI
// Automation), jamais par des coordonnées : une fenêtre déplacée ou agrandie ne change rien.
std::atomic<bool> g_macroEnCours{false};
HWND g_essaiMacro = nullptr;                 // la fenêtre de réglages qui a demandé « Essayer » (prévenue à la fin)
constexpr UINT MSG_MACRO_AFFICHER = WM_APP + 30;  // lParam : std::string* (message d'une étape « afficher »)
constexpr UINT MSG_MACRO_FINIE = WM_APP + 31;     // wParam : réussie ; lParam : std::string* (raison d'un arrêt)

void taperTexte(const std::wstring& t) {  // caractère par caractère, en Unicode : indépendant de la disposition
  for (wchar_t ch : t) {
    INPUT in[2]{};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    if (ch == L'\n') {
      in[0].ki.wVk = in[1].ki.wVk = VK_RETURN;
    } else {
      in[0].ki.wScan = in[1].ki.wScan = ch;
      in[0].ki.dwFlags = KEYEVENTF_UNICODE;
    }
    in[1].ki.dwFlags = in[0].ki.dwFlags | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
    Sleep(3);
  }
}

// Le premier élément de ce nom dans la fenêtre au premier plan qui sait être activé : bouton, menu, lien,
// onglet, case, élément de liste. Invoquer, sinon basculer, sinon sélectionner, sinon l'action par défaut.
bool cliquerBouton(IUIAutomation* uia, const std::wstring& nom) {
  HWND f = GetForegroundWindow();
  IUIAutomationElement* racine = nullptr;
  if (!uia || !f || FAILED(uia->ElementFromHandle(f, &racine)) || !racine) return false;
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_BSTR;
  v.bstrVal = SysAllocString(nom.c_str());
  IUIAutomationCondition* cond = nullptr;
  IUIAutomationElementArray* trouves = nullptr;
  bool ok = false;
  if (SUCCEEDED(uia->CreatePropertyCondition(UIA_NamePropertyId, v, &cond)) && cond &&
      SUCCEEDED(racine->FindAll(TreeScope_Descendants, cond, &trouves)) && trouves) {
    int n = 0;
    trouves->get_Length(&n);
    for (int i = 0; i < n && !ok; i++) {
      IUIAutomationElement* e = nullptr;
      if (FAILED(trouves->GetElement(i, &e)) || !e) continue;
      IUIAutomationInvokePattern* inv = nullptr;
      IUIAutomationTogglePattern* bas = nullptr;
      IUIAutomationSelectionItemPattern* sel = nullptr;
      IUIAutomationLegacyIAccessiblePattern* acc = nullptr;
      if (SUCCEEDED(e->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&inv))) && inv) ok = SUCCEEDED(inv->Invoke());
      else if (SUCCEEDED(e->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&bas))) && bas) ok = SUCCEEDED(bas->Toggle());
      else if (SUCCEEDED(e->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&sel))) && sel) ok = SUCCEEDED(sel->Select());
      else if (SUCCEEDED(e->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId, IID_PPV_ARGS(&acc))) && acc) {
        DWORD role = 0;
        acc->get_CurrentRole(&role);
        if (role != 0x29 && role != 0x2A) ok = SUCCEEDED(acc->DoDefaultAction());  // pas un simple texte (ROLE_SYSTEM_STATICTEXT, _TEXT)
      }
      for (IUnknown* u : std::initializer_list<IUnknown*>{inv, bas, sel, acc, e})
        if (u) u->Release();
    }
  }
  if (trouves) trouves->Release();
  if (cond) cond->Release();
  racine->Release();
  VariantClear(&v);
  return ok;
}

// Les fenêtres principales visibles (sans propriétaire, avec un titre, pas masquées par DWM), dans l'ordre Z.
std::vector<HWND> fenetresPrincipales() {
  std::vector<HWND> r;
  EnumWindows(
      [](HWND w, LPARAM l) -> BOOL {
        if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) || GetWindowTextLengthW(w) == 0) return TRUE;
        if (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
        DWORD masque = 0;
        DwmGetWindowAttribute(w, DWMWA_CLOAKED, &masque, sizeof masque);
        if (masque) return TRUE;
        reinterpret_cast<std::vector<HWND>*>(l)->push_back(w);
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&r));
  return r;
}

// Faux : une macro est déjà en cours, celle-ci n'est pas lancée.
bool jouerMacro(std::vector<Etape> etapes, std::string nom) {
  if (g_macroEnCours.exchange(true)) return false;
  std::thread([etapes = std::move(etapes), nom = std::move(nom)] {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IUIAutomation* uia = nullptr;
    CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), reinterpret_cast<void**>(&uia));
    std::string arret;
    for (size_t k = 0; k < etapes.size() && arret.empty(); k++) {
      if (g_pause) { arret = "Doigté s'est mis en pause"; break; }
      const Etape& s = etapes[k];
      if (s.faire == "touches") {
        Touches t;
        std::string e;
        if (!analyserTouches(s.valeur, t, e) || !envoyerTouches(t)) arret = "touches « " + s.valeur + " » refusées";
        // Le temps que l'application traite le raccourci avant l'étape suivante ; Win seul ouvre le menu
        // Démarrer, plus lent : sa recherche doit être prête avant le texte qui suit.
        Sleep(t.touche == VK_LWIN && t.modificateurs.empty() ? 700 : 40);
      } else if (s.faire == "texte") {
        taperTexte(large(s.valeur));
        Sleep(30);
      } else if (s.faire == "attendre") {
        for (int ms = 0; ms < s.ms && !g_pause; ms += 50) Sleep(std::min(50, s.ms - ms));
      } else if (s.faire == "afficher") {
        PostMessageW(g_hwnd, MSG_MACRO_AFFICHER, 0, LPARAM(new std::string(s.valeur)));
      } else if (s.faire == "lancer") {
        std::wstring v = large(s.valeur), cible = v, params;
        if (!v.empty() && v[0] == L'"') {
          size_t fin = v.find(L'"', 1);
          if (fin != std::wstring::npos) {
            cible = v.substr(1, fin - 1);
            params = v.substr(fin + 1);
            params.erase(0, params.find_first_not_of(L' '));
          }
        }
        // Retour d'essai : la fenêtre ouverte restait derrière, et le texte de l'étape suivante partait
        // dans l'application d'avant. On attend la nouvelle fenêtre (6 s au plus) et on la met au premier plan.
        std::vector<HWND> avant = fenetresPrincipales();
        if (!lancerCommeUtilisateur(cible, params, L"")) {
          arret = "impossible d'ouvrir « " + s.valeur + " »";
        } else {
          HWND nouvelle = nullptr;
          for (int ms = 0; ms < 6000 && !g_pause && !nouvelle; ms += 100) {
            Sleep(100);
            for (HWND h : fenetresPrincipales())
              if (std::find(avant.begin(), avant.end(), h) == avant.end()) { nouvelle = h; break; }
          }
          if (nouvelle) {
            Sleep(150);  // le temps qu'elle finisse de s'afficher
            ramenerAuPremierPlan(nouvelle);
            Sleep(250);
          } else {
            Sleep(400);  // déjà ouverte ailleurs (application à instance unique) : rien de neuf à ramener
          }
        }
      } else if (s.faire == "cliquer") {
        bool ok = false;  // l'application peut mettre un instant à afficher le bouton : jusqu'à 2 s
        for (int essai = 0; essai < 20 && !ok && !g_pause; essai++) {
          ok = cliquerBouton(uia, large(s.valeur));
          if (!ok) Sleep(100);
        }
        if (!ok) arret = "bouton « " + s.valeur + " » introuvable";
        Sleep(60);
      }
    }
    if (uia) uia->Release();
    CoUninitialize();
    ecrire("  macro « %s » : %s\n", nom.c_str(), arret.empty() ? "jouée" : ("arrêtée, " + arret).c_str());
    g_macroEnCours = false;
    PostMessageW(g_hwnd, MSG_MACRO_FINIE, arret.empty(), LPARAM(new std::string(arret)));
  }).detach();
  return true;
}

// --- Enregistreur de macros (assistant, écran « Montrez-le moi ») ----------------------------------------
// Dossier, Sécurité : aucun hook clavier permanent ; seul l'enregistreur écoute le clavier, et seulement entre
// « Commencer » et « Terminer ». Les hooks ne font que noter l'événement (ils doivent répondre vite) ; un
// second fil le traduit en étapes : raccourcis, texte tapé, attentes de plus d'une seconde, clics sur un
// bouton (nommé par UI Automation). Les champs de mot de passe ne sont jamais notés, ni ce qui est fait
// dans les fenêtres de Doigté.
struct EvtEnr {
  bool clavier, bas;
  DWORD vk, scan, t;
  POINT pt;
};
struct Enregistreur {
  HWND pour = nullptr;  // la fenêtre de réglages qui enregistre
  std::thread filHooks, filTraitement;
  DWORD idHooks = 0;
  std::mutex mx;
  std::condition_variable cv;
  std::deque<EvtEnr> file;
  bool fin = false, enPause = false;
  std::vector<Etape> etapes;
  int clicsIgnores = 0, motsDePasse = 0;
};
Enregistreur* g_enr = nullptr;
constexpr UINT MSG_ENR_MAJ = WM_APP + 32;  // de nouvelles étapes : la fenêtre de réglages est tenue au courant

void noterEvt(const EvtEnr& e) {
  if (!g_enr) return;
  {
    std::lock_guard<std::mutex> v(g_enr->mx);
    if (g_enr->enPause) return;
    g_enr->file.push_back(e);
  }
  g_enr->cv.notify_one();
}
LRESULT CALLBACK enrClavier(int code, WPARAM w, LPARAM l) {
  if (code == HC_ACTION) {
    auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(l);
    if (!(k->flags & LLKHF_INJECTED))  // jamais ce que Doigté (ou un autre programme) simule
      noterEvt({true, w == WM_KEYDOWN || w == WM_SYSKEYDOWN, k->vkCode, k->scanCode, k->time, {}});
  }
  return CallNextHookEx(nullptr, code, w, l);
}
LRESULT CALLBACK enrSouris(int code, WPARAM w, LPARAM l) {
  if (code == HC_ACTION && w == WM_LBUTTONDOWN) {
    auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(l);
    if (!(m->flags & LLMHF_INJECTED)) noterEvt({false, true, 0, 0, m->time, m->pt});
  }
  return CallNextHookEx(nullptr, code, w, l);
}

bool fenetreDoigte(HWND h) {  // les fenêtres de Doigté ne s'enregistrent pas (barre d'enregistrement comprise)
  HWND r = h ? GetAncestor(h, GA_ROOT) : nullptr;
  wchar_t c[64]{};
  if (r) GetClassNameW(r, c, 64);
  return !wcscmp(c, L"DoigteReglages") || !wcscmp(c, L"DoigteBarre");
}
std::string nomToucheEnr(DWORD vk) { return nomTouche(vk); }  // regles.h : les noms qu'analyserTouches relit
std::string jsonEtapes(const std::vector<Etape>& etapes) {
  std::string j = "[";
  for (size_t i = 0; i < etapes.size(); i++) {
    const Etape& s = etapes[i];
    j += (i ? "," : "") + std::string("{\"faire\":\"") + s.faire + "\"";
    if (s.faire == "attendre") j += ",\"ms\":" + std::to_string(s.ms);
    else j += std::string(",\"") + (s.faire == "afficher" ? "message" : s.faire == "cliquer" ? "nom" : "valeur") + "\":" + jsonTexte(s.valeur);
    j += "}";
  }
  return j + "]";
}

void traiterEnregistrement(Enregistreur* en) {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  IUIAutomation* uia = nullptr;
  CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), reinterpret_cast<void**>(&uia));
  bool ctrl = false, alt = false, maj = false, win = false, winSeul = false;
  DWORD tDernier = 0;
  for (;;) {
    EvtEnr e;
    {
      std::unique_lock<std::mutex> v(en->mx);
      en->cv.wait(v, [&] { return en->fin || !en->file.empty(); });
      if (en->file.empty()) break;  // fin, et tout est traité
      e = en->file.front();
      en->file.pop_front();
    }
    auto modif = [&](DWORD vk, bool b) {
      if (vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_CONTROL) return ctrl = b, true;
      if (vk == VK_LMENU || vk == VK_RMENU || vk == VK_MENU) return alt = b, true;
      if (vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_SHIFT) return maj = b, true;
      if (vk == VK_LWIN || vk == VK_RWIN) return win = b, true;
      return false;
    };
    // Win appuyé puis relâché seul ouvre le menu Démarrer : c'est une étape (retour d'essai : « Win,
    // notepad, Entrée » s'enregistrait sans le Win, et le texte partait dans l'application d'avant).
    bool winSeulRelache = false;
    if (e.clavier && (e.vk == VK_LWIN || e.vk == VK_RWIN)) {
      if (e.bas) {
        if (!win) winSeul = true;
        win = true;
        continue;
      }
      win = false;
      if (!winSeul) continue;
      winSeul = false;
      winSeulRelache = true;
    } else if (e.clavier && e.bas) {
      winSeul = false;  // Win + une autre touche (Ctrl compris) : la combinaison, pas Win seul
    }
    if (!winSeulRelache && e.clavier && modif(e.vk, e.bas)) continue;
    if (!winSeulRelache && e.clavier && !e.bas) continue;
    HWND fg = GetForegroundWindow();
    std::vector<Etape> ajout;
    std::lock_guard<std::mutex> v(en->mx);
    auto& et = en->etapes;
    if (e.clavier) {
      if (fenetreDoigte(fg)) continue;
      bool secret = false;  // un champ de mot de passe : rien n'est noté
      IUIAutomationElement* f = nullptr;
      if (uia && SUCCEEDED(uia->GetFocusedElement(&f)) && f) {
        BOOL p = FALSE;
        f->get_CurrentIsPassword(&p);
        secret = p != FALSE;
        f->Release();
      }
      if (secret) { en->motsDePasse++; continue; }
      if (winSeulRelache) {
        ajout.push_back({"touches", "Win", 0});
      } else {
      // Le caractère produit, AltGr compris (Ctrl + Alt sur les claviers français : « @ », « € »…).
      BYTE etat[256]{};
      if (maj) etat[VK_SHIFT] = 0x80;
      if (ctrl) etat[VK_CONTROL] = 0x80;
      if (alt) etat[VK_MENU] = 0x80;
      wchar_t car[4]{};
      HKL disposition = GetKeyboardLayout(GetWindowThreadProcessId(fg, nullptr));
      int n = (win || (ctrl != alt)) ? 0 : ToUnicodeEx(e.vk, e.scan, etat, car, 4, 0x4, disposition);
      if (n == 1 && car[0] >= 0x20) {  // un caractère (espace compris) : il rejoint le texte en cours
        if (!et.empty() && et.back().faire == "texte" && e.t - tDernier <= 1000) et.back().valeur += utf8(std::wstring(1, car[0]).c_str());
        else ajout.push_back({"texte", utf8(std::wstring(1, car[0]).c_str()), 0});
      } else if (e.vk == VK_BACK && !ctrl && !alt && !win && !et.empty() && et.back().faire == "texte" && !et.back().valeur.empty()) {
        std::string& s = et.back().valeur;  // une faute corrigée pendant la démonstration : on l'efface du texte
        size_t i = s.size() - 1;
        while (i > 0 && (s[i] & 0xC0) == 0x80) i--;
        s.erase(i);
        if (s.empty()) et.pop_back();
        tDernier = e.t;
        PostMessageW(g_hwnd, MSG_ENR_MAJ, 0, 0);
        continue;
      } else {
        std::string nom = nomToucheEnr(e.vk);
        if (nom.empty()) continue;
        std::string t = std::string(ctrl ? "Ctrl+" : "") + (alt ? "Alt+" : "") + (maj ? "Maj+" : "") + (win ? "Win+" : "") + nom;
        ajout.push_back({"touches", t, 0});
      }
      }  // pas Win seul
    } else {
      IUIAutomationElement* el = nullptr;
      std::string nom;
      if (uia && SUCCEEDED(uia->ElementFromPoint(e.pt, &el)) && el) {
        if (fenetreDoigte(WindowFromPoint(e.pt))) { el->Release(); continue; }
        IUIAutomationTreeWalker* marche = nullptr;
        uia->get_ControlViewWalker(&marche);
        IUIAutomationElement* cur = el;
        cur->AddRef();
        for (int niveau = 0; niveau < 4 && cur && nom.empty(); niveau++) {  // le texte d'un bouton → le bouton
          CONTROLTYPEID type = 0;
          cur->get_CurrentControlType(&type);
          if (type == UIA_ButtonControlTypeId || type == UIA_MenuItemControlTypeId || type == UIA_HyperlinkControlTypeId ||
              type == UIA_TabItemControlTypeId || type == UIA_CheckBoxControlTypeId || type == UIA_RadioButtonControlTypeId ||
              type == UIA_SplitButtonControlTypeId || type == UIA_ListItemControlTypeId || type == UIA_TreeItemControlTypeId) {
            BSTR b = nullptr;
            if (SUCCEEDED(cur->get_CurrentName(&b)) && b) {
              nom = utf8(b);
              SysFreeString(b);
            }
            break;
          }
          IUIAutomationElement* parent = nullptr;
          if (marche) marche->GetParentElement(cur, &parent);
          cur->Release();
          cur = parent;
        }
        if (cur) cur->Release();
        if (marche) marche->Release();
        el->Release();
      }
      if (nom.empty()) { en->clicsIgnores++; PostMessageW(g_hwnd, MSG_ENR_MAJ, 0, 0); continue; }
      ajout.push_back({"cliquer", nom, 0});
    }
    // Plus d'une seconde depuis l'étape précédente : une attente, arrondie au dixième (5 s au plus).
    if (!ajout.empty() && !et.empty() && tDernier && e.t - tDernier > 1000)
      et.push_back({"attendre", "", int(std::min<DWORD>(5000, (e.t - tDernier + 50) / 100 * 100))});
    for (auto& s : ajout)
      if (et.size() < ETAPES_MAX) et.push_back(s);
    tDernier = e.t;
    PostMessageW(g_hwnd, MSG_ENR_MAJ, 0, 0);
  }
  if (uia) uia->Release();
  CoUninitialize();
}

void envoyerEnregistrement(bool fini) {  // fil principal : l'état de l'enregistrement, à la fenêtre de réglages
  if (!g_enr || !IsWindow(g_enr->pour)) return;
  std::string j;
  {
    std::lock_guard<std::mutex> v(g_enr->mx);
    j = "{\"etapes\":" + jsonEtapes(g_enr->etapes) + ",\"clicsIgnores\":" + std::to_string(g_enr->clicsIgnores) +
        ",\"motsDePasse\":" + std::to_string(g_enr->motsDePasse) + ",\"fini\":" + (fini ? "true" : "false") + "}";
  }
  envoyerAuxReglages(g_enr->pour, REG_ENREGISTREMENT, j);
}
void commencerEnregistrement(HWND pour) {
  if (g_enr) return;
  g_enr = new Enregistreur;
  g_enr->pour = pour;
  Enregistreur* en = g_enr;
  en->filTraitement = std::thread(traiterEnregistrement, en);
  en->filHooks = std::thread([en] {
    en->idHooks = GetCurrentThreadId();
    HHOOK k = SetWindowsHookExW(WH_KEYBOARD_LL, enrClavier, GetModuleHandleW(nullptr), 0);
    HHOOK s = SetWindowsHookExW(WH_MOUSE_LL, enrSouris, GetModuleHandleW(nullptr), 0);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
    if (k) UnhookWindowsHookEx(k);
    if (s) UnhookWindowsHookEx(s);
  });
  while (!en->idHooks) Sleep(1);
  ecrire("Enregistrement d'une macro : clavier et clics écoutés jusqu'à « Terminer ».\n");
}
void finirEnregistrement() {
  if (!g_enr) return;
  PostThreadMessageW(g_enr->idHooks, WM_QUIT, 0, 0);
  g_enr->filHooks.join();
  {
    std::lock_guard<std::mutex> v(g_enr->mx);
    g_enr->fin = true;
  }
  g_enr->cv.notify_one();
  g_enr->filTraitement.join();
  envoyerEnregistrement(true);
  ecrire("Enregistrement terminé : %zu étapes, %d clics hors boutons ignorés, %d frappes de mot de passe ignorées.\n",
         g_enr->etapes.size(), g_enr->clicsIgnores, g_enr->motsDePasse);
  delete g_enr;
  g_enr = nullptr;
}

Plan planifier(Geste g, const Contexte& c, size_t doigts) {
  auto non = [](std::string pourquoi) { return Plan{RIEN, "aucune (" + pourquoi + ")"}; };
  if (g == Geste::Aucun) return non("geste annulé ou trop petit");
  if (c.zone == "fenêtre administrateur") return non("fenêtre administrateur : Windows empêche Doigté d'y agir");
  // Sur un onglet, le geste « Fermer » de la barre de titre ne ferme que l'onglet, même au 2e cran : jamais de force.
  if (c.onglet && doigts == 2 && (g == Geste::Pincer || g == Geste::PincerFort)) {
    Contexte t = c;
    t.zone = "barre de titre";
    if (const Regle* f = trouverRegle(Geste::Pincer, t, doigts); f && f->action == "fermer") {
      if (g_sansEchec) return non("mode sans échec, gestes de fermeture coupés : " + g_raisonSansEchec);
      if (HWND q = GetLastActivePopup(c.racine); !IsWindowEnabled(c.racine) && q && q != c.racine && IsWindowVisible(q))
        return {RAMENER, "ramener la question en attente (une boîte de dialogue attend : rien n'est fermé)"};
      return {FERMER_ONGLET, "fermer l'onglet"};
    }
  }
  const Regle* r = trouverRegle(g, c, doigts);
  if (!r) return non(doigts == 2 ? "pas de règle ici" : std::to_string(doigts) + " doigts : pas de règle ici");
  const std::string& a = r->action;
  if (g_sansEchec && (a == "fermer" || a == "forcer-fermeture"))
    return non("mode sans échec, gestes de fermeture coupés : " + g_raisonSansEchec);
  // Une action de fenêtre sans fenêtre (barre des tâches hors d'un bouton d'application ouverte) : rien.
  bool surFenetre = a != "touches" && a != "lancer" && a != "macro" && a != "ouvrir-depuis-la-barre";
  if (surFenetre && !c.racine)
    return non(c.zone == "barre des tâches" ? (c.boutonAppli ? "aucune fenêtre ouverte pour « " + c.element + " »"
                                                             : "pas de bouton d'application sous le pointeur")
                                            : "aucune fenêtre ici");
  if (surFenetre && c.cibleAdmin)
    return non("« " + c.element.substr(0, c.element.find(" - ")) +
               " » tourne en administrateur : Windows empêche Doigté d'y agir");
  if (a == "agrandir-ou-taille-d-avant") {
    // Glisser vers le haut fait l'aller-retour, comme le double-clic sur une barre de titre.
    if (IsZoomed(c.racine)) return {RESTAURER, "taille d'avant l'agrandissement"};
    // Retour d'essai : « Agrandir » s'affichait sur les réglages de Doigté, qui ne s'agrandissent plus.
    // Une fenêtre sans bouton Agrandir (réglages, boîtes de dialogue) n'est pas agrandie.
    if (!(GetWindowLongW(c.racine, GWL_STYLE) & WS_MAXIMIZEBOX)) return non("cette fenêtre ne s'agrandit pas");
    return {AGRANDIR, "agrandir"};
  }
  if (a == "reduire") return {REDUIRE, "réduire"};
  if (a == "moitie-gauche") {  // chaque côté est un aller-retour
    if (coteMoitie(c.racine) == 0) return {RETABLIR, "taille d'avant la moitié d'écran (déjà à gauche)"};
    return {GAUCHE, "moitié gauche"};
  }
  if (a == "moitie-droite") {
    if (coteMoitie(c.racine) == 1) return {RETABLIR, "taille d'avant la moitié d'écran (déjà à droite)"};
    return {DROITE, "moitié droite"};
  }
  // Quarts d'écran, centre, rétrécir (retour d'essai) : comme les moitiés, un aller-retour.
  static const struct { const char* id; Action act; const char* quoi; } AUTRES_POSITIONS[] = {
      {"haut-gauche", HAUT_GAUCHE, "quart haut gauche"}, {"haut-droite", HAUT_DROITE, "quart haut droit"},
      {"bas-gauche", BAS_GAUCHE, "quart bas gauche"},    {"bas-droite", BAS_DROITE, "quart bas droit"},
      {"centrer", CENTRER, "centrée"},                   {"retrecir", RETRECIR, "rétrécie"}};
  for (auto& p : AUTRES_POSITIONS)
    if (a == p.id) {
      if (coteMoitie(c.racine) == codeAncrage(p.act)) return {RETABLIR, std::string("taille d'avant (déjà ") + p.quoi + ")"};
      return {p.act, p.act == CENTRER ? "centrer" : p.act == RETRECIR ? "rétrécir" : p.quoi, r->valeur};
    }
  if (a == "plein-ecran") {
    if (connuPourF11(c.exe)) return {F11, "plein écran (F11)"};
    return non("application hors liste F11 : la touche y a un autre sens");
  }
  if (a == "sortir-plein-ecran") {
    if (connuPourF11(c.exe)) return {SORTIR_F11, "sortir du plein écran (F11)"};
    return non("plein écran d'une application hors liste F11");
  }
  // Barre des tâches : « Brave (2 fenêtres) », pour que le journal dise ce qui est visé.
  std::string qui;
  if (c.zone == "barre des tâches") {
    qui = " « " + c.element.substr(0, c.element.find(" - ")) + " »";
    if (c.fenetresBouton.size() > 1) qui += " (" + std::to_string(c.fenetresBouton.size()) + " fenêtres)";
  }
  // Test bloquant n° 5 : une fenêtre qui attend une réponse (« Enregistrer les modifications ? ») est désactivée par
  // sa boîte de dialogue. Fermer ou forcer ramène alors cette question devant, et ne ferme ni ne force rien.
  if ((a == "fermer" || a == "forcer-fermeture") && c.racine && !IsWindowEnabled(c.racine)) {
    HWND q = GetLastActivePopup(c.racine);
    if (q && q != c.racine && IsWindowVisible(q))
      return {RAMENER, "ramener la question en attente" + qui + " (une boîte de dialogue attend : rien n'est fermé ni forcé)"};
  }
  if (a == "fermer") return {FERMER, "fermer" + qui + " normalement (SC_CLOSE)"};
  if (a == "forcer-fermeture") {
    if (!c.refusForcer.empty())
      return {FERMER, "fermer" + qui + " normalement (SC_CLOSE), forcer impossible : " + c.refusForcer};
    return {FORCER, "forcer la fermeture" + qui + " (TerminateProcess)"};
  }
  if (a == "ouvrir-depuis-la-barre") {
    if (c.zone == "barre des tâches" && c.el && c.boutonAppli) return {OUVRIR, "ouvrir « " + c.element + " »"};
    return non("pas de bouton d'application sous le pointeur");
  }
  if (a == "touches") return {TOUCHES, "touches " + r->valeur + " (règle « " + r->nom + " »)", r->valeur};
  if (a == "lancer") return {LANCER, "lancer " + r->valeur + " (règle « " + r->nom + " »)", r->valeur};
  if (a == "macro")
    return {MACRO, "macro « " + r->nom + " » (" + std::to_string(r->etapes.size()) + " étapes)", "", r->etapes, r->nom};
  return non("règle « " + r->nom + " » : ne rien faire");
}
std::string executer(Geste g, Contexte& c, size_t doigts) {
  Plan p = planifier(g, c, doigts);
  Action a = p.a;
  std::string quoi = p.quoi;
  if (a == RIEN) return quoi;
  if (!g_opt.agir) return "[simulation] " + quoi;

  bool ok = false;
  switch (a) {
    case AGRANDIR: ok = ShowWindowAsync(c.racine, SW_MAXIMIZE) != FALSE; break;
    case REDUIRE: ok = ShowWindowAsync(c.racine, SW_MINIMIZE) != FALSE; break;
    case RESTAURER: ok = ShowWindowAsync(c.racine, SW_RESTORE) != FALSE; break;
    case RETABLIR: ok = retablirAvantMoitie(c.racine); break;
    case FERMER:
      if (c.zone == "barre des tâches") {  // comme « Fermer toutes les fenêtres » du menu du bouton
        ok = !c.fenetresBouton.empty();
        for (HWND w : c.fenetresBouton) ok &= PostMessageW(w, WM_SYSCOMMAND, SC_CLOSE, 0) != FALSE;
      } else {
        ok = PostMessageW(c.racine, WM_SYSCOMMAND, SC_CLOSE, 0) != FALSE;
      }
      break;
    case FORCER: {  // termine tout le processus : toutes ses fenêtres, et son icône près de l'horloge
      HANDLE proc = OpenProcess(PROCESS_TERMINATE, FALSE, c.pid);
      if (proc) {
        ok = TerminateProcess(proc, 1) != FALSE;
        CloseHandle(proc);
      }
      break;
    }
    case FERMER_ONGLET: {  // pas compté par le mode sans échec : un onglet se rouvre (Ctrl+Maj+T)
      std::string comment;
      ok = fermerOnglet(c.onglet, &comment);
      quoi += " (" + comment + ")";
      break;
    }
    case GAUCHE: ok = moitie(c.racine, true); break;
    case DROITE: ok = moitie(c.racine, false); break;
    case RAMENER: {  // la boîte de dialogue en attente, devant
      HWND q = GetLastActivePopup(c.racine);
      ok = q && ramenerAuPremierPlan(q);
      break;
    }
    case HAUT_GAUCHE:
    case HAUT_DROITE:
    case BAS_GAUCHE:
    case BAS_DROITE:
    case CENTRER:
    case RETRECIR: {  // rétrécir : largeur en % de l'écran (« valeur », 60 par défaut, de 30 à 95)
      int pourcent = p.valeur.empty() ? 60 : std::clamp(atoi(p.valeur.c_str()), 30, 95);
      ok = ancrer(c.racine, codeAncrage(p.a), pourcent);
      break;
    }
    case F11:
    case SORTIR_F11: {
      // Constaté à l'essai : « ÉCHEC (erreur 0) », Windows avait refusé le premier plan.
      if (GetForegroundWindow() != c.racine) ramenerAuPremierPlan(c.racine);
      if (GetForegroundWindow() == c.racine) {
        INPUT in[2]{};
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = VK_F11;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        ok = SendInput(2, in, sizeof(INPUT)) == 2;
      }
      break;
    }
    case OUVRIR: {
      // Constaté à l'essai : Invoke a échoué sur le bouton de Brave (Windows 11).
      // 1) On retrouve la fenêtre d'après le nom du bouton et on la ramène nous-mêmes : déterministe,
      //    et jamais l'effet « bascule » d'un clic qui réduirait une application déjà au premier plan.
      // 2) Sinon (application épinglée non lancée, Explorateur…) : Invoke, puis l'action par défaut.
      HWND f = nullptr;  // fenêtres exactes du bouton d'abord (une réduite passe devant), sinon d'après le nom
      for (HWND w : c.fenetresBouton)
        if (!f || (IsIconic(w) && !IsIconic(f))) f = w;
      if (!f) f = fenetreDuBouton(c.element);
      if (f) {
        ok = ramenerAuPremierPlan(f);
        quoi += ok ? " (fenêtre retrouvée)" : " (fenêtre retrouvée, premier plan refusé)";
        break;
      }
      IUIAutomationInvokePattern* inv = nullptr;
      if (SUCCEEDED(c.el->GetCurrentPatternAs(UIA_InvokePatternId, __uuidof(IUIAutomationInvokePattern),
                                              reinterpret_cast<void**>(&inv))) && inv) {
        ok = SUCCEEDED(inv->Invoke());
        inv->Release();
        if (ok) { quoi += " (Invoke)"; break; }
      }
      IUIAutomationLegacyIAccessiblePattern* acc = nullptr;
      if (SUCCEEDED(c.el->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,
                                              __uuidof(IUIAutomationLegacyIAccessiblePattern),
                                              reinterpret_cast<void**>(&acc))) && acc) {
        ok = SUCCEEDED(acc->DoDefaultAction());
        acc->Release();
        if (ok) { quoi += " (action par défaut)"; break; }
      }
      return quoi + " : ÉCHEC (ni fenêtre retrouvée, ni Invoke, ni action par défaut)";
    }
    case TOUCHES: {
      // Le raccourci va à la fenêtre sous le pointeur, comme le geste : on la met au premier plan
      // d'abord (sauf sur le bureau ou la barre des tâches, qui n'ont pas de fenêtre à viser).
      Touches t;
      std::string erreur;
      if (!analyserTouches(p.valeur, t, erreur)) return quoi + " : ÉCHEC (" + erreur + ")";
      bool viser = c.racine && c.zone != "bureau" && c.zone != "barre des tâches";
      if (viser && GetForegroundWindow() != c.racine) ramenerAuPremierPlan(c.racine);
      ok = envoyerTouches(t);
      break;
    }
    case LANCER: {
      // « "C:\Programmes\X\x.exe" --option » : chemin entre guillemets puis paramètres ; sinon tout est
      // la cible (programme, document, dossier ou adresse web).
      std::wstring v = large(p.valeur), cible = v, params;
      if (!v.empty() && v[0] == L'"') {
        size_t fin = v.find(L'"', 1);
        if (fin != std::wstring::npos) {
          cible = v.substr(1, fin - 1);
          params = v.substr(fin + 1);
          params.erase(0, params.find_first_not_of(L' '));
        }
      }
      // Sur un fil à part : démarrer un programme prend parfois des centaines de ms, que le fil du pavé
      // ne doit pas attendre. L'échec éventuel arrive dans le journal de bord.
      std::thread([cible, params, valeur = p.valeur] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        if (!lancerCommeUtilisateur(cible, params, L""))  // jamais avec les droits administrateur de Doigté
          ecrire("  ! lancer %s : ÉCHEC (erreur %lu)\n", valeur.c_str(), GetLastError());
        CoUninitialize();
      }).detach();
      ok = true;
      break;
    }
    case MACRO: {  // comme un raccourci : la fenêtre sous le pointeur d'abord au premier plan
      bool viser = c.racine && c.zone != "bureau" && c.zone != "barre des tâches";
      if (viser && GetForegroundWindow() != c.racine) ramenerAuPremierPlan(c.racine);
      ok = jouerMacro(p.etapes, p.nom);
      if (!ok) return quoi + " : ignorée, une macro est déjà en cours";
      break;
    }
    default: break;
  }
  // Mode sans échec : 3 gestes de fermeture en moins de 5 s coupent les gestes de fermeture. Un pincement sur
  // le bouton d'une application ouverte en 3 fenêtres reste un seul geste voulu (comme « Fermer toutes les fenêtres »).
  if (ok && (a == FERMER || a == FORCER))
    noterFermetures(1, maintenantMs());  // un geste = une fermeture, même s'il ferme toutes les fenêtres d'une application
  return ok ? quoi : quoi + " : ÉCHEC (erreur " + std::to_string(GetLastError()) + ")";
}

// --- Pointeur : pendant un geste, l'action remplace la flèche -------------------
// Maquette « option A » validée : carré arrondi portant l'icône de l'action, point de clic
// au centre ; encre pour une action simple ; gestes à deux crans : même icône, clair puis foncé ;
// gris barré quand rien ne se passera. Dessiné par Doigté, indépendant du thème de pointeurs de
// Windows. Technique : SetSystemCursor remplace la flèche système (OCR_NORMAL, et OCR_APPSTARTING) ; SPI_SETCURSORS
// recharge exactement le thème de l'utilisateur. C'est un réglage global : voir les garde-fous.
enum class Icone { Agrandir, Avant, Reduire, Gauche, Droite, Plein, Sortir, Ouvrir, Fermer, Annule, Touches, HautGauche, HautDroite,
                   BasGauche, BasDroite, Centre, Retrecir };
enum class Teinte { Action, Cran1, Cran2, Annule };
struct Visuel { Icone ic = Icone::Annule; Teinte t = Teinte::Annule; };

constexpr UINT_PTR MINUTEUR_POINTEUR_PULSE = 3, MINUTEUR_POINTEUR_FIN = 4, MINUTEUR_POINTEUR_SECU = 5;
constexpr UINT POINTEUR_PULSE_MS = 150, POINTEUR_FIN_MS = 450, POINTEUR_ANNULE_MS = 300, POINTEUR_SECU_MS = 5000;

Visuel visuelDe(Action a) {
  switch (a) {
    case AGRANDIR: return {Icone::Agrandir, Teinte::Action};
    case F11: return {Icone::Plein, Teinte::Action};
    case SORTIR_F11: return {Icone::Sortir, Teinte::Action};
    case FERMER:
    case FERMER_ONGLET: return {Icone::Fermer, Teinte::Cran1};  // 1er cran : clair
    case FORCER: return {Icone::Fermer, Teinte::Cran2};  // 2e cran : même icône, foncée
    case REDUIRE: return {Icone::Reduire, Teinte::Action};
    case RESTAURER:
    case RETABLIR: return {Icone::Avant, Teinte::Action};
    case GAUCHE: return {Icone::Gauche, Teinte::Action};
    case DROITE: return {Icone::Droite, Teinte::Action};
    case HAUT_GAUCHE: return {Icone::HautGauche, Teinte::Action};
    case HAUT_DROITE: return {Icone::HautDroite, Teinte::Action};
    case BAS_GAUCHE: return {Icone::BasGauche, Teinte::Action};
    case BAS_DROITE: return {Icone::BasDroite, Teinte::Action};
    case CENTRER: return {Icone::Centre, Teinte::Action};
    case RETRECIR: return {Icone::Retrecir, Teinte::Action};
    case RAMENER: return {Icone::Avant, Teinte::Action};
    case OUVRIR: return {Icone::Ouvrir, Teinte::Action};
    case LANCER: return {Icone::Ouvrir, Teinte::Action};
    case TOUCHES: return {Icone::Touches, Teinte::Action};
    case MACRO: return {Icone::Touches, Teinte::Action};
    default: return {Icone::Annule, Teinte::Annule};
  }
}

void cheminArrondi(Gdiplus::GraphicsPath& p, float x, float y, float w, float h, float r) {
  float d = 2 * r;
  p.AddArc(x, y, d, d, 180, 90);
  p.AddArc(x + w - d, y, d, d, 270, 90);
  p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
  p.AddArc(x, y + h - d, d, d, 90, 90);
  p.CloseFigure();
}

// Les glyphes reprennent ceux de la maquette, dans une grille de 16 unités.
void dessinerGlyphe(Gdiplus::Graphics& g, Icone ic, Gdiplus::Color trait) {
  using namespace Gdiplus;
  auto lignes = [&](float largeur, std::initializer_list<std::initializer_list<double>> traits) {
    Pen pen(trait, largeur);
    pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    pen.SetLineJoin(LineJoinRound);
    for (auto& t : traits) {
      std::vector<PointF> pts;
      for (auto it = t.begin(); it + 1 < t.end(); it += 2) pts.emplace_back(REAL(*it), REAL(*(it + 1)));
      g.DrawLines(&pen, pts.data(), INT(pts.size()));
    }
  };
  auto cadre = [&](float x, float y, float w, float h, float largeur) {
    GraphicsPath p;
    cheminArrondi(p, x, y, w, h, 1.2f);
    Pen pen(trait, largeur);
    g.DrawPath(&pen, &p);
  };
  // Un écran (cadre) dont une partie est remplie en corail : moitié, quart, centre.
  auto zone = [&](float x, float y, float w, float h) {
    GraphicsPath p;
    cheminArrondi(p, x, y, w, h, 1.2f);
    SolidBrush corail(Color(255, 255, 91, 69));
    g.FillPath(&corail, &p);
    cadre(2.5f, 3.5f, 11, 9, 1.6f);
  };
  auto moitie = [&](float x) { zone(x, 3.5f, 5.5f, 9); };
  switch (ic) {
    case Icone::Agrandir: lignes(1.9f, {{3, 13.5, 13, 13.5}, {8, 11, 8, 3.2}, {4.8, 6.2, 8, 3, 11.2, 6.2}}); break;
    case Icone::Avant:
      cadre(2.5f, 5.5f, 8, 8, 1.7f);
      lignes(1.7f, {{5.5, 5.5, 5.5, 2.5, 13.5, 2.5, 13.5, 10.5, 10.5, 10.5}});
      break;
    case Icone::Reduire: lignes(1.9f, {{3, 13.5, 13, 13.5}, {8, 2.5, 8, 10}, {4.8, 7, 8, 10.2, 11.2, 7}}); break;
    case Icone::Gauche: moitie(2.5f); break;
    case Icone::Droite: moitie(8); break;
    case Icone::HautGauche: zone(2.5f, 3.5f, 5.5f, 4.5f); break;
    case Icone::HautDroite: zone(8, 3.5f, 5.5f, 4.5f); break;
    case Icone::BasGauche: zone(2.5f, 8, 5.5f, 4.5f); break;
    case Icone::BasDroite: zone(8, 8, 5.5f, 4.5f); break;
    case Icone::Centre:  // le même rectangle, au milieu, avec des repères vers le centre
      zone(5.5f, 6, 5, 4);
      lignes(1.4f, {{8, 3.5, 8, 4.6}, {8, 11.4, 8, 12.5}, {2.5, 8, 3.6, 8}, {12.4, 8, 13.5, 8}});
      break;
    case Icone::Retrecir:  // une colonne plus petite, et des flèches qui rentrent
      zone(6, 5.5f, 4, 5);
      lignes(1.4f, {{3.6, 5, 5, 6.2}, {12.4, 5, 11, 6.2}, {3.6, 11, 5, 9.8}, {12.4, 11, 11, 9.8}});
      break;
    case Icone::Plein:
      lignes(1.9f, {{2.5, 6.2, 2.5, 2.5, 6.2, 2.5}, {9.8, 2.5, 13.5, 2.5, 13.5, 6.2},
                    {13.5, 9.8, 13.5, 13.5, 9.8, 13.5}, {6.2, 13.5, 2.5, 13.5, 2.5, 9.8}});
      break;
    case Icone::Sortir:
      lignes(1.9f, {{6, 2.5, 6, 6, 2.5, 6}, {10, 2.5, 10, 6, 13.5, 6}, {13.5, 10, 10, 10, 10, 13.5},
                    {2.5, 10, 6, 10, 6, 13.5}});
      break;
    case Icone::Ouvrir:
      lignes(1.8f, {{7, 3.5, 3.5, 3.5, 3.5, 12.5, 12.5, 12.5, 12.5, 9}, {8, 8, 13.5, 2.5}, {9.5, 2.5, 13.5, 2.5, 13.5, 6.5}});
      break;
    case Icone::Fermer: lignes(2.2f, {{4, 4, 12, 12}, {12, 4, 4, 12}}); break;
    case Icone::Annule: {
      Pen pen(trait, 1.9f);
      g.DrawEllipse(&pen, 2.7f, 2.7f, 10.6f, 10.6f);
      lignes(1.9f, {{4.3, 11.7, 11.7, 4.3}});
      break;
    }
    case Icone::Touches: {  // un clavier : le geste envoie un raccourci
      cadre(2, 4, 12, 8.5f, 1.6f);
      lignes(1.8f, {{4.6, 7, 4.7, 7}, {7.4, 7, 7.5, 7}, {10.2, 7, 10.3, 7}, {5.5, 10, 10.5, 10}});
      break;
    }
  }
}

// Dessine le pointeur dans un carré de la taille de l'image, à partir d'une grille de 32 unités.
void dessinerPointeur(Gdiplus::Bitmap& bmp, Visuel v, bool halo) {
  using namespace Gdiplus;
  Graphics g(&bmp);
  g.SetSmoothingMode(SmoothingModeAntiAlias);
  g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
  REAL k = REAL(bmp.GetWidth()) / 32.0f;
  g.ScaleTransform(k, k);
  Color corps(255, 23, 25, 43), bord(255, 255, 255, 255), trait(255, 255, 255, 255);
  float epaisseur = 1.5f;
  if (v.t == Teinte::Cran1) corps = Color(255, 255, 255, 255), bord = trait = Color(255, 180, 35, 24), epaisseur = 1.8f;
  if (v.t == Teinte::Cran2) corps = Color(255, 180, 35, 24);
  if (v.t == Teinte::Annule) corps = Color(255, 228, 230, 238), bord = Color(255, 138, 143, 168), trait = Color(255, 74, 78, 102);
  if (halo) {  // la pulsation du relâchement
    SolidBrush b(Color(95, 255, 91, 69));
    g.FillEllipse(&b, 0.3f, 0.3f, 31.4f, 31.4f);
  }
  GraphicsPath ombre, forme;
  cheminArrondi(ombre, 3, 4.5f, 26, 26, 8);
  cheminArrondi(forme, 3, 3, 26, 26, 8);
  SolidBrush bo(Color(v.t == Teinte::Annule ? 46 : 72, 23, 25, 43)), bc(corps);
  g.FillPath(&bo, &ombre);
  g.FillPath(&bc, &forme);
  Pen pb(bord, epaisseur);
  g.DrawPath(&pb, &forme);
  g.TranslateTransform(8, 8);
  dessinerGlyphe(g, v.ic, trait);
}

HCURSOR creerCurseur(Visuel v, bool halo, int taille) {
  Gdiplus::Bitmap bmp(taille, taille, PixelFormat32bppARGB);
  dessinerPointeur(bmp, v, halo);
  HICON icone = nullptr;
  if (bmp.GetHICON(&icone) != Gdiplus::Ok || !icone) return nullptr;
  ICONINFO ii{};
  GetIconInfo(icone, &ii);
  ii.fIcon = FALSE;
  ii.xHotspot = ii.yHotspot = DWORD(taille / 2);  // point de clic au centre, là où était la pointe
  HCURSOR c = reinterpret_cast<HCURSOR>(CreateIconIndirect(&ii));
  if (ii.hbmColor) DeleteObject(ii.hbmColor);
  if (ii.hbmMask) DeleteObject(ii.hbmMask);
  DestroyIcon(icone);
  return c;
}

// Taille : celle choisie dans Accessibilité › Pointeur de la souris (CursorBaseSize, 32 par défaut),
// à l'échelle de l'écran où se trouve la fenêtre.
int taillePointeur(HWND ref) {
  DWORD base = 32, n = sizeof base;
  RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Cursors", L"CursorBaseSize", RRF_RT_REG_DWORD, nullptr, &base, &n);
  UINT dpi = ref ? GetDpiForWindow(ref) : GetDpiForSystem();
  if (!dpi) dpi = 96;
  return std::clamp(MulDiv(int(base), int(dpi), 96), 32, 256);
}

std::map<long long, HCURSOR> g_curseurs;
bool g_pointeurModifie = false;
Visuel g_visuelAffiche;
bool g_aVisuel = false;
std::wstring g_marqueurPointeur;  // présent tant que la flèche est remplacée : survit à un plantage

void rafraichirCurseur() {  // Windows ne redessine le pointeur qu'au prochain mouvement : on le provoque
  POINT p;
  if (GetCursorPos(&p)) SetCursorPos(p.x, p.y);
}

void retablirPointeur() {
  Chrono ch{g_msPointeur, g_msImbrique};
  if (g_hwnd) {
    KillTimer(g_hwnd, MINUTEUR_POINTEUR_PULSE);
    KillTimer(g_hwnd, MINUTEUR_POINTEUR_FIN);
    KillTimer(g_hwnd, MINUTEUR_POINTEUR_SECU);
  }
  g_aVisuel = false;
  if (!g_pointeurModifie) return;
  SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0);  // recharge le thème de pointeurs de l'utilisateur
  g_pointeurModifie = false;
  if (!g_marqueurPointeur.empty()) DeleteFileW(g_marqueurPointeur.c_str());
  rafraichirCurseur();
}

void montrerPointeur(Visuel v, bool halo, HWND ref) {
  Chrono ch{g_msPointeur, g_msImbrique};
  if (g_opt.sansPointeur || g_reglages.affichage != "pointeur") return;
  int taille = taillePointeur(ref);
  long long cle = (static_cast<long long>(taille) << 16) | (int(v.ic) << 8) | (int(v.t) << 4) | (halo ? 1 : 0);
  HCURSOR c = g_curseurs.count(cle) ? g_curseurs[cle] : (g_curseurs[cle] = creerCurseur(v, halo, taille));
  if (!c) return;
  if (!g_pointeurModifie && !g_marqueurPointeur.empty()) {
    HANDLE f = CreateFileW(g_marqueurPointeur.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
  }
  g_pointeurModifie = true;
  SetSystemCursor(CopyCursor(c), OCR_NORMAL);  // SetSystemCursor détruit le pointeur reçu : on lui donne une copie
  // Constaté à l'essai : en lançant le Bloc-notes, l'icône clignotait. Pendant qu'un programme
  // démarre, Windows montre son pointeur « démarrage en cours » (flèche + sablier) au lieu de la
  // flèche : les deux alternaient. Doigté remplace donc les deux ; SPI_SETCURSORS les rétablit ensemble.
  SetSystemCursor(CopyCursor(c), OCR_APPSTARTING);
  rafraichirCurseur();
  g_visuelAffiche = v;
  g_aVisuel = true;
  if (g_hwnd) SetTimer(g_hwnd, MINUTEUR_POINTEUR_SECU, POINTEUR_SECU_MS, nullptr);  // quoi qu'il arrive, la flèche revient
}

// --- Bulle d'action ------------------------------------------------------------
// Près du pointeur, une petite étiquette (icône 18 px + un ou deux mots) montre l'action du geste en
// cours, puis confirme au relâchement et s'efface en fondu (300 ms). Elle remplace par défaut le
// changement de pointeur : aucun réglage global de Windows n'est touché, et plus de rectangle noir.
// Fenêtre superposée en couches (transparence par pixel), jamais active, traversée par les clics.
constexpr UINT_PTR MINUTEUR_BULLE_TENUE = 6, MINUTEUR_BULLE_FONDU = 7;
constexpr UINT BULLE_TENUE_MS = 450, BULLE_TENUE_ANNULE_MS = 300, BULLE_FONDU_MS = 300, BULLE_ENTREE_MS = 120,
               BULLE_PAS_MS = 15;

HWND g_bulle = nullptr;
int g_bulleAlpha = 0, g_bulleCible = 0;  // 0 à 255
std::string g_bulleCle;                  // ce qui est affiché : pour ne pas redessiner pour rien
bool g_bulleVisible = false;


int g_themeForce = -1;  // essais : 1 clair, 0 sombre, -1 celui de Windows
std::vector<std::pair<std::vector<BYTE>, SIZE>>* g_capturesBulle = nullptr;  // essais : copie de chaque bulle dessinée

bool themeClair() {  // les surfaces du système (barre des tâches, menus) : SystemUsesLightTheme
  if (g_themeForce >= 0) return g_themeForce == 1;
  DWORD v = 1, t = sizeof v;
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
               L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &t);
  return v != 0;
}

struct LookBulle {
  const char* icone = "rien";
  std::string texte = "Annulé";
  int style = 0;  // 0 action, 1 annulé (atténué), 2 destructif (forcer), 3 avertissement (ambre)
};

LookBulle lookBulle(const Plan& p) {
  switch (p.a) {
    case AGRANDIR: return {"agrandir", "Agrandir", 0};
    case RESTAURER: return {"agrandir", "Restaurer", 0};
    case RETABLIR: return {"agrandir", "Restaurer", 0};
    case REDUIRE: return {"reduire", "Réduire", 0};
    case GAUCHE: return {"ancrer-gauche", "À gauche", 0};
    case DROITE: return {"ancrer-droite", "À droite", 0};
    case HAUT_GAUCHE: return {"ancrer-haut-gauche", "En haut à gauche", 0};
    case HAUT_DROITE: return {"ancrer-haut-droite", "En haut à droite", 0};
    case BAS_GAUCHE: return {"ancrer-bas-gauche", "En bas à gauche", 0};
    case BAS_DROITE: return {"ancrer-bas-droite", "En bas à droite", 0};
    case CENTRER: return {"centrer", "Centrer", 0};
    case RETRECIR: return {"retrecir", "Rétrécir", 0};
    case RAMENER: return {"alerte", "Question en attente", 3};
    case F11: return {"plein-ecran", "Plein écran", 0};
    case SORTIR_F11: return {"sortir-plein-ecran", "Fenêtré", 0};
    case FERMER: return {"fermer", "Fermer", 0};
    case FERMER_ONGLET: return {"fermer", "Fermer l'onglet", 0};
    case FORCER: return {"forcer", "Forcer", 2};
    case OUVRIR: return {"rouvrir", "Rouvrir", 0};
    case TOUCHES: {
      std::string t;  // « Ctrl+Maj+T » → « Ctrl + Maj + T »
      for (char c : p.valeur) t += c == '+' ? std::string(" + ") : std::string(1, c);
      return {"touches", t.size() > 24 ? "Touches" : t, 0};
    }
    case LANCER: return {"lancer", "Ouvrir", 0};
    case MACRO: return {"reprendre", "Macro", 0};
    default: return {"rien", "Annulé", 1};
  }
}

LRESULT CALLBACK procBulle(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_NCHITTEST) return HTTRANSPARENT;
  if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
  return DefWindowProcW(h, m, w, l);
}

void appliquerAlphaBulle();

// Dessine la bulle et la place près du pointeur (sans l'afficher si elle est cachée).
void dessinerBulle(const LookBulle& look) {
  using namespace Gdiplus;
  Chrono ch{g_msPointeur, g_msImbrique};  // compté avec le pointeur : le « retour visuel »
  if (!g_bulle) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = procBulle;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DoigteBulle";
    RegisterClassW(&wc);
    g_bulle = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                              wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_bulle) return;
  }
  POINT pt;
  GetCursorPos(&pt);
  HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  UINT dpiX = 96, dpiY = 96;
  GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
  const float s = dpiX / 96.0f;
  const bool clair = themeClair();
  const Color fond = clair ? Color(238, 255, 255, 255) : Color(235, 22, 25, 32);
  const Color bord = clair ? Color(255, 226, 229, 234) : Color(255, 38, 43, 54);
  Color encre = clair ? Color(255, 17, 19, 24) : Color(255, 236, 238, 242);
  if (look.style == 1) encre = clair ? Color(255, 94, 102, 115) : Color(255, 146, 154, 166);
  if (look.style == 2) encre = clair ? Color(255, 220, 38, 38) : Color(255, 248, 113, 113);
  if (look.style == 3) encre = clair ? Color(255, 180, 83, 9) : Color(255, 251, 191, 36);  // avertissement, ambre

  FontFamily famille(L"Segoe UI Semibold");  // semi-gras : lisible sans être lourd
  FontFamily repli(L"Segoe UI");
  Font police(famille.IsAvailable() ? &famille : &repli, 13.0f * s, famille.IsAvailable() ? FontStyleRegular : FontStyleBold, UnitPixel);
  std::wstring texte = large(look.texte);
  RectF mesure;
  {
    Bitmap b(1, 1, PixelFormat32bppPARGB);
    Graphics g(&b);
    g.MeasureString(texte.c_str(), -1, &police, PointF(0, 0), &mesure);
  }
  const float marge = 10 * s, haut = 32 * s, icone = 18 * s, ecart = 7 * s, rayon = 10 * s;
  const float larg = std::ceil(10 * s + icone + ecart + mesure.Width + 10 * s);
  const int W = int(larg + 2 * marge), H = int(haut + 2 * marge);

  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = W;
  bi.bmiHeader.biHeight = -H;  // de haut en bas
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  void* bits = nullptr;
  HDC ecran = GetDC(nullptr);
  HDC dc = CreateCompatibleDC(ecran);
  HBITMAP dib = CreateDIBSection(ecran, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  HGDIOBJ ancien = SelectObject(dc, dib);
  {
    Bitmap bmp(W, H, W * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));  // alpha prémultiplié
    Graphics g(&bmp);
    g.Clear(Color(0, 0, 0, 0));
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);  // pas de ClearType sur un fond transparent
    auto pilule = [&](GraphicsPath& c, float x, float y, float w, float h, float r) {
      float d = 2 * r;
      c.AddArc(x, y, d, d, 180, 90);
      c.AddArc(x + w - d, y, d, d, 270, 90);
      c.AddArc(x + w - d, y + h - d, d, d, 0, 90);
      c.AddArc(x, y + h - d, d, d, 90, 90);
      c.CloseFigure();
    };
    for (int i = 3; i >= 1; i--) {  // ombre douce, sans flou coûteux
      GraphicsPath o;
      pilule(o, marge - i * s, marge - i * s + 2 * s, larg + 2 * i * s, haut + 2 * i * s, rayon + i * s);
      SolidBrush b(Color(BYTE(clair ? 7 * (4 - i) : 14 * (4 - i)), 0, 0, 0));
      g.FillPath(&b, &o);
    }
    GraphicsPath c;
    pilule(c, marge, marge, larg, haut, rayon);
    SolidBrush bf(fond);
    g.FillPath(&bf, &c);
    Pen pb(bord, 1.0f * s);
    g.DrawPath(&pb, &c);
    dessinerIconeDoigte(g, look.icone, encre, marge + 10 * s, marge + (haut - icone) / 2, icone);
    SolidBrush bt(encre);
    g.DrawString(texte.c_str(), -1, &police, PointF(marge + 10 * s + icone + ecart, marge + (haut - mesure.Height) / 2), &bt);
  }
  if (g_capturesBulle) {
    const BYTE* o = static_cast<const BYTE*>(bits);
    g_capturesBulle->push_back({std::vector<BYTE>(o, o + size_t(W) * H * 4), SIZE{W, H}});
  }
  // Près du pointeur, en bas à droite ; à gauche ou au-dessus si le bord de l'écran est trop près.
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(mon, &mi);
  int x = pt.x + int(14 * s) - int(marge), y = pt.y + int(20 * s) - int(marge);
  if (x + W > mi.rcWork.right) x = pt.x - W - int(4 * s) + int(marge);
  if (y + H > mi.rcWork.bottom) y = pt.y - H - int(4 * s) + int(marge);
  POINT pos{x, y}, origine{0, 0};
  SIZE taille{W, H};
  BLENDFUNCTION bl{AC_SRC_OVER, 0, BYTE(g_bulleAlpha), AC_SRC_ALPHA};
  UpdateLayeredWindow(g_bulle, ecran, &pos, &taille, dc, &origine, 0, &bl, ULW_ALPHA);
  SelectObject(dc, ancien);
  DeleteObject(dib);
  DeleteDC(dc);
  ReleaseDC(nullptr, ecran);
}

void appliquerAlphaBulle() {
  if (!g_bulle) return;
  BLENDFUNCTION bl{AC_SRC_OVER, 0, BYTE(g_bulleAlpha), AC_SRC_ALPHA};
  UpdateLayeredWindow(g_bulle, nullptr, nullptr, nullptr, nullptr, nullptr, 0, &bl, ULW_ALPHA);
}

// Montre (ou met à jour) la bulle. « final » : le geste vient d'être relâché ; elle reste un instant
// puis s'efface en fondu.
void montrerLook(const LookBulle& look, bool final, UINT tenueMs);
void montrerBulle(const Plan& p, bool final) {
  LookBulle look = lookBulle(p);
  montrerLook(look, final, look.style == 1 ? BULLE_TENUE_ANNULE_MS : BULLE_TENUE_MS);
}

// Un avertissement (style 3, ambre) qui reste lisible plus longtemps : fenêtre administrateur, par exemple.
void montrerAvis(const char* icone, const std::string& texte) {
  if (g_reglages.affichage == "aucun" || !g_hwnd) return;
  montrerLook(LookBulle{icone, texte, 3}, true, 2600);
}

void montrerLook(const LookBulle& look, bool final, UINT tenueMs) {
  std::string cle = std::string(look.icone) + "|" + look.texte + "|" + std::to_string(look.style);
  KillTimer(g_hwnd, MINUTEUR_BULLE_TENUE);
  if (cle != g_bulleCle || !g_bulleVisible) {
    dessinerBulle(look);
    g_bulleCle = cle;
  }
  if (!g_bulle) return;
  if (!g_bulleVisible) {
    ShowWindow(g_bulle, SW_SHOWNOACTIVATE);
    SetWindowPos(g_bulle, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    g_bulleVisible = true;
  }
  g_bulleCible = 255;
  SetTimer(g_hwnd, MINUTEUR_BULLE_FONDU, BULLE_PAS_MS, nullptr);
  if (final) SetTimer(g_hwnd, MINUTEUR_BULLE_TENUE, tenueMs, nullptr);
  else SetTimer(g_hwnd, MINUTEUR_BULLE_TENUE, POINTEUR_SECU_MS, nullptr);  // garde-fou : jamais une bulle orpheline
}

void cacherBulle(bool tout_de_suite) {
  if (g_hwnd) KillTimer(g_hwnd, MINUTEUR_BULLE_TENUE);
  if (!g_bulleVisible) return;
  g_bulleCible = 0;
  if (tout_de_suite) {
    g_bulleAlpha = 0;
    appliquerAlphaBulle();
    ShowWindow(g_bulle, SW_HIDE);
    g_bulleVisible = false;
    g_bulleCle.clear();
    if (g_hwnd) KillTimer(g_hwnd, MINUTEUR_BULLE_FONDU);
    return;
  }
  SetTimer(g_hwnd, MINUTEUR_BULLE_FONDU, BULLE_PAS_MS, nullptr);
}

// Un pas d'animation : entrée en 120 ms, fondu de sortie en 300 ms.
void pasBulle() {
  int pas = g_bulleCible > g_bulleAlpha ? 255 * int(BULLE_PAS_MS) / int(BULLE_ENTREE_MS) + 1
                                        : -(255 * int(BULLE_PAS_MS) / int(BULLE_FONDU_MS) + 1);
  g_bulleAlpha = pas > 0 ? std::min(g_bulleCible, g_bulleAlpha + pas) : std::max(g_bulleCible, g_bulleAlpha + pas);
  appliquerAlphaBulle();
  if (g_bulleAlpha == g_bulleCible) {
    KillTimer(g_hwnd, MINUTEUR_BULLE_FONDU);
    if (g_bulleAlpha == 0) {
      ShowWindow(g_bulle, SW_HIDE);
      g_bulleVisible = false;
      g_bulleCle.clear();
    }
  }
}

// --- Fenêtres administrateur ------------------------------------------------------
// Retour d'essai : aucun geste ne marchait sur une application lancée en administrateur
// (Gestionnaire des tâches…). C'est l'isolation des privilèges de Windows (UIPI) : un programme normal ne
// peut ni lire le pavé quand une telle fenêtre est devant, ni la déplacer, ni lui envoyer de touches.
// Deux réponses : le dire clairement (une bulle ambre la première fois qu'une telle fenêtre passe devant),
// et le « mode administrateur » (Général), où une tâche planifiée lance Doigté avec les droits les plus
// élevés à l'ouverture de session, sans demande de confirmation à chaque fois.

// Le niveau d'intégrité d'un processus (0x2000 normal, 0x3000 administrateur, 0x4000 système) ; 0 si
// Windows refuse de le dire.
DWORD niveauIntegrite(HANDLE proc) {
  HANDLE jeton = nullptr;
  if (!OpenProcessToken(proc, TOKEN_QUERY, &jeton)) return 0;
  BYTE tampon[64];
  DWORD n = 0, niveau = 0;
  if (GetTokenInformation(jeton, TokenIntegrityLevel, tampon, sizeof tampon, &n)) {
    PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(tampon)->Label.Sid;
    niveau = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
  }
  CloseHandle(jeton);
  return niveau;
}

bool estEleve() {
  static int eleve = -1;
  if (eleve < 0) eleve = niveauIntegrite(GetCurrentProcess()) >= SECURITY_MANDATORY_HIGH_RID;
  return eleve == 1;
}

// Vrai si la fenêtre appartient à un processus plus privilégié que Doigté : ses gestes n'y peuvent rien.
// Un processus dont Windows refuse de dire le niveau est, en pratique, plus privilégié.
bool fenetreInaccessible(HWND w, std::string* exe) {
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (!pid) return false;
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return false;  // processus protégé du système : rien à signaler à l'utilisateur
  DWORD lui = niveauIntegrite(h);
  CloseHandle(h);
  DWORD moi = niveauIntegrite(GetCurrentProcess());
  *exe = nomExe(w);
  return lui == 0 ? moi < SECURITY_MANDATORY_HIGH_RID : lui > moi;
}

// Appelé par Windows quand une autre fenêtre passe au premier plan (hors contexte : sans injection).
std::vector<HWND> g_avisAdminDonnes;  // une fois par fenêtre et par session suffit
void CALLBACK surPremierPlan(HWINEVENTHOOK, DWORD, HWND w, LONG objet, LONG, DWORD, DWORD) {
  if (objet != OBJID_WINDOW || !w || g_pause || estEleve()) return;
  HWND r = GetAncestor(w, GA_ROOT);
  if (!r || std::find(g_avisAdminDonnes.begin(), g_avisAdminDonnes.end(), r) != g_avisAdminDonnes.end()) return;
  std::string exe;
  if (!fenetreInaccessible(r, &exe)) return;
  g_avisAdminDonnes.push_back(r);
  if (g_avisAdminDonnes.size() > 64) g_avisAdminDonnes.erase(g_avisAdminDonnes.begin());
  ecrire("  ! %s tourne en administrateur : Windows empêche Doigté d'y agir. Réglages › Général › Fenêtres "
         "administrateur.\n", exe.c_str());
  montrerAvis("alerte", "Fenêtre admin : gestes inactifs");
}

// Doigté en administrateur ne doit rien lancer avec ses droits (une application ouverte par un geste, la
// fenêtre de réglages) : on demande au bureau de Windows (l'Explorateur, lui au niveau normal) de le faire.
// Méthode connue (Raymond Chen) : la vue du bureau → IShellDispatch2::ShellExecute.
// Installé par le Store, un programme lancé directement par Doigté vivrait dans son paquet (ses écritures
// dans %APPDATA% détournées vers celui de Doigté) : on passe donc aussi par le bureau.
bool lancerCommeUtilisateur(const std::wstring& cible, const std::wstring& params, const std::wstring& dossier, bool parLeBureau) {
  if (!estEleve() && !parLeBureau && !paquet::actif())
    return INT_PTR(ShellExecuteW(nullptr, L"open", cible.c_str(), params.empty() ? nullptr : params.c_str(),
                                 dossier.empty() ? nullptr : dossier.c_str(), SW_SHOWNORMAL)) > 32;
  return lancerParLeBureau(cible, params, dossier);  // bureau.h, partagé avec l'installeur
}

LONG WINAPI surPlantage(EXCEPTION_POINTERS*) {
  if (g_pointeurModifie) SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0);
  if (AGENT) noterPlantage();  // 3 plantages en 10 minutes : mode sans échec au lancement suivant
  return EXCEPTION_CONTINUE_SEARCH;
}

void preparerPointeur() {
  wchar_t chemin[MAX_PATH];
  GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  wcscpy_s(chemin, fichierDonnees(L"pointeur_modifie.marqueur").c_str());
  g_marqueurPointeur = chemin;
  SetUnhandledExceptionFilter(surPlantage);
  if (GetFileAttributesW(chemin) != INVALID_FILE_ATTRIBUTES) {  // la session précédente a planté pointeur changé
    SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0);
    DeleteFileW(chemin);
    printf("  Pointeur de l'utilisateur rétabli après un arrêt anormal de la session précédente.\n");
  }
}

// Empreinte de l'image d'un pointeur système : pour vérifier que c'est bien celui de l'utilisateur
// qui revient, et pas seulement que Doigté le croit.
// 32512 = IDC_ARROW, 32650 = IDC_APPSTARTING (en version large : ce fichier compile sans UNICODE).
unsigned long long empreintePointeur(LPCWSTR id) {
  ICONINFO ii{};
  if (!GetIconInfo(LoadCursorW(nullptr, id), &ii)) return 0;
  unsigned long long h = 1469598103934665603ull;
  for (HBITMAP b : {ii.hbmMask, ii.hbmColor}) {
    if (!b) continue;
    BITMAP bm{};
    GetObjectW(b, sizeof bm, &bm);
    std::vector<unsigned char> o(size_t(bm.bmWidthBytes) * bm.bmHeight);
    GetBitmapBits(b, LONG(o.size()), o.data());
    for (unsigned char x : o) h = (h ^ x) * 1099511628211ull;
    DeleteObject(b);
  }
  return h;
}

// --- Export des icônes (--exporter-icones, --icones-js) ------------------------------------------
// Une seule source, icones.h : l'icône .ico des exécutables, les SVG, la planche de contrôle et la
// table injectée dans la page des réglages à la compilation sortent toutes d'ici.
CLSID clsidPng() {
  CLSID png{};
  UINT nb = 0, octets = 0;
  Gdiplus::GetImageEncodersSize(&nb, &octets);
  std::vector<BYTE> tampon(octets);
  auto* enc = reinterpret_cast<Gdiplus::ImageCodecInfo*>(tampon.data());
  Gdiplus::GetImageEncoders(nb, octets, enc);
  for (UINT i = 0; i < nb; i++)
    if (!wcscmp(enc[i].MimeType, L"image/png")) png = enc[i].Clsid;
  return png;
}

std::vector<BYTE> pngDuLogo(int taille, bool pause) {
  using namespace Gdiplus;
  Bitmap bmp(taille, taille, PixelFormat32bppARGB);
  {
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    dessinerLogoDoigte(g, 0, 0, REAL(taille), pause);
  }
  IStream* flux = nullptr;
  std::vector<BYTE> r;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &flux))) return r;
  CLSID png = clsidPng();
  if (bmp.Save(flux, &png, nullptr) == Ok) {
    STATSTG st{};
    flux->Stat(&st, STATFLAG_NONAME);
    r.resize(size_t(st.cbSize.QuadPart));
    LARGE_INTEGER zero{};
    flux->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG lus = 0;
    flux->Read(r.data(), ULONG(r.size()), &lus);
  }
  flux->Release();
  return r;
}

bool ecrireFichierTexte(const std::wstring& chemin, const std::string& texte) {
  FILE* f = nullptr;
  if (_wfopen_s(&f, chemin.c_str(), L"wb") || !f) return false;
  fwrite(texte.data(), 1, texte.size(), f);
  return fclose(f) == 0;
}

// Icône Windows : chaque taille en PNG (accepté depuis Vista, et par rc.exe).
bool ecrireIco(const std::wstring& chemin, bool pause) {
  const int tailles[] = {16, 20, 24, 32, 40, 48, 64, 256};
  std::vector<std::vector<BYTE>> images;
  for (int t : tailles) images.push_back(pngDuLogo(t, pause));
  std::string ico;
  auto mot = [&](uint16_t v) { ico += char(v & 0xFF); ico += char(v >> 8); };
  auto dmot = [&](uint32_t v) { mot(uint16_t(v & 0xFFFF)); mot(uint16_t(v >> 16)); };
  mot(0); mot(1); mot(uint16_t(images.size()));
  uint32_t decalage = 6 + 16 * uint32_t(images.size());
  for (size_t i = 0; i < images.size(); i++) {
    ico += char(tailles[i] >= 256 ? 0 : tailles[i]);
    ico += char(tailles[i] >= 256 ? 0 : tailles[i]);
    ico += char(0); ico += char(0);
    mot(1); mot(32);
    dmot(uint32_t(images[i].size()));
    dmot(decalage);
    decalage += uint32_t(images[i].size());
  }
  for (auto& im : images) ico.append(reinterpret_cast<const char*>(im.data()), im.size());
  return ecrireFichierTexte(chemin, ico);
}

// Les images du paquet Store (store\images, --images-store) : le logo dessiné ici, centré sur fond transparent
// aux tailles que demande le manifeste. Le logo occupe la hauteur moins une marge, comme les tuiles de Windows.
bool ecrireLogoCadre(const std::wstring& chemin, int largeur, int hauteur, int logo) {
  using namespace Gdiplus;
  Bitmap bmp(largeur, hauteur, PixelFormat32bppARGB);
  {
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.Clear(Color(0, 0, 0, 0));
    dessinerLogoDoigte(g, REAL(largeur - logo) / 2, REAL(hauteur - logo) / 2, REAL(logo), false);
  }
  CLSID png = clsidPng();
  return bmp.Save(chemin.c_str(), &png, nullptr) == Ok;
}
int exporterImagesStore(const wchar_t* dossier) {
  std::wstring d = dossier;
  CreateDirectoryW(d.c_str(), nullptr);
  struct { const wchar_t* nom; int l, h, logo; } images[] = {
      {L"StoreLogo.scale-100.png", 50, 50, 50}, {L"Square44x44Logo.scale-100.png", 44, 44, 44},
      {L"Square150x150Logo.scale-100.png", 150, 150, 96}, {L"Wide310x150Logo.scale-100.png", 310, 150, 96},
      {L"StoreLogo.scale-200.png", 100, 100, 100}, {L"Square44x44Logo.scale-200.png", 88, 88, 88},
      {L"Square150x150Logo.scale-200.png", 300, 300, 192}, {L"Wide310x150Logo.scale-200.png", 620, 300, 192},
      {L"Square44x44Logo.targetsize-24_altform-unplated.png", 24, 24, 24},
      {L"Square44x44Logo.targetsize-48_altform-unplated.png", 48, 48, 48},
      {L"Square44x44Logo.targetsize-256_altform-unplated.png", 256, 256, 256}};
  bool ok = true;
  for (auto& i : images) ok = ecrireLogoCadre(d + L"\\" + i.nom, i.l, i.h, i.logo) && ok;
  printf(ok ? "Images du Store écrites.\n" : "Échec d'écriture d'une image du Store.\n");
  return ok ? 0 : 1;
}

int exporterIcones(const wchar_t* dossier) {
  using namespace Gdiplus;
  std::wstring d = dossier;
  CreateDirectoryW(d.c_str(), nullptr);
  CreateDirectoryW((d + L"\\svg").c_str(), nullptr);
  bool ok = ecrireIco(d + L"\\doigte.ico", false) && ecrireIco(d + L"\\doigte-pause.ico", true);
  ok = ecrireFichierTexte(d + L"\\doigte.svg", svgLogo(false)) && ok;
  ok = ecrireFichierTexte(d + L"\\doigte-pause.svg", svgLogo(true)) && ok;
  int n = 0;
  for (const IconeDoigte& i : ICONES_DOIGTE) {
    ok = ecrireFichierTexte(d + L"\\svg\\" + large(i.nom) + L".svg", svgIcone(i.nom)) && ok;
    n++;
  }
  // Planche de contrôle : chaque icône en 18 et 24 px, clair puis sombre ; le logo de 16 à 64 px.
  const int colonnes = 9, pas = 96, lignes = (n + colonnes - 1) / colonnes, l = colonnes * pas + 32, h = 2 * lignes * 76 + 150;
  Bitmap planche(l, h, PixelFormat32bppARGB);
  {
    Graphics g(&planche);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    SolidBrush clair(Color(255, 245, 246, 247)), sombre(Color(255, 15, 17, 21));
    g.FillRectangle(&clair, 0, 0, l, lignes * 76 + 16);
    g.FillRectangle(&sombre, 0, lignes * 76 + 16, l, lignes * 76 + 16);
    FontFamily famille(L"Segoe UI");
    Font police(&famille, 9.0f, FontStyleRegular, UnitPixel);
    for (int fond = 0; fond < 2; fond++) {
      Color encre = fond ? Color(255, 236, 238, 242) : Color(255, 17, 19, 24);
      Color doux = fond ? Color(255, 146, 154, 166) : Color(255, 94, 102, 115);
      SolidBrush texte(doux);
      int i = 0;
      for (const IconeDoigte& ic : ICONES_DOIGTE) {
        float x = 16.0f + (i % colonnes) * pas, y = 12.0f + (i / colonnes) * 76 + fond * (lignes * 76 + 16);
        dessinerIconeDoigte(g, ic.nom, encre, x, y, 24);
        dessinerIconeDoigte(g, ic.nom, encre, x + 34, y + 3, 18);
        g.DrawString(large(ic.nom).c_str(), -1, &police, PointF(x, y + 34), &texte);
        i++;
      }
    }
    float x = 16, y = float(2 * lignes * 76 + 40);
    for (int t : {16, 20, 24, 32, 48, 64}) {
      dessinerLogoDoigte(g, x, y + 64 - t, REAL(t), false);
      dessinerLogoDoigte(g, x, y + 64 - t + 0, REAL(t), false);
      x += t + 16;
    }
    for (int t : {16, 32, 64}) {
      dessinerLogoDoigte(g, x, y + 64 - t, REAL(t), true);
      x += t + 16;
    }
  }
  CLSID png = clsidPng();
  ok = planche.Save((d + L"\\planche-icones.png").c_str(), &png, nullptr) == Ok && ok;
  printf("%d icônes, doigte.ico, doigte-pause.ico, SVG et planche-icones.png dans %s : %s\n", n, utf8(dossier).c_str(),
         ok ? "RÉUSSI" : "ÉCHEC");
  return ok ? 0 : 1;
}
// Planche de contrôle : les douze pointeurs en 64 px sur fond clair et sombre, puis en 32 px.
int testerPointeurs() {
  g_reglages.affichage = "pointeur";  // ce test porte sur l'option « pointeur » (la bulle a son propre test)
  using namespace Gdiplus;
  const Visuel tous[] = {{Icone::Agrandir, Teinte::Action}, {Icone::Avant, Teinte::Action}, {Icone::Reduire, Teinte::Action},
                         {Icone::Gauche, Teinte::Action},   {Icone::Droite, Teinte::Action}, {Icone::Plein, Teinte::Action},
                         {Icone::Sortir, Teinte::Action},   {Icone::Ouvrir, Teinte::Action}, {Icone::Touches, Teinte::Action},
                         {Icone::Fermer, Teinte::Cran1},
                         {Icone::Fermer, Teinte::Cran2},    {Icone::Annule, Teinte::Annule}};
  const int n = 12, pas = 88, l = n * pas + 24, h = 3 * 96 + 24;
  Bitmap feuille(l, h, PixelFormat32bppARGB);
  {
    Graphics g(&feuille);
    SolidBrush clair(Color(255, 243, 241, 238)), sombre(Color(255, 23, 25, 43)), blanc(Color(255, 255, 255, 255));
    g.FillRectangle(&blanc, 0, 0, l, h);
    g.FillRectangle(&clair, 12, 12, l - 24, 96);
    g.FillRectangle(&sombre, 12, 108, l - 24, 96);
    g.FillRectangle(&clair, 12, 204, l - 24, 96);
    for (int i = 0; i < n; i++) {
      Bitmap b64(64, 64, PixelFormat32bppARGB), b32(32, 32, PixelFormat32bppARGB);
      dessinerPointeur(b64, tous[i], false);
      dessinerPointeur(b32, tous[i], false);
      g.DrawImage(&b64, 24 + i * pas, 28, 64, 64);
      g.DrawImage(&b64, 24 + i * pas, 124, 64, 64);
      g.DrawImage(&b32, 40 + i * pas, 236, 32, 32);
    }
  }
  UINT nb = 0, octets = 0;
  GetImageEncodersSize(&nb, &octets);
  std::vector<BYTE> tampon(octets);
  auto* enc = reinterpret_cast<ImageCodecInfo*>(tampon.data());
  GetImageEncoders(nb, octets, enc);
  CLSID png{};
  for (UINT i = 0; i < nb; i++)
    if (!wcscmp(enc[i].MimeType, L"image/png")) png = enc[i].Clsid;
  wchar_t chemin[MAX_PATH];
  GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  if (wchar_t* s = wcsrchr(chemin, L'\\')) wcscpy_s(s + 1, MAX_PATH - (s + 1 - chemin), L"pointeurs.png");
  bool ok = feuille.Save(chemin, &png, nullptr) == Ok;
  printf("Planche : %s %s\n", utf8(chemin).c_str(), ok ? "écrite" : "ÉCHEC");

  // Démonstration réelle : chaque pointeur 0,4 s, puis la flèche de l'utilisateur revient.
  printf("Démonstration : votre pointeur va changer %d fois pendant 5 s, sans bouger…\n", n + 1);
  const unsigned long long flecheAvant = empreintePointeur(MAKEINTRESOURCEW(32512)), demarrageAvant = empreintePointeur(MAKEINTRESOURCEW(32650));
  for (int i = 0; i < n; i++) {
    montrerPointeur(tous[i], false, nullptr);
    Sleep(400);
  }
  montrerPointeur(tous[0], true, nullptr);
  bool remplaces = empreintePointeur(MAKEINTRESOURCEW(32512)) != flecheAvant && empreintePointeur(MAKEINTRESOURCEW(32650)) != demarrageAvant;
  Sleep(400);
  double avantRetablir = g_msPointeur;
  retablirPointeur();
  printf("Coût mesuré : %.2f ms par changement de pointeur, %.2f ms pour rétablir la flèche de l'utilisateur.\n",
         avantRetablir / (n + 1), g_msPointeur - avantRetablir);
  bool marqueurParti = GetFileAttributesW(g_marqueurPointeur.c_str()) == INVALID_FILE_ATTRIBUTES;
  bool memesImages = empreintePointeur(MAKEINTRESOURCEW(32512)) == flecheAvant && empreintePointeur(MAKEINTRESOURCEW(32650)) == demarrageAvant;
  printf("Pendant le geste, flèche et « démarrage en cours » remplacées : %s\n", remplaces ? "RÉUSSI" : "ÉCHEC");
  printf("Flèche et « démarrage en cours » de l'utilisateur rétablies à l'identique : %s\n",
         (!g_pointeurModifie && marqueurParti && memesImages) ? "RÉUSSI" : "ÉCHEC");
  return ok && marqueurParti && remplaces && memesImages ? 0 : 1;
}

Geste classer(double d0, double d, double dx, double dy);
Geste serrage(double d0, double d, Geste c, double t, double x, double y);
Geste rejouerCourbe(const std::vector<double>& ecarts);
Geste rejouerPincement(double d0, std::initializer_list<double> ecarts, double dyFin = 0.0);
Geste rejouerTrames(double d0, std::initializer_list<std::pair<double, double>> trames);

// Fenêtre « cible » d'un processus enfant, que le test de la fermeture forcée peut terminer sans
// toucher à rien d'autre. Elle se ferme seule au bout de 30 s si personne ne la termine.
int fenetreCible() {
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteCibleTest";
  RegisterClassW(&wc);
  CreateWindowExW(0, wc.lpszClassName, L"Doigté · cible du test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 260, 200, 500, 300,
                  nullptr, nullptr, wc.hInstance, nullptr);
  double t0 = maintenantMs();
  MSG m;
  while (maintenantMs() - t0 < 30000) {
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    Sleep(20);
  }
  return 0;
}

// --- Auto-test de l'échelle haut/bas et du plein écran, sur une fenêtre à lui ----
// --test-regles : les règles par défaut refont exactement les gestes du MVP, la priorité application >
// zone > partout est tenue, les erreurs de saisie sont expliquées, et la relecture à chaud marche.
ULONGLONG idDemarrage();  // plus bas, avec la pause
// --test-sans-echec : le mode sans échec automatique (rafale de fermetures, plantages) et la pause jusqu'au
// redémarrage, sans rien écrire dans le registre ni rien fermer.
int testerSansEchec() {
  int echecs = 0;
  auto verifier = [&](bool ok, const std::string& quoi) {
    printf("  %s %s\n", ok ? "ok  " : "ÉCHEC", quoi.c_str());
    if (!ok) echecs++;
  };
  g_sureteEcrit = false;
  std::string erreur;
  std::vector<Regle> defaut;
  lireRegles(REGLES_PAR_DEFAUT, defaut, erreur);
  g_regles = defaut;
  g_reglesChargees = true;
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteTestSurete";
  RegisterClassW(&wc);
  HWND w = CreateWindowExW(0, wc.lpszClassName, L"Doigté · test du mode sans échec", WS_OVERLAPPEDWINDOW, 200, 150, 600,
                           400, nullptr, nullptr, wc.hInstance, nullptr);  // jamais montrée
  Contexte c;
  c.zone = "barre de titre";
  c.exe = "notepad.exe";
  c.racine = w;
  c.pid = 1;  // un processus quelconque : forcer est permis dans le plan

  printf("Rafale de fermetures\n");
  desactiverSansEchec();
  noterFermetures(1, 0);
  noterFermetures(1, 1000);
  verifier(!g_sansEchec, "2 fenêtres fermées en 1 s → pas encore");
  noterFermetures(1, 6500);
  verifier(!g_sansEchec, "la 3e 6,5 s après la 1re → toujours pas (fenêtre glissante de 5 s)");
  noterFermetures(1, 7000);
  noterFermetures(1, 7400);
  verifier(g_sansEchec, "3 fermetures en moins de 5 s → mode sans échec");

  printf("Ce que le mode coupe\n");
  verifier(planifier(Geste::Pincer, c, 2).a == RIEN, "pincer (fermer) → refusé");
  verifier(planifier(Geste::PincerFort, c, 2).a == RIEN, "double pincement (forcer) → refusé");
  verifier(planifier(Geste::Bas, c, 2).a == REDUIRE, "glisser vers le bas (réduire) → toujours permis");
  verifier(planifier(Geste::Pincer, c, 2).quoi.find("mode sans échec") != std::string::npos, "le journal dit pourquoi");
  desactiverSansEchec();
  verifier(!g_sansEchec && planifier(Geste::Pincer, c, 2).a == FERMER, "réactivé → pincer ferme de nouveau");

  printf("Plantages\n");
  const ULONGLONG m = maintenantFt(), min = 60ULL * 10000000ULL;
  verifier(plantagesRecents({m - 11 * min, m - 5 * min, m - 1 * min}, m) == 2, "3 plantages dont 1 il y a 11 min → 2 récents");
  verifier(plantagesRecents({m - 9 * min, m - 5 * min, m - 1 * min}, m) >= 3, "3 plantages en 9 min → mode sans échec au lancement");

  printf("Pause jusqu'au redémarrage\n");
  ULONGLONG a = idDemarrage();
  Sleep(50);
  ULONGLONG b = idDemarrage();
  verifier((a > b ? a - b : b - a) <= 1, "l'instant du démarrage de Windows est stable (" + std::to_string(a) + ")");

  DestroyWindow(w);
  g_sansEchec = false;
  printf("Test du mode sans échec : %s\n", echecs ? "ÉCHEC" : "RÉUSSI");
  return echecs ? 1 : 0;
}

// --test-macro : le format des macros (regles.json) et le lecteur, joué pour de vrai sur une fenêtre d'essai
// (un champ de texte et un bouton « Envoyer ») : texte tapé, raccourci, clic par le nom du bouton, attente.
int g_clicsEssai = 0;
LRESULT CALLBACK procEssaiMacro(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_COMMAND && LOWORD(w) == 42 && HIWORD(w) == BN_CLICKED) g_clicsEssai++;
  return DefWindowProcW(h, m, w, l);
}
int testerMacro() {
  int echecs = 0;
  auto verifier = [&](bool ok, const std::string& quoi) {
    printf("  %s %s\n", ok ? "ok  " : "ÉCHEC", quoi.c_str());
    if (!ok) echecs++;
  };
  printf("Format\n");
  auto lire1 = [](const std::string& action, std::string& erreur) {
    std::vector<Regle> rs;
    std::string j = "{\"regles\":[{\"contexte\":{\"zone\":\"partout\"},\"geste\":{\"doigts\":3,\"mouvement\":\"glisser\","
                    "\"direction\":\"haut\"},\"action\":" + action + "}]}";
    return lireRegles(j, rs, erreur) ? rs : std::vector<Regle>{};
  };
  std::string e;
  auto rs = lire1("{\"type\":\"macro\",\"etapes\":[{\"faire\":\"touches\",\"valeur\":\"Ctrl+Entrée\"},{\"faire\":\"attendre\",\"ms\":500},"
                  "{\"faire\":\"afficher\",\"message\":\"Mail envoyé\"},{\"faire\":\"cliquer\",\"nom\":\"Envoyer\"}]}", e);
  verifier(rs.size() == 1 && rs[0].etapes.size() == 4 && rs[0].etapes[1].ms == 500 && rs[0].etapes[2].valeur == "Mail envoyé" &&
               rs[0].etapes[3].valeur == "Envoyer", "l'exemple du dossier est lu (4 étapes) " + e);
  lire1("{\"type\":\"macro\",\"etapes\":[]}", e);
  verifier(e.find("non vide") != std::string::npos, "macro sans étape refusée : " + e);
  lire1("{\"type\":\"macro\",\"etapes\":[{\"faire\":\"attendre\",\"ms\":20000}]}", e);
  verifier(e.find("entre 50 et 10000") != std::string::npos, "attente trop longue refusée : " + e);
  lire1("{\"type\":\"macro\",\"etapes\":[{\"faire\":\"touches\",\"valeur\":\"Ctrl+Truc\"}]}", e);
  verifier(e.find("inconnue") != std::string::npos, "touche inconnue refusée : " + e);
  lire1("{\"type\":\"macro\",\"etapes\":[{\"faire\":\"voler\"}]}", e);
  verifier(e.find("« faire » vaut") != std::string::npos, "étape inconnue refusée : " + e);

  printf("Lecteur, sur une fenêtre d'essai\n");
  WNDCLASSW wc{};
  wc.lpfnWndProc = procEssaiMacro;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteTestMacro";
  RegisterClassW(&wc);
  HWND w = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"Doigté · essai de macro", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 300, 200, 420, 160,
                           nullptr, nullptr, wc.hInstance, nullptr);
  HWND champ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 12, 12, 380, 26, w, nullptr, wc.hInstance, nullptr);
  CreateWindowExW(0, L"BUTTON", L"Envoyer", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 12, 50, 120, 30, w, HMENU(42), wc.hInstance, nullptr);
  auto pomper = [] { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } };
  ramenerAuPremierPlan(w);
  pomper();
  SetFocus(champ);
  pomper();
  if (GetForegroundWindow() != w) {
    printf("  (sauté) la fenêtre d'essai n'a pas obtenu le premier plan : rien n'est tapé ailleurs\n");
  } else {
    double t0 = maintenantMs();
    bool lancee = jouerMacro({{"texte", "Bonjour €", 0}, {"touches", "Maj+Début", 0}, {"texte", "Salut", 0}, {"attendre", "", 300},
                              {"cliquer", "Envoyer", 0}}, "essai");
    while (g_macroEnCours && maintenantMs() - t0 < 8000) { pomper(); Sleep(10); }
    pomper();
    wchar_t t[64]{};
    GetWindowTextW(champ, t, 64);
    verifier(lancee, "la macro démarre");
    verifier(utf8(t) == "Salut", "texte tapé, Maj+Début puis remplacé : « " + utf8(t) + " » (attendu « Salut »)");
    verifier(g_clicsEssai == 1, "bouton « Envoyer » cliqué par son nom (UI Automation) : " + std::to_string(g_clicsEssai) + " clic");
    verifier(maintenantMs() - t0 >= 300, "l'attente de 300 ms est respectée");
    verifier(!jouerMacro({{"attendre", "", 200}}, "a") || !jouerMacro({{"attendre", "", 200}}, "b"), "une seule macro à la fois");
    while (g_macroEnCours) { pomper(); Sleep(10); }
  }
  DestroyWindow(w);
  printf("Test des macros : %s\n", echecs ? "ÉCHEC" : "RÉUSSI");
  return echecs ? 1 : 0;
}

// --test-toucher : toucher et toucher long (dossier, grammaire des gestes) : reconnaissance au relâchement,
// format de regles.json et garde-fous, règle trouvée.
// --verifier-signature fichier fichier.sig cle-publique.pem : la vérification des mises à jour (maj.h), sur des
// fichiers produits par OpenSSL. Rend 0 si la signature est valable.
int verifierSignatureFichier(const char* fichier, const char* sig, const char* pem) {
  auto lireTout = [](const char* chemin, std::string& sortie) {
    FILE* f = nullptr;
    if (fopen_s(&f, chemin, "rb") || !f) return false;
    char b[4096];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) sortie.append(b, n);
    fclose(f);
    return true;
  };
  std::string brute, cle;
  if (!lireTout(sig, brute) || !lireTout(pem, cle)) return printf("Fichier illisible.\n"), 2;
  DWORD n = 0;
  CryptBinaryToStringA(reinterpret_cast<const BYTE*>(brute.data()), DWORD(brute.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &n);
  std::string b64(n, '\0');
  CryptBinaryToStringA(reinterpret_cast<const BYTE*>(brute.data()), DWORD(brute.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, b64.data(), &n);
  b64.resize(n);
  std::wstring chemin = maj::large(fichier);
  bool ok = maj::signatureValable(chemin, b64, cle.c_str());
  printf("Signature %s (SHA-256 %s).\n", ok ? "VALABLE" : "REFUSÉE", maj::sha256(chemin).c_str());
  return ok ? 0 : 1;
}

int testerToucher() {
  int echecs = 0;
  auto verifier = [&](bool ok, const std::string& quoi) {
    printf("  %s %s\n", ok ? "ok  " : "ÉCHEC", quoi.c_str());
    if (!ok) echecs++;
  };
  printf("Reconnaissance au relâchement\n");
  verifier(gesteAuRelachement(Geste::Aucun, 0, 0.005, 0.004, 120) == Geste::Toucher, "immobiles 120 ms → toucher");
  verifier(gesteAuRelachement(Geste::Aucun, 0, 0.01, 0.01, 900) == Geste::ToucherLong, "immobiles 900 ms → toucher long");
  verifier(gesteAuRelachement(Geste::Aucun, 0, 0.01, 0.01, 450) == Geste::Aucun, "immobiles 450 ms → rien (ni bref ni long)");
  verifier(gesteAuRelachement(Geste::Aucun, 0, 0.05, 0.01, 120) == Geste::Aucun, "bref mais 5 % de déplacement → rien");
  verifier(gesteAuRelachement(Geste::Aucun, 0, 0.01, 0.06, 900) == Geste::Aucun, "long mais l'écart a varié → rien");
  verifier(gesteAuRelachement(Geste::Aucun, 1, 0.01, 0.01, 120) == Geste::Aucun, "pincement commencé → pas un toucher");
  verifier(gesteAuRelachement(Geste::Haut, 0, 0.2, 0.01, 120) == Geste::Haut, "un glissement reste un glissement");

  printf("Diagonales\n");
  {
    std::vector<Regle> rs;
    std::string e;
    lireRegles(REGLES_PAR_DEFAUT, rs, e);
    g_regles = rs;
    g_reglesChargees = true;
    verifier(classer(0.3, 0.3, 0.2, -0.2) == Geste::Haut, "sans règle diagonale : un glissement à 45° reste « haut »");
    lireRegles("{\"regles\":[{\"contexte\":{\"zone\":\"partout\"},\"geste\":{\"doigts\":3,\"mouvement\":\"glisser\",\"direction\":\"haut-droite\"},"
               "\"action\":{\"type\":\"touches\",\"valeur\":\"Win+Tab\"}}]}", rs, e);
    for (auto& r : g_regles) rs.push_back(r);
    g_regles = rs;
    verifier(classer(0.3, 0.3, 0.2, -0.2) == Geste::HautDroite, "avec une règle diagonale : 45° → en haut à droite");
    verifier(classer(0.3, 0.3, 0.3, -0.06) == Geste::Droite, "presque horizontal (11°) → à droite, pas en diagonale");
    verifier(classer(0.3, 0.3, -0.2, 0.25) == Geste::BasGauche, "51° vers le bas à gauche → en bas à gauche");
    Contexte c;
    c.zone = "barre de titre";
    classer(0.3, 0.3, 0.2, -0.2);
    const Regle* r3 = trouverRegle(Geste::HautDroite, c, 3);
    verifier(r3 && r3->action == "touches", "3 doigts en haut à droite → la règle diagonale");
    const Regle* r2 = trouverRegle(Geste::HautDroite, c, 2);
    verifier(r2 && r2->action == "agrandir-ou-taille-d-avant", "2 doigts, pas de règle diagonale ici → la direction proche (haut)");
    verifier(std::string(nomGeste(Geste::BasGauche)) == "glisser en bas à gauche", "nommé « glisser en bas à gauche »");
    std::string err;
    std::vector<Regle> refus;
    verifier(lireRegles("{\"regles\":[{\"contexte\":{\"zone\":\"partout\"},\"geste\":{\"doigts\":3,\"mouvement\":\"glisser\",\"direction\":\"haut-droite\"},"
                        "\"action\":{\"type\":\"reduire\"}}]}", refus, err), "regles.json accepte la direction « haut-droite » " + err);
  }

  printf("Format et garde-fous\n");
  auto lire1 = [](int doigts, const char* mvt, const char* zone, std::string& erreur) {
    std::vector<Regle> rs;
    std::string j = std::string("{\"regles\":[{\"contexte\":{\"zone\":\"") + zone + "\"},\"geste\":{\"doigts\":" + std::to_string(doigts) +
                    ",\"mouvement\":\"" + mvt + "\"},\"action\":{\"type\":\"touches\",\"valeur\":\"Win+D\"}}]}";
    erreur.clear();
    return lireRegles(j, rs, erreur);
  };
  std::string e;
  verifier(lire1(3, "toucher", "partout", e), "toucher à 3 doigts partout : accepté " + e);
  verifier(lire1(4, "toucher-long", "partout", e), "toucher long à 4 doigts : accepté " + e);
  verifier(lire1(2, "toucher-long", "barre de titre", e), "toucher long à 2 doigts sur la barre de titre : accepté " + e);
  bool refuse = !lire1(2, "toucher", "barre de titre", e) && e.find("clic droit") != std::string::npos;
  verifier(refuse, "toucher à 2 doigts refusé : " + e);
  refuse = !lire1(2, "toucher-long", "partout", e) && e.find("défiler") != std::string::npos;
  verifier(refuse, "toucher long à 2 doigts partout refusé : " + e);

  printf("Règle trouvée\n");
  std::vector<Regle> rs;
  lireRegles("{\"regles\":[{\"contexte\":{\"zone\":\"partout\"},\"geste\":{\"doigts\":3,\"mouvement\":\"toucher\"},\"action\":{\"type\":\"touches\",\"valeur\":\"Win+D\"}},"
             "{\"contexte\":{\"zone\":\"partout\"},\"geste\":{\"doigts\":3,\"mouvement\":\"toucher-long\"},\"action\":{\"type\":\"lancer\",\"valeur\":\"notepad.exe\"}}]}", rs, e);
  g_regles = rs;
  g_reglesChargees = true;
  Contexte c;
  c.zone = "application";
  c.exe = "notepad.exe";
  verifier(planifier(Geste::Toucher, c, 3).a == TOUCHES, "toucher à 3 doigts → la règle « Win+D »");
  verifier(planifier(Geste::ToucherLong, c, 3).a == LANCER, "toucher long à 3 doigts → la règle « lancer »");
  verifier(planifier(Geste::Toucher, c, 4).a == RIEN, "toucher à 4 doigts → pas de règle");
  verifier(std::string(nomGeste(Geste::ToucherLong)) == "toucher long", "nommé « toucher long » dans le journal");
  printf("Test du toucher : %s\n", echecs ? "ÉCHEC" : "RÉUSSI");
  return echecs ? 1 : 0;
}

int testerRegles() {
  int echecs = 0;
  auto verifier = [&](bool ok, const std::string& quoi) {
    printf("  %s %s\n", ok ? "ok  " : "ÉCHEC", quoi.c_str());
    if (!ok) echecs++;
  };
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteTestRegles";
  RegisterClassW(&wc);
  HWND w = CreateWindowExW(0, wc.lpszClassName, L"Doigté · test des règles", WS_OVERLAPPEDWINDOW, 200, 150, 700, 500,
                           nullptr, nullptr, wc.hInstance, nullptr);  // jamais montrée : ni agrandie, ni sur un côté

  printf("Règles par défaut\n");
  std::vector<Regle> defaut;
  std::string erreur;
  bool lu = lireRegles(REGLES_PAR_DEFAUT, defaut, erreur);
  int actives = 0;
  for (auto& r : defaut) actives += r.actif;
  verifier(lu && defaut.size() == 12 && actives == 11, "lues : " + std::to_string(defaut.size()) + " règles, " +
                                                          std::to_string(actives) + " actives " + erreur);

  printf("Les gestes du MVP, comme avant le fichier de règles\n");
  auto ctx = [&](const char* zone, const char* exe) {
    Contexte c;
    c.zone = zone;
    c.exe = exe;
    c.racine = w;
    return c;
  };
  struct Cas { const char* zone; const char* exe; Geste g; size_t doigts; Action attendu; const char* nom; };
  const Cas cas[] = {
      {"barre de titre", "notepad.exe", Geste::Haut, 2, AGRANDIR, "titre, glisser haut → agrandir"},
      {"barre de titre (repli)", "notepad.exe", Geste::Haut, 2, AGRANDIR, "titre (repli), glisser haut → agrandir"},
      {"barre de titre", "notepad.exe", Geste::Bas, 2, REDUIRE, "titre, glisser bas → réduire"},
      {"barre de titre", "notepad.exe", Geste::Gauche, 2, GAUCHE, "titre, glisser gauche → moitié gauche"},
      {"barre de titre", "notepad.exe", Geste::Droite, 2, DROITE, "titre, glisser droite → moitié droite"},
      {"barre de titre", "chrome.exe", Geste::Ecarter, 2, F11, "titre, écarter dans Chrome → F11"},
      {"barre de titre", "notepad.exe", Geste::Ecarter, 2, RIEN, "titre, écarter hors liste F11 → rien"},
      {"barre de titre", "notepad.exe", Geste::Pincer, 2, FERMER, "titre, pincer → fermer"},
      {"barre de titre", "notepad.exe", Geste::PincerFort, 2, FORCER, "titre, 2e cran → forcer"},
      {"barre de titre", "notepad.exe", Geste::Haut, 3, RIEN, "titre, 3 doigts → rien"},
      {"barre de titre", "notepad.exe", Geste::Aucun, 2, RIEN, "titre, geste annulé → rien"},
      {"haut du plein écran", "chrome.exe", Geste::Pincer, 2, SORTIR_F11, "haut du plein écran, pincer → sortir"},
      {"haut du plein écran", "chrome.exe", Geste::PincerFort, 2, SORTIR_F11, "haut du plein écran, 2e cran → sortir"},
      {"haut du plein écran", "chrome.exe", Geste::Haut, 2, RIEN, "haut du plein écran, glisser → rien"},
      {"haut du plein écran", "vlc2.exe", Geste::Pincer, 2, RIEN, "haut du plein écran hors liste F11 → rien"},
      {"application", "notepad.exe", Geste::Haut, 2, RIEN, "dans l'application, glisser → rien (défilement libre)"},
      {"application", "chrome.exe", Geste::Pincer, 2, RIEN, "dans l'application, pincer → rien (zoom libre)"},
      {"barre des tâches", "explorer.exe", Geste::Haut, 2, RIEN, "barre des tâches sans bouton → rien"},
  };
  for (const Cas& k : cas) {
    Plan p = planifier(k.g, ctx(k.zone, k.exe), k.doigts);
    verifier(p.a == k.attendu, std::string(k.nom) + "  [" + p.quoi + "]");
  }
  {
    Contexte c = ctx("barre de titre", "explorer.exe");
    c.refusForcer = "processus protégé";
    verifier(planifier(Geste::PincerFort, c, 2).a == FERMER, "titre, 2e cran sur un processus protégé → fermer");
  }
  {
    // Fenêtre agrandie : glisser haut rend la taille d'avant (montrée sans être activée, le temps du test).
    ShowWindow(w, SW_SHOWMAXIMIZED);
    {  // pincer un onglet ne ferme que lui
      Contexte o = ctx("application", "msedge.exe");
      o.onglet = reinterpret_cast<IUIAutomationElement*>(1);  // jamais appelé : planifier ne regarde que sa présence
      verifier(planifier(Geste::Pincer, o, 2).a == FERMER_ONGLET, "onglet, pincer → fermer l'onglet seulement");
      verifier(planifier(Geste::PincerFort, o, 2).a == FERMER_ONGLET, "onglet, 2e cran → fermer l'onglet, jamais forcer");
      verifier(planifier(Geste::Bas, o, 2).a == RIEN, "onglet, glisser → rien (la barre d'onglets défile)");
      verifier(planifier(Geste::Pincer, o, 3).a == RIEN, "onglet, pincer à 3 doigts → rien");
      o.zone = "barre de titre";
      verifier(planifier(Geste::Pincer, o, 2).a == FERMER_ONGLET, "onglet dans une barre de titre, pincer → fermer l'onglet");
      verifier(planifier(Geste::Bas, o, 2).a == REDUIRE, "onglet dans une barre de titre, glisser bas → réduire");
      verifier(appliAOnglets("msedge.exe") && !appliAOnglets("winword.exe"), "onglets du ruban d'Office : pas concernés");
      std::vector<Regle> x;
      std::string e;
      Reglages rg;
      bool luOnglet = lireRegles(R"({"version":1,"reglages":{"fermer_onglet_seul":false},"regles":[]})", x, e, &rg);
      Reglages absent;
      luOnglet = luOnglet && lireRegles(R"({"version":1,"reglages":{},"regles":[]})", x, e, &absent);
      verifier(luOnglet && !rg.ongletSeul && absent.ongletSeul, "réglage fermer_onglet_seul : lu, et activé s'il est absent");
    }
    verifier(planifier(Geste::Haut, ctx("barre de titre", "notepad.exe"), 2).a == RESTAURER,
             "titre, glisser haut sur une fenêtre agrandie → taille d'avant");
    ShowWindow(w, SW_HIDE);
  }

  printf("Priorité : application > zone > partout\n");
  const char* perso = R"JSON({ "regles": [
    { "nom": "partout", "contexte": { "zone": "partout" }, "geste": { "doigts": 3, "mouvement": "glisser", "direction": "haut" }, "action": { "type": "touches", "valeur": "Win+Tab" } },
    { "nom": "zone", "contexte": { "zone": "Barre de titre" }, "geste": { "doigts": 3, "mouvement": "glisser", "direction": "haut" }, "action": { "type": "Réduire" } },
    { "nom": "appli", "contexte": { "zone": "barre de titre", "application": "Outlook" }, "geste": { "doigts": 3, "mouvement": "glisser", "direction": "haut" }, "action": { "type": "lancer", "valeur": "https://example.org" } },
    { "nom": "éteinte", "contexte": { "zone": "application", "application": "outlook.exe" }, "geste": { "doigts": 3, "mouvement": "glisser", "direction": "haut" }, "action": { "type": "rien" }, "actif": false },
    { "nom": "pincer seul", "contexte": { "zone": "barre de titre" }, "geste": { "mouvement": "pincer" }, "action": { "type": "fermer" } }
  ] })JSON";
  std::vector<Regle> rs;
  verifier(lireRegles(perso, rs, erreur) && rs.size() == 5, "règles personnelles lues " + erreur);
  if (rs.size() == 5) {
    verifier(rs[2].application == "outlook.exe" && rs[1].zone == "barre-de-titre" && rs[1].action == "reduire",
             "« Outlook » devient outlook.exe, accents et majuscules acceptés");
    std::vector<Regle> avant = g_regles;
    bool chargeesAvant = g_reglesChargees;
    g_regles = rs;
    g_reglesChargees = true;
    verifier(planifier(Geste::Haut, ctx("barre de titre", "outlook.exe"), 3).a == LANCER, "Outlook, barre de titre → règle de l'application");
    verifier(planifier(Geste::Haut, ctx("barre de titre", "notepad.exe"), 3).a == REDUIRE, "autre application, barre de titre → règle de zone");
    verifier(planifier(Geste::Haut, ctx("application", "outlook.exe"), 3).a == TOUCHES, "Outlook, dans l'application → partout (règle éteinte ignorée)");
    verifier(planifier(Geste::Haut, ctx("bureau", ""), 3).a == TOUCHES, "bureau → partout");
    verifier(planifier(Geste::PincerFort, ctx("barre de titre", "notepad.exe"), 2).a == FERMER,
             "2e cran sans règle à lui → se comporte comme pincer");
    verifier(planifier(Geste::Haut, ctx("barre de titre", "notepad.exe"), 2).a == RIEN, "geste absent du fichier → rien");
    g_regles = avant;
    g_reglesChargees = chargeesAvant;
  }

  printf("Erreurs de saisie expliquées\n");
  struct Faute { const char* texte; const char* attendu; const char* nom; };
  const Faute fautes[] = {
      {"{ \"regles\": [\n { \"nom\": \"a\" }\n { \"nom\": \"b\" } ] }", "ligne 3", "virgule manquante entre deux règles"},
      {"{ \"regles\": [ { \"nom\": \"a\", } ] }", "virgule en trop", "virgule en trop"},
      {"{ \"regles\": [ { 'nom': \"a\" } ] }", "guillemets droits", "apostrophes au lieu de guillemets"},
      {"{ \"regles\": [ { \"geste\": { \"mouvement\": \"pincer\" }, \"action\": { \"type\": \"lancer\", \"valeur\": \"C:\\Outils\\x.exe\" } } ] }",
       "doublez-la", "chemin Windows avec une seule barre oblique"},
      {"{ \"regles\": [ { \"contexte\": { \"zone\": \"plafond\" }, \"geste\": { \"mouvement\": \"pincer\" }, \"action\": { \"type\": \"fermer\" } } ] }",
       "zone « plafond » inconnue", "zone inconnue"},
      {"{ \"regles\": [ { \"geste\": { \"mouvement\": \"glisser\" }, \"action\": { \"type\": \"fermer\" } } ] }",
       "demande une direction", "glisser sans direction"},
      {"{ \"regles\": [ { \"geste\": { \"mouvement\": \"pincer\" }, \"action\": { \"type\": \"exploser\" } } ] }",
       "action « exploser » inconnue", "action inconnue"},
      {"{ \"regles\": [ { \"geste\": { \"mouvement\": \"pincer\" }, \"action\": { \"type\": \"touches\", \"valeur\": \"Ctrl+Alt+Suppr\" } } ] }",
       "réservé à Windows", "Ctrl+Alt+Suppr refusé"},
      {"{ \"regles\": [ { \"geste\": { \"mouvement\": \"pincer\" }, \"action\": { \"type\": \"touches\", \"valeur\": \"Ctrl+Truc\" } } ] }",
       "touche « truc » inconnue", "touche inconnue"},
      {"{ \"regles\": [ { \"geste\": { \"doigts\": 1, \"mouvement\": \"pincer\" }, \"action\": { \"type\": \"fermer\" } } ] }",
       "de 2 à 5", "un seul doigt refusé (c'est le pointeur)"},
      {"{ \"regles\": [ { \"contexte\": { \"zone\": \"application\" }, \"geste\": { \"mouvement\": \"glisser\", \"direction\": \"bas\" }, \"action\": { \"type\": \"reduire\" } } ] }",
       "défiler et zoomer", "deux doigts dans les applications refusé (défilement)"},
      {"{ \"regles\": [ { \"geste\": { \"mouvement\": \"pincer\" }, \"action\": { \"type\": \"fermer\" } } ] }",
       "défiler et zoomer", "deux doigts « partout » refusé (zoom)"},
      {"{ \"gestes\": [] }", "« regles »", "liste « regles » absente"},
  };
  for (const Faute& f : fautes) {
    std::vector<Regle> x;
    std::string e;
    bool ok = !lireRegles(f.texte, x, e) && e.find(f.attendu) != std::string::npos;
    verifier(ok, std::string(f.nom) + "  [" + e + "]");
  }

  printf("Réglages généraux (écran « Général »)\n");
  {
    Reglages rg;
    std::vector<Regle> x;
    std::string e;
    bool ok = lireRegles(REGLES_PAR_DEFAUT, x, e, &rg) && rg.affichage == "bulle" && rg.forcer && rg.pleinEcran.size() == 9;
    verifier(ok, "par défaut : bulle, 2e cran, 9 applications F11");
    ok = lireRegles(R"({ "regles": [] })", x, e, &rg) && rg.affichage == "bulle" && rg.pleinEcran.size() == 9;
    verifier(ok, "fichier sans « reglages » (fichiers déjà créés) : valeurs par défaut");
    ok = lireRegles(R"({ "reglages": { "pointeur": false, "forcer_fermeture": false, "plein_ecran": ["Notepad"] }, "regles": [] })",
                    x, e, &rg) &&
         rg.affichage == "aucun" && !rg.forcer && rg.pleinEcran.size() == 1 && rg.pleinEcran[0] == "notepad.exe";
    verifier(ok, "ancien « pointeur »: false → affichage « aucun » ; 2e cran éteint ; F11 pour « Notepad » seul");
    Reglages avant = g_reglages;
    g_reglages = rg;
    Contexte c;
    c.racine = w;
    c.exe = "notepad.exe";
    c.zone = "barre de titre";
    completerForcer(c);
    verifier(c.refusForcer == "désactivé dans les réglages" && planifier(Geste::PincerFort, c, 2).a == FERMER,
             "2e cran éteint → fermeture normale  [" + c.refusForcer + "]");
    c.zone = "barre de titre";
    verifier(planifier(Geste::Ecarter, c, 2).a == F11 && planifier(Geste::Ecarter, ctx("barre de titre", "chrome.exe"), 2).a == RIEN,
             "la liste F11 vient des réglages (Notepad oui, Chrome non)");
    g_reglages = avant;
    ok = !lireRegles(R"({ "reglages": { "plein_ecran": "chrome" }, "regles": [] })", x, e, &rg) && e.find("liste") != std::string::npos;
    verifier(ok, "« plein_ecran » qui n'est pas une liste refusé  [" + e + "]");
    ok = lireRegles(R"({ "reglages": { "affichage": "Pointeur" }, "regles": [] })", x, e, &rg) && rg.affichage == "pointeur";
    verifier(ok, "« affichage » : « Pointeur » accepté (l'icône remplace la flèche)");
    ok = !lireRegles(R"({ "reglages": { "affichage": "fumée" }, "regles": [] })", x, e, &rg) && e.find("bulle") != std::string::npos;
    verifier(ok, "« affichage » inconnu refusé  [" + e + "]");
  }

  printf("Raccourcis clavier\n");
  {
    Touches t;
    std::string e;
    bool ok = analyserTouches("Ctrl+Maj+T", t, e) && t.modificateurs.size() == 2 && t.touche == 'T';
    verifier(ok, "Ctrl+Maj+T → deux modificateurs et T");
    ok = analyserTouches("Win", t, e) && t.modificateurs.empty() && t.touche == VK_LWIN;
    verifier(ok, "Win seul → touche Windows");
    ok = analyserTouches("alt + F4", t, e) && t.touche == VK_F4 && t.modificateurs.size() == 1;
    verifier(ok, "alt + F4 (minuscules, espaces) → Alt et F4");
    ok = analyserTouches("Ctrl+Entrée", t, e) && t.touche == VK_RETURN;
    verifier(ok, "Ctrl+Entrée → touche Entrée");
    // Les actions Windows de l'assistant de macros (ACTIONS_WINDOWS, reglages.html) : toutes doivent se lire.
    const char* actionsWindows[] = {"Volume-haut", "Volume-bas", "Muet", "Lecture", "Suivant", "Précédent", "Arrêt", "Win+D", "Win+M",
                                    "Win+Tab", "Win+Z", "Ctrl+Win+D", "Ctrl+Win+Droite", "Ctrl+Win+Gauche", "Ctrl+Win+F4", "Win+Maj+S",
                                    "Win+Impr-écran", "Win+L", "Win", "Win+S", "Win+I", "Win+E", "Ctrl+Maj+Échap", "Win+N", "Win+A",
                                    "Win+V", "Win+Point", "Win+R", "Win+P", "Win+Plus", "Win+Moins", "Ctrl+T", "Ctrl+W", "Ctrl+Maj+T",
                                    "Ctrl+Tab", "Ctrl+Maj+Tab", "F5", "Ctrl+C", "Ctrl+V", "Ctrl+Z", "Ctrl+Y", "Ctrl+S", "Ctrl+F"};
    int lues = 0;
    for (const char* a : actionsWindows) {
      Touches x;
      std::string err;
      if (analyserTouches(a, x, err)) lues++;
      else printf("    %s : %s\n", a, err.c_str());
    }
    verifier(lues == int(std::size(actionsWindows)), "les 43 actions Windows de l'assistant de macros se lisent");
    // Les noms que l'enregistreur et la saisie d'un raccourci écrivent se relisent tous.
    bool relus = true;
    for (DWORD vk = 1; vk < 256; vk++) {
      std::string n = nomTouche(vk), err;
      Touches x;
      if (!n.empty() && !analyserTouches("Ctrl+" + n, x, err)) relus = false, printf("    %s : %s\n", n.c_str(), err.c_str());
    }
    verifier(relus, "chaque nom de touche écrit se relit");
  }

  printf("Fichier : création, relecture à chaud, erreur qui garde les règles d'avant\n");
  {
    wchar_t dossier[MAX_PATH];
    GetTempPathW(MAX_PATH, dossier);
    std::wstring chemin = std::wstring(dossier) + L"doigte_test_regles_" + std::to_wstring(GetCurrentProcessId()) + L".json";
    DeleteFileW(chemin.c_str());
    std::wstring cheminAvant = g_cheminRegles;
    std::vector<Regle> avant = g_regles;
    Reglages reglagesAvant = g_reglages;
    bool chargeesAvant = g_reglesChargees;
    g_cheminRegles = chemin;
    g_reglesChargees = false;
    bool cree = chargerRegles(true);
    verifier(cree && GetFileAttributesW(chemin.c_str()) != INVALID_FILE_ATTRIBUTES && g_regles.size() == 12,
             "fichier absent → créé avec les règles par défaut, puis lu");
    auto ecrireFichier = [&](const char* texte) {
      Sleep(20);  // une date de modification différente, sûrement
      FILE* f = nullptr;
      if (!_wfopen_s(&f, chemin.c_str(), L"wb") && f) fputs(texte, f), fclose(f);
    };
    ecrireFichier(perso);
    verifierRegles();
    verifier(g_regles.size() == 5 && planifier(Geste::Haut, ctx("bureau", ""), 3).a == TOUCHES,
             "fichier modifié → relu au geste suivant");
    ecrireFichier("{ \"regles\": [ { \"nom\": \"cassée\" ");
    verifierRegles();
    verifier(g_regles.size() == 5, "fichier cassé → les 5 règles d'avant restent actives");
    size_t taille = g_regles.size();
    verifierRegles();
    verifier(g_regles.size() == taille, "fichier inchangé → pas relu");
    DeleteFileW(chemin.c_str());
    g_cheminRegles = cheminAvant;
    g_reglages = reglagesAvant;
    g_regles = avant;
    g_reglesChargees = chargeesAvant;
  }

  DestroyWindow(w);
  printf(echecs ? "\n%d vérification(s) en échec.\n" : "\nToutes les vérifications passent.\n", echecs);
  return echecs ? 1 : 0;
}

// --test-ancrages : quarts d'écran, centrer, rétrécir, sur une vraie fenêtre d'essai (retour d'essai).
int testerAncrages() {
  g_opt.agir = true;
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteTestAncrages";
  RegisterClassW(&wc);
  HWND w = CreateWindowExW(0, wc.lpszClassName, L"Doigté · fenêtre de test", WS_OVERLAPPEDWINDOW, 180, 140, 720, 480,
                           nullptr, nullptr, wc.hInstance, nullptr);
  ShowWindow(w, SW_SHOWNORMAL);
  auto pomper = [] {
    MSG m;
    double t = maintenantMs();
    while (maintenantMs() - t < 250) {
      while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
      Sleep(10);
    }
  };
  auto visible = [&] { RECT r{}; DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r); return r; };
  auto proche = [](RECT a, RECT b) {
    return std::abs(a.left - b.left) <= 2 && std::abs(a.top - b.top) <= 2 && std::abs(a.right - b.right) <= 2 && std::abs(a.bottom - b.bottom) <= 2;
  };
  auto texte = [](RECT r) { char b[64]; snprintf(b, sizeof b, "(%ld,%ld)-(%ld,%ld)", r.left, r.top, r.right, r.bottom); return std::string(b); };
  int echecs = 0;
  auto verifier = [&](const std::string& etape, bool ok) {
    printf("  %s %s\n", ok ? "OK   " : "ÉCHEC", etape.c_str());
    echecs += !ok;
  };
  pomper();
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
  const char* noms[] = {"", "", "haut gauche", "haut droite", "bas gauche", "bas droite", "centrer", "rétrécir (60 %)"};
  for (int code = 2; code <= 7; code++) {
    RECT avant = visible(), attendu = rectAncrage(code, mi.rcWork, avant, 60);
    ancrer(w, code, 60);
    pomper();
    verifier(std::string(noms[code]) + " → " + texte(visible()) + ", attendu " + texte(attendu), proche(visible(), attendu) && coteMoitie(w) == code);
  }
  ShowWindow(w, SW_MAXIMIZE);
  pomper();
  ancrer(w, 5, 60);
  pomper();
  RECT quart = rectAncrage(5, mi.rcWork, visible(), 60);
  verifier("agrandie, puis bas droite → " + texte(visible()), !IsZoomed(w) && proche(visible(), quart));

  // Par les règles : toucher à 3 doigts centre, le refaire rend la taille d'avant ; toucher long rétrécit à 70 %.
  std::vector<Regle> rs;
  std::string e;
  lireRegles("{\"regles\":[{\"contexte\":{\"zone\":\"barre de titre\"},\"geste\":{\"doigts\":3,\"mouvement\":\"toucher\"},\"action\":{\"type\":\"centrer\"}},"
             "{\"contexte\":{\"zone\":\"barre de titre\"},\"geste\":{\"doigts\":3,\"mouvement\":\"toucher-long\"},\"action\":{\"type\":\"rétrécir\",\"valeur\":70}}]}", rs, e);
  verifier("règles lues " + e, e.empty() && rs.size() == 2);
  g_regles = rs;
  g_reglesChargees = true;
  g_avantMoitie.erase(w);
  SetWindowPos(w, nullptr, 180, 140, 720, 480, SWP_NOZORDER);
  pomper();
  RECT r0 = visible();
  Contexte c;
  c.racine = w;
  c.zone = "barre de titre";
  c.exe = "doigteproto.exe";
  std::string s = executer(Geste::Toucher, c, 3);
  pomper();
  verifier("toucher → " + s, coteMoitie(w) == 6 && proche(visible(), rectAncrage(6, mi.rcWork, r0, 60)));
  s = executer(Geste::Toucher, c, 3);
  pomper();
  verifier("toucher encore → " + s, proche(visible(), r0) && coteMoitie(w) == -1);
  s = executer(Geste::ToucherLong, c, 3);
  pomper();
  RECT lecture = visible();
  LONG largeur = (mi.rcWork.right - mi.rcWork.left) * 70 / 100;
  verifier("toucher long → " + s + " " + texte(lecture), std::abs((lecture.right - lecture.left) - largeur) <= 2 && coteMoitie(w) == 7);
  DestroyWindow(w);
  printf("Test des ancrages : %s\n", echecs ? "ÉCHEC" : "RÉUSSI");
  return echecs ? 1 : 0;
}

int testerEchelle() {
  g_opt.agir = true;
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteTestEchelle";
  RegisterClassW(&wc);
  HWND w = CreateWindowExW(0, wc.lpszClassName, L"Doigté · fenêtre de test", WS_OVERLAPPEDWINDOW, 200, 150, 700, 500,
                           nullptr, nullptr, wc.hInstance, nullptr);
  ShowWindow(w, SW_SHOWNORMAL);
  auto pomper = [] {
    MSG m;
    double t = maintenantMs();
    while (maintenantMs() - t < 200) {
      while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
      Sleep(10);
    }
  };
  auto rect = [&] { RECT r{}; GetWindowRect(w, &r); return r; };
  auto egal = [](RECT a, RECT b) { return EqualRect(&a, &b) != FALSE; };
  int echecs = 0;
  auto verifier = [&](const std::string& etape, bool ok) {
    printf("  %s %s\n", ok ? "OK   " : "ÉCHEC", etape.c_str());
    echecs += !ok;
  };
  pomper();
  Contexte c;
  c.racine = w;
  c.zone = "barre de titre";
  c.exe = "doigteproto.exe";
  RECT r0 = rect();

  // Révision : gauche et droite sont des allers-retours ; haut agrandit (même depuis un côté)
  // ou rend la taille d'avant une fenêtre agrandie ; bas réduit toujours.
  std::string s = executer(Geste::Gauche, c, 2);
  pomper();
  verifier("glisser à gauche → " + s, !egal(rect(), r0) && coteMoitie(w) == 0);
  s = executer(Geste::Gauche, c, 2);
  pomper();
  verifier("glisser à gauche, déjà à gauche → " + s, egal(rect(), r0) && coteMoitie(w) == -1);
  executer(Geste::Gauche, c, 2);
  pomper();
  s = executer(Geste::Droite, c, 2);
  pomper();
  verifier("à gauche, glisser à droite → " + s, coteMoitie(w) == 1);
  s = executer(Geste::Droite, c, 2);
  pomper();
  verifier("glisser à droite, déjà à droite → " + s + " (celle d'avant la gauche)", egal(rect(), r0));
  executer(Geste::Droite, c, 2);
  pomper();
  s = executer(Geste::Haut, c, 2);
  pomper();
  verifier("à droite, glisser vers le haut → " + s, IsZoomed(w) != FALSE);
  s = executer(Geste::Haut, c, 2);
  pomper();
  verifier("agrandie depuis la droite, glisser vers le haut → " + s + " : de nouveau à droite", coteMoitie(w) == 1);
  executer(Geste::Haut, c, 2);
  pomper();
  double tMoitie = maintenantMs();
  s = executer(Geste::Gauche, c, 2);
  double msMoitie = maintenantMs() - tMoitie;
  pomper();
  char ms[64];
  snprintf(ms, sizeof ms, " en %.1f ms côté Doigté", msMoitie);
  verifier("agrandie, glisser à gauche → " + s + ms + ", sans attendre l'application", coteMoitie(w) == 0 && msMoitie < 16);
  executer(Geste::Droite, c, 2);
  pomper();
  executer(Geste::Droite, c, 2);
  pomper();
  s = executer(Geste::Haut, c, 2);
  pomper();
  verifier("taille normale, glisser vers le haut → " + s, IsZoomed(w) != FALSE);
  s = executer(Geste::Haut, c, 2);
  pomper();
  verifier("agrandie, glisser vers le haut → " + s, !IsZoomed(w) && egal(rect(), r0));
  executer(Geste::Gauche, c, 2);
  pomper();
  s = executer(Geste::Bas, c, 2);
  pomper();
  verifier("sur un côté, glisser vers le bas → " + s + ", en un seul geste", IsIconic(w) != FALSE);
  ShowWindow(w, SW_RESTORE);
  pomper();
  verifier("rouverte, elle est toujours sur sa moitié gauche", coteMoitie(w) == 0);
  SetWindowPos(w, nullptr, 300, 220, 640, 420, SWP_NOZORDER);
  pomper();
  verifier("déplacée à la main : ce n'est plus une moitié", coteMoitie(w) == -1);
  executer(Geste::Haut, c, 2);
  pomper();
  s = executer(Geste::Bas, c, 2);
  pomper();
  verifier("agrandie, glisser vers le bas → " + s + ", en un seul geste", IsIconic(w) != FALSE);
  HWND f = fenetreDuBouton("Doigté - 1 fenêtre en cours d’exécution");
  verifier("bouton « Doigté - 1 fenêtre… » de la barre des tâches → fenêtre retrouvée", f == w);
  verifier("bouton « Proto - 1 fenêtre… » → fenêtre retrouvée par son programme (doigteproto.exe)",
           fenetreDuBouton("Proto - 1 fenêtre en cours d’exécution") == w);
  ramenerAuPremierPlan(w);
  pomper();
  verifier("glisser vers le haut sur le bouton → fenêtre rouverte", !IsIconic(w));

  ShowWindow(w, SW_RESTORE);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
  SetWindowLongPtrW(w, GWL_STYLE, WS_POPUP | WS_VISIBLE);
  SetWindowPos(w, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
               mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
  pomper();
  RECT mon{};
  verifier("fenêtre sans cadre couvrant l'écran → vue en plein écran", pleinEcran(w, &mon));
  SetWindowLongPtrW(w, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
  SetWindowPos(w, nullptr, 200, 150, 700, 500, SWP_FRAMECHANGED | SWP_NOZORDER);
  ShowWindow(w, SW_MAXIMIZE);
  pomper();
  verifier("fenêtre agrandie → pas prise pour du plein écran", !pleinEcran(w, &mon));
  DestroyWindow(w);

  // Double cran dans un seul pincement : seuils, garde-fous, puis vraie fermeture forcée d'un
  // processus de test lancé pour l'occasion.
  // Courbes réelles d'un pavé (trace_pincements.csv, un écart toutes les 20 ms).
  const std::vector<double> paliers = {  // serrer à 0,324, pause d'une seconde, serrer à 0,10
      0.590, 0.590, 0.590, 0.580, 0.558, 0.541, 0.522, 0.503, 0.480, 0.448, 0.415, 0.387, 0.360, 0.342,
      0.331, 0.327, 0.324, 0.324, 0.324, 0.324, 0.324, 0.324, 0.324, 0.324, 0.324, 0.324, 0.324, 0.324,
      0.324, 0.324, 0.324, 0.324, 0.324, 0.324, 0.324, 0.324, 0.319, 0.310, 0.297, 0.270, 0.238, 0.198,
      0.172, 0.149, 0.132, 0.120, 0.112, 0.109, 0.107, 0.105, 0.105, 0.104, 0.103, 0.102, 0.101, 0.101,
      0.100, 0.100, 0.100, 0.100, 0.099, 0.098, 0.097, 0.096, 0.095, 0.094, 0.093, 0.093, 0.093, 0.093};
  const std::vector<double> rouvert = {  // serrer, pause, serrer, puis rouvrir à 88 %
      0.501, 0.501, 0.499, 0.450, 0.420, 0.398, 0.384, 0.370, 0.357, 0.345, 0.336, 0.330, 0.327, 0.325,
      0.322, 0.319, 0.316, 0.314, 0.313, 0.313, 0.313, 0.313, 0.313, 0.313, 0.313, 0.313, 0.313, 0.313,
      0.311, 0.293, 0.258, 0.224, 0.199, 0.187, 0.177, 0.165, 0.153, 0.142, 0.134, 0.128, 0.123, 0.122,
      0.119, 0.117, 0.116, 0.114, 0.113, 0.112, 0.111, 0.111, 0.110, 0.109, 0.109, 0.109, 0.109, 0.109,
      0.109, 0.109, 0.108, 0.108, 0.108, 0.108, 0.109, 0.109, 0.110, 0.111, 0.112, 0.118, 0.150, 0.175,
      0.189, 0.195, 0.212, 0.248, 0.289, 0.323, 0.348, 0.364, 0.373, 0.379, 0.384, 0.386, 0.389, 0.394,
      0.401, 0.412, 0.423, 0.432, 0.437, 0.439, 0.440, 0.440, 0.440, 0.440};
  const std::vector<double> rapide = {0.440, 0.439, 0.426, 0.381, 0.343, 0.294, 0.249};  // pincement rapide
  auto jusquAuMin = [](const std::vector<double>& v) {
    return std::vector<double>(v.begin(), std::min_element(v.begin(), v.end()) + 1);
  };
  verifier("courbe réelle : serrer, pause d'une seconde, serrer encore → 2e cran",
           rejouerCourbe(paliers) == Geste::PincerFort);
  verifier("courbe réelle : serrer, pause, serrer → 2e cran au plus serré", rejouerCourbe(jusquAuMin(rouvert)) == Geste::PincerFort);
  verifier("courbe réelle : … puis rouvrir à 88 % de l'écart de départ → annulé", rejouerCourbe(rouvert) == Geste::Aucun);
  verifier("courbe réelle : pincement rapide d'un seul trait → 1er cran", rejouerCourbe(rapide) == Geste::Pincer);
  std::vector<double> tenu = {0.40, 0.30, 0.20, 0.13, 0.10};
  for (int i = 0; i < 30; i++) tenu.push_back(0.10 + 0.004 * (i % 3));  // tenir 0,6 s en tremblant de < 1 mm
  verifier("serrer d'un trait puis tenir en tremblant → 1er cran", rejouerCourbe(tenu) == Geste::Pincer);
  std::vector<double> annule = {0.665, 0.60, 0.50, 0.40, 0.30, 0.20, 0.14, 0.14, 0.30, 0.45, 0.56};
  for (int i = 0; i < 10; i++) annule.push_back(0.56);  // rouvert à 84 %, immobile 200 ms avant de lever
  verifier("rouvrir à 84 % puis rester immobile → toujours annulé", rejouerCourbe(annule) == Geste::Aucun);
  // Écarts en largeurs de pavé ; relance de 0,035 (≈ 4 mm).
  verifier("serrer jusqu'à 0,10, même doigts joints → 1er cran seulement",
           rejouerPincement(0.40, {0.30, 0.20, 0.13, 0.10}) == Geste::Pincer);
  verifier("serrer, desserrer de 0,08, resserrer de 0,07 → 2e cran",
           rejouerPincement(0.40, {0.25, 0.16, 0.24, 0.17}) == Geste::PincerFort);
  verifier("tremblement de 0,03 au fond du pincement → reste au 1er cran",
           rejouerPincement(0.40, {0.25, 0.16, 0.19, 0.16, 0.18, 0.15}) == Geste::Pincer);
  verifier("serrer, puis rouvrir jusqu'au départ → annulé",
           rejouerPincement(0.40, {0.25, 0.16, 0.30, 0.38}) == Geste::Aucun);
  verifier("au 2e cran, rouvrir jusqu'au départ → annulé",
           rejouerPincement(0.40, {0.25, 0.16, 0.24, 0.17, 0.39}) == Geste::Aucun);
  verifier("serrer, rouvrir au départ, resserrer → recommence au 1er cran",
           rejouerPincement(0.40, {0.25, 0.16, 0.38, 0.20}) == Geste::Pincer);
  // Constaté à l'essai : glissement vers le bas dont les doigts se rapprochent d'abord (écart × 0,6).
  verifier("glisser vers le bas, doigts qui se rapprochent au début → glisser vers le bas",
           rejouerTrames(0.26, {{0.22, 0.05}, {0.18, 0.12}, {0.16, 0.20}, {0.155, 0.26}}) == Geste::Bas);
  verifier("serrer, desserrer de 4 mm (0,04), resserrer de 4 mm → 2e cran",
           rejouerPincement(0.45, {0.30, 0.10, 0.14, 0.10}) == Geste::PincerFort);
  verifier("pincement rouvert puis doigts qui descendent → annulé, jamais « réduire »",
           rejouerPincement(0.40, {0.25, 0.16, 0.38, 0.38}, 0.20) == Geste::Aucun);
  wchar_t moi[MAX_PATH];
  GetModuleFileNameW(nullptr, moi, MAX_PATH);
  std::wstring ligne = L"\"" + std::wstring(moi) + L"\" --fenetre-cible";
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(nullptr, ligne.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    HWND cible = nullptr;
    for (int i = 0; i < 150 && !cible; i++) {
      Sleep(20);
      cible = FindWindowW(L"DoigteCibleTest", nullptr);
    }
    Contexte k;
    k.racine = cible;
    k.zone = "barre de titre";
    k.exe = cible ? nomExe(cible) : "";
    completerForcer(k);
    verifier("processus de test : fermeture forcée permise", cible && k.refusForcer.empty());
    Contexte e = k;
    e.exe = "explorer.exe";
    e.refusForcer.clear();
    completerForcer(e);
    verifier("Explorateur : le 2e cran ferme normalement, sans forcer",
             planifier(Geste::PincerFort, e, 2).a == FERMER);
    s = executer(Geste::PincerFort, k, 2);
    bool termine = WaitForSingleObject(pi.hProcess, 2000) == WAIT_OBJECT_0;
    verifier("pincer fort sur la cible → " + s, termine);
    if (!termine) TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  } else {
    verifier("lancement du processus de test", false);
  }
  printf("Test de l'échelle et du plein écran : %s\n", echecs ? "ÉCHEC" : "RÉUSSI");
  return echecs ? 1 : 0;
}

// --- Reconnaissance -----------------------------------------------------------
struct Contact { ULONG id; double x, y; };

struct Suivi {
  bool actif = false;
  size_t doigtsMax = 0;
  ULONG id1 = 0, id2 = 0;
  double d0 = 1, cx0 = 0, cy0 = 0, rapport = 1, dx = 0, dy = 0, tDebut = 0;
  double ecartDepart = 0;                // écart initial entre les deux doigts, pour régler les seuils
  double ecartMin = 1e9;                 // le plus petit écart atteint : pour régler le seuil du 2e cran
  int phaseSerrage = 0;                  // 0 rien ; 1 serré (1er cran) ; 2 desserré ; 3 resserré (2e cran)
  double tSecurite = 0;                  // dernière relance des délais de sécurité (bouclier, pointeur)
  std::vector<float> courbe;             // écart entre les doigts toutes les 20 ms, pour trace_pincements.csv
  double tCourbe = 0;
  double dMinSerrage = 0, dMaxSerrage = 0;
  std::deque<std::array<double, 4>> recents;  // (t, écart, x, y) des 200 dernières ms : détecte les pauses
  bool pincementAnnule = false;  // un pincement rouvert pendant ce geste : plus de glissement ensuite
  unsigned trames = 0;
  double msAnalyse = 0;
  Geste candidat = Geste::Aucun;
  Contexte ctx;
  LONG molVue0 = 0, molBloquee0 = 0;
  bool pointeurMontre = false;  // le pointeur Doigté a remplacé la flèche pendant ce geste
  bool capture = false;         // commencé sur l'encadré « Geste » des réglages : décrit, jamais exécuté
  double depMax = 0, varMax = 0;  // le plus grand déplacement et la plus grande variation d'écart : toucher ou non
} g_s;

// Le geste commence-t-il sur l'encadré « 2 Geste » de l'éditeur ? La fenêtre de réglages doit être celle
// qui est sous le pointeur (pas seulement au premier plan, et pas couverte), et le pointeur dans l'encadré.
bool dansZoneCapture() {
  if (g_capture && !IsWindow(g_capture)) g_capture = nullptr;
  if (!g_capture || IsIconic(g_capture) || !IsWindowVisible(g_capture) || IsRectEmpty(&g_captureZone)) return false;
  POINT pt;
  GetCursorPos(&pt);
  HWND h = WindowFromPoint(pt);
  if (!h || GetAncestor(h, GA_ROOT) != g_capture) return false;
  ScreenToClient(g_capture, &pt);
  return PtInRect(&g_captureZone, pt) != FALSE;
}

// Pendant le geste : le pointeur montre ce que fera le relâchement, ou « annulé » si plus rien ne se
// fera. Seulement là où Doigté agit (barre de titre, haut du plein écran, barre des tâches) : dans le
// contenu d'une application, un défilement ou un zoom ordinaire ne change jamais le pointeur.
void majPointeur() {
  if (g_s.capture) return;  // geste décrit à la fenêtre de réglages : aucune action, donc aucun pointeur
  if (g_s.candidat == Geste::Aucun && !g_s.pointeurMontre) return;  // rien de reconnu encore : la flèche
  if (g_reglages.affichage == "aucun") return;
  Plan plan = planifier(g_s.candidat, g_s.ctx, g_s.doigtsMax);
  Action a = plan.a;
  // Une règle personnelle peut agir partout : son pointeur s'affiche alors dans n'importe quelle zone.
  // « Annulé », lui, ne s'affiche que là où Doigté agit d'habitude, ou si un pointeur l'a précédé :
  // un simple défilement dans une application ne doit jamais changer la flèche.
  bool zoneActive = g_s.ctx.bouclierUtile() || g_s.ctx.zone == "barre des tâches";
  if (a == RIEN && !zoneActive && !g_s.pointeurMontre) return;
  if (g_reglages.affichage != "pointeur") {  // par défaut : la bulle près du pointeur
    montrerBulle(plan, false);
    g_s.pointeurMontre = true;
    return;
  }
  Visuel v = visuelDe(a);
  if (g_aVisuel && v.ic == g_visuelAffiche.ic && v.t == g_visuelAffiche.t) return;
  montrerPointeur(v, false, g_s.ctx.racine);
  g_s.pointeurMontre = true;
}

struct Stats {
  unsigned long long trames = 0;
  double msAnalyse = 0;
  std::map<std::string, int> gestes;
  unsigned nbGestes = 0;
  // Ventilation du temps passé (ms, horloge murale) : ce qui coûte quand on utilise le pavé.
  unsigned long long tramesUnDoigt = 0;
  double msUnDoigt = 0, msAutres = 0, msContexte = 0, msAction = 0;
} g_stats;
constexpr UINT_PTR MINUTEUR_CONSO = 8;  // relevé de consommation, toutes les minutes
void releverConso();

// Constaté à l'essai : pendant un glissement, les doigts se rapprochent naturellement
// (écart × 0,84). L'ancienne règle, qui exigeait un écart stable à ±15 %, annulait ces glissements.
// On compare désormais le déplacement à la variation d'écart : le plus grand des deux l'emporte.
Geste classer(double d0, double d, double dx, double dy) {
  double rapport = d / d0, variation = std::fabs(d - d0), deplacement = std::hypot(dx, dy);
  if (deplacement >= SEUIL_GLISSER && deplacement > DOMINANCE * variation) {
    double ax = std::fabs(dx), ay = std::fabs(dy);
    if (ax > 0 && ay > 0 && ay / ax >= 0.577 && ay / ax <= 1.732 && diagonalesUtilisees()) {  // entre 30° et 60°
      g_dernierGlissementX = dx, g_dernierGlissementY = dy;
      return dy < 0 ? (dx < 0 ? Geste::HautGauche : Geste::HautDroite) : (dx < 0 ? Geste::BasGauche : Geste::BasDroite);
    }
    if (std::fabs(dx) > std::fabs(dy)) return dx < 0 ? Geste::Gauche : Geste::Droite;
    return dy < 0 ? Geste::Haut : Geste::Bas;  // l'axe Y du pavé descend
  }
  if (variation >= VARIATION_MIN) {
    if (rapport >= SEUIL_ECARTER) return Geste::Ecarter;
    if (rapport <= SEUIL_PINCER) return Geste::Pincer;
  }
  return Geste::Aucun;
}

// Second serrage dans le même pincement (2e cran : fermeture forcée).
//
// Constaté sur les courbes de trace_pincements.csv : pour « resserrer une deuxième fois », on
// ne rouvre PAS les doigts. On serre, on marque une pause, puis on serre encore (exemple réel : 0,59
// → 0,324, immobile une seconde, puis → 0,10). Les versions précédentes attendaient une réouverture
// et ne voyaient donc jamais ce geste. On reconnaît désormais un « tournant » après le 1er serrage :
//   - une PAUSE : écart et position des doigts immobiles pendant 120 ms ;
//   - ou une RÉOUVERTURE d'au moins g_relanceForcer (l'ancien geste reste valable) ;
// puis un nouveau serrage d'au moins g_relanceForcer depuis ce tournant : 2e cran.
// Phases : 0 rien ; 1 serré ; 2 tournant vu ; 3 second serrage (2e cran).
// Rouvrir au-delà de 80 % de l'écart de départ annule et remet à zéro : un pincement repris ensuite
// recommence au 1er cran (essai n° 10 : un pincement rouvert à 88 % aurait sinon forcé la fermeture).
// Verrou : après le tournant, un glissement ou un écartement annule au lieu d'agir (essai n° 8) ;
// avant, un glissement reprend la main (essai n° 9 : les doigts se rapprochent au début d'un glissement).
constexpr double RAPPORT_ANNULE_FORCER = 0.80;
constexpr double PAUSE_MS = 120;          // durée d'immobilité qui marque un tournant
constexpr double PAUSE_ECART = 0.008;     // l'écart varie de moins de 1 mm pendant la pause
constexpr double PAUSE_CENTRE = 0.012;    // et les doigts ne se déplacent pas (pas un glissement)
constexpr double PREMIER_SERRAGE_MIN = 0.05;  // une pause ne compte qu'après avoir serré d'au moins 6 mm

bool immobile(double t, double d, double x, double y) {
  auto& h = g_s.recents;
  h.push_back({t, d, x, y});
  while (!h.empty() && t - h.front()[0] > 200) h.pop_front();
  bool couvert = false;
  double dm = 1e9, dM = -1e9, xm = 1e9, xM = -1e9, ym = 1e9, yM = -1e9;
  for (auto& e : h) {
    if (t - e[0] > PAUSE_MS) { couvert = true; continue; }
    dm = std::min(dm, e[1]), dM = std::max(dM, e[1]);
    xm = std::min(xm, e[2]), xM = std::max(xM, e[2]);
    ym = std::min(ym, e[3]), yM = std::max(yM, e[3]);
  }
  return couvert && dM - dm < PAUSE_ECART && xM - xm < PAUSE_CENTRE && yM - ym < PAUSE_CENTRE;
}

Geste serrage(double d0, double d, Geste c, double t, double x, double y) {
  bool calme = immobile(t, d, x, y);
  bool autreGeste = c != Geste::Pincer && c != Geste::Aucun;
  int avant = g_s.phaseSerrage;
  auto annoncer = [&](const char* quoi) {
    if (g_s.actif) ecrire("      [pincement] %s · écart %.3f\n", quoi, d);
  };
  if (g_s.phaseSerrage == 1 && autreGeste) {  // c'était un glissement qui commençait
    g_s.phaseSerrage = 0;
    annoncer("abandonné : c'est un autre geste");
    return c;
  }
  if (g_s.phaseSerrage >= 2 && autreGeste) return Geste::Aucun;  // après un tournant : annulé
  if (g_s.pincementAnnule && g_s.phaseSerrage == 0 && autreGeste) return Geste::Aucun;  // essai n° 8
  if (g_s.phaseSerrage >= 1 && d > RAPPORT_ANNULE_FORCER * d0) {  // rouvert presque jusqu'au départ
    g_s.phaseSerrage = 0;
    g_s.pincementAnnule = true;
    annoncer("rouvert : annulé");
    return Geste::Aucun;
  }
  switch (g_s.phaseSerrage) {
    case 0:
      // Une pause ne démarre un pincement que sous 80 % de l'écart de départ : rejeu de l'essai n° 11,
      // des doigts rouverts pour annuler puis immobiles à 84 % repartaient en « pincer ».
      if (c == Geste::Pincer || (calme && d <= d0 - PREMIER_SERRAGE_MIN && d <= RAPPORT_ANNULE_FORCER * d0)) {
        g_s.phaseSerrage = 1;
        g_s.dMinSerrage = d;
        if (calme) g_s.phaseSerrage = 2, g_s.dMaxSerrage = d;  // serré puis immobile : tournant immédiat
      }
      break;
    case 1:
      g_s.dMinSerrage = std::min(g_s.dMinSerrage, d);
      if (calme || d >= g_s.dMinSerrage + g_relanceForcer) g_s.phaseSerrage = 2, g_s.dMaxSerrage = d;
      break;
    case 2:
      g_s.dMaxSerrage = std::max(g_s.dMaxSerrage, d);  // rouvrir un peu relève le repère
      if (d <= g_s.dMaxSerrage - g_relanceForcer) g_s.phaseSerrage = 3;
      break;
    default:
      break;
  }
  if (g_s.phaseSerrage != avant) {
    static const char* etapes[] = {"", "1er serrage", "pause : serrer encore pour forcer, rouvrir pour annuler",
                                   "second serrage : 2e cran"};
    annoncer(etapes[g_s.phaseSerrage]);
  }
  if (g_s.phaseSerrage == 3) return Geste::PincerFort;
  if (g_s.phaseSerrage >= 1) return Geste::Pincer;  // pincement en cours, même peu profond : 1er cran
  return c;
}

// Pour les auto-tests : rejoue des trames espacées de 20 ms (écart, déplacement vertical cumulé),
// doigts immobiles horizontalement ; rend le dernier geste.
Geste rejouerTrames(double d0, std::initializer_list<std::pair<double, double>> trames) {
  g_s.phaseSerrage = 0;
  g_s.recents.clear();
  g_s.pincementAnnule = false;
  Geste c = Geste::Aucun;
  double t = 0;
  for (auto [d, dy] : trames) c = serrage(d0, d, classer(d0, d, 0, dy), t += 20, 0, dy);
  g_s.phaseSerrage = 0;
  g_s.recents.clear();
  g_s.pincementAnnule = false;
  return c;
}

// Variante : une suite d'écarts, doigts immobiles ; dyFin déplace les doigts à la dernière trame.
Geste rejouerPincement(double d0, std::initializer_list<double> ecarts, double dyFin) {
  g_s.phaseSerrage = 0;
  g_s.recents.clear();
  g_s.pincementAnnule = false;
  Geste c = Geste::Aucun;
  size_t i = 0;
  double t = 0;
  for (double d : ecarts) {
    double dy = (++i == ecarts.size()) ? dyFin : 0.0;
    c = serrage(d0, d, classer(d0, d, 0, dy), t += 20, 0, dy);
  }
  g_s.phaseSerrage = 0;
  g_s.recents.clear();
  g_s.pincementAnnule = false;
  return c;
}

// --rejouer-trace : passe chaque pincement d'un trace_pincements.csv dans la règle ACTUELLE et dit
// quel cran elle aurait donné, à quel moment, et ce qu'aurait fait le relâchement.
int rejouerTrace(const char* chemin) {
  FILE* f = nullptr;
  if (fopen_s(&f, chemin, "rb") || !f) {
    printf("Impossible d'ouvrir %s\n", chemin);
    return 1;
  }
  std::string ligne;
  int n = 0;
  for (int ch = 0; ch != EOF;) {
    ligne.clear();
    while ((ch = fgetc(f)) != EOF && ch != '\n') ligne += char(ch);
    if (ligne.empty() || ligne.find("horodatage") != std::string::npos) continue;
    std::vector<std::string> champs;
    size_t p = 0, q;
    while ((q = ligne.find(';', p)) != std::string::npos) champs.push_back(ligne.substr(p, q - p)), p = q + 1;
    champs.push_back(ligne.substr(p));
    if (champs.size() < 6) continue;
    std::vector<double> ecarts;
    for (size_t a = 0, b; a < champs[5].size(); a = b + 1) {
      b = champs[5].find(',', a);
      if (b == std::string::npos) b = champs[5].size();
      ecarts.push_back(atof(champs[5].substr(a, b - a).c_str()));
    }
    if (ecarts.size() < 2) continue;
    g_s.phaseSerrage = 0;
    g_s.recents.clear();
    g_s.pincementAnnule = false;
    double d0 = ecarts.front(), t = 0;
    int premier2 = -1;
    Geste c = Geste::Aucun, auMin = Geste::Aucun;
    size_t iMin = size_t(std::min_element(ecarts.begin(), ecarts.end()) - ecarts.begin());
    for (size_t i = 0; i < ecarts.size(); i++) {
      c = serrage(d0, ecarts[i], classer(d0, std::max(ECART_MIN, ecarts[i]), 0, 0), t += 20, 0, 0);
      if (c == Geste::PincerFort && premier2 < 0) premier2 = int(i);
      if (i == iMin) auMin = c;
    }
    printf("%s (alors : %s)\n  règle actuelle : %s", champs[0].c_str(), champs[1].c_str(),
           premier2 >= 0 ? "2e cran" : "jamais de 2e cran");
    if (premier2 >= 0) printf(" à %.2f s (écart %.3f)", premier2 * 0.02, ecarts[premier2]);
    printf(" · au plus serré : %s · au relâchement : %s\n", nomGeste(auMin), nomGeste(c));
    n++;
  }
  fclose(f);
  g_s.phaseSerrage = 0;
  g_s.recents.clear();
  printf("%d pincements rejoués.\n", n);
  return 0;
}

// Variante : une courbe réelle de trace_pincements.csv (un écart toutes les 20 ms).
Geste rejouerCourbe(const std::vector<double>& ecarts) {
  g_s.phaseSerrage = 0;
  g_s.recents.clear();
  g_s.pincementAnnule = false;
  Geste c = Geste::Aucun;
  double t = 0, d0 = ecarts.empty() ? 1 : ecarts.front();
  for (double d : ecarts) c = serrage(d0, d, classer(d0, std::max(ECART_MIN, d), 0, 0), t += 20, 0, 0);
  g_s.phaseSerrage = 0;
  g_s.recents.clear();
  g_s.pincementAnnule = false;
  return c;
}

void terminer(const char* raison) {
  KillTimer(g_hwnd, MINUTEUR_RELACHE);
  if (!g_s.actif) return;
  double tRelache = maintenantMs();
  // Doigts posés puis levés sans bouger : un toucher (bref) ou un toucher long (déjà vu pendant le geste).
  g_s.candidat = gesteAuRelachement(g_s.candidat, g_s.phaseSerrage, g_s.depMax, g_s.varMax, tRelache - g_s.tDebut);
  Plan planPrevu = planifier(g_s.candidat, g_s.ctx, g_s.doigtsMax);  // avant d'agir : l'action change l'état
  Action prevue = planPrevu.a;
  std::string action;
  if (g_capture && !IsWindow(g_capture)) g_capture = nullptr;  // fenêtre de réglages fermée entre-temps
  if (g_s.capture && g_capture) {
    // La fenêtre de réglages attend un geste (« faites le geste sur le pavé ») : Doigté le lui décrit
    // au lieu de l'exécuter, pour qu'un essai sur sa propre barre de titre ne la réduise pas.
    static const char* mvt[] = {"", "ecarter", "pincer", "pincer-2e-cran", "glisser", "glisser", "glisser", "glisser", "toucher", "toucher-long",
                                "glisser", "glisser", "glisser", "glisser"};
    static const char* dir[] = {"", "", "", "", "haut", "bas", "gauche", "droite", "", "", "haut-gauche", "haut-droite", "bas-gauche", "bas-droite"};
    int i = int(g_s.candidat);
    char j[512];
    snprintf(j, sizeof j, "{\"doigts\":%zu,\"mouvement\":\"%s\",\"direction\":\"%s\",\"zone\":\"%s\",\"application\":\"%s\"}",
             g_s.doigtsMax, mvt[i], dir[i], zoneDeRegle(g_s.ctx.zone).c_str(), g_s.ctx.exe.c_str());
    envoyerAuxReglages(g_capture, REG_GESTE, j);
    action = "décrit à la fenêtre de réglages, sans être exécuté";
    prevue = RIEN;
  } else {
    Chrono ch{g_stats.msAction, g_msImbrique};
    action = executer(g_s.candidat, g_s.ctx, g_s.doigtsMax);
  }
  bool bloqueAdmin = g_s.ctx.zone == "fenêtre administrateur" ||
                     (g_s.ctx.cibleAdmin && planPrevu.quoi.find("administrateur") != std::string::npos);
  if (bloqueAdmin && g_s.candidat != Geste::Aucun && !g_s.capture) {
    montrerAvis("alerte", "Fenêtre admin : gestes inactifs");  // plutôt qu'un échec silencieux
  } else if (g_s.pointeurMontre && g_reglages.affichage != "pointeur") {
    // La bulle confirme l'action (ou « Annulé »), reste un instant, puis s'efface en fondu.
    montrerBulle(prevue != RIEN ? planPrevu : Plan{}, true);
  } else if (g_s.pointeurMontre) {
    if (prevue != RIEN) {  // une pulsation, puis l'icône, puis la flèche
      montrerPointeur(visuelDe(prevue), true, g_s.ctx.racine);
      SetTimer(g_hwnd, MINUTEUR_POINTEUR_PULSE, POINTEUR_PULSE_MS, nullptr);
      SetTimer(g_hwnd, MINUTEUR_POINTEUR_FIN, POINTEUR_FIN_MS, nullptr);
    } else {  // « annulé » reste un instant, pour qu'on comprenne que rien ne s'est passé
      montrerPointeur(visuelDe(RIEN), false, g_s.ctx.racine);
      SetTimer(g_hwnd, MINUTEUR_POINTEUR_FIN, POINTEUR_ANNULE_MS, nullptr);
    }
  }
  double msAction = maintenantMs() - tRelache;
  LONG vue = g_molVue - g_s.molVue0, bloquee = g_molBloquee - g_s.molBloquee0;
  double duree = tRelache - g_s.tDebut;

  // Barre de titre, ou geste capté par la fenêtre de réglages (bouclier posé aussi) : le bouclier se retire
  // après l'inertie. Essai de l'accueil : en capture, il restait jusqu'au délai de sécurité de 5 s.
  bool titre = g_s.ctx.bouclierUtile() || g_s.capture;
  ecrire("■ %s · %zu doigts · %s · %s\n    action : %s\n    %s · geste %.0f ms · action en %.2f ms (%s)\n",
         nomGeste(g_s.candidat), g_s.doigtsMax, g_s.ctx.zone.c_str(), g_s.ctx.exe.c_str(), action.c_str(),
         titre ? ("molette vue " + std::to_string(vue) + ", bloquée " + std::to_string(bloquee)).c_str()
               : "bouclier non posé (hors barre de titre)",
         duree, msAction, raison);
  if (g_s.phaseSerrage > 0) {
    static const char* phases[] = {"", "serré une fois", "serré puis pause (ou desserré), sans second serrage", "second serrage (2e cran)"};
    double em = g_s.ecartMin < 1e8 ? g_s.ecartMin : g_s.ecartDepart;
    ecrire("    pincement : %s · écart minimal %.3f (≈ %.0f mm)\n", phases[g_s.phaseSerrage], em, em * g_largeurMm);
  }

  // Pas de titre de fenêtre dans le journal (bilan, réserve 5) : il peut contenir des données
  // personnelles, comme l'adresse e-mail qu'Outlook affiche. Le nom du programme suffit.
  char l[2048];
  snprintf(l, sizeof l, "%s;%zu;%s;%s;%s;%lld;%.3f;%.3f;%.2f;%.3f;%ld;%ld;%.0f;%u;%.1f;%.2f;%s\n", horodatage().c_str(),
           g_s.doigtsMax, nomGeste(g_s.candidat), cellule(g_s.ctx.zone).c_str(), cellule(g_s.ctx.exe).c_str(),
           (long long)g_s.ctx.hit, g_s.ecartDepart, g_s.ecartMin < 1e8 ? g_s.ecartMin : g_s.ecartDepart, g_s.rapport,
           std::hypot(g_s.dx, g_s.dy), vue, bloquee, duree, g_s.trames,
           g_s.trames ? g_s.msAnalyse * 1000.0 / g_s.trames : 0.0, msAction, cellule(action).c_str());
  deposer(JOURNAL, l);
  if (g_s.ecartMin < 0.85 * g_s.ecartDepart && !g_s.courbe.empty()) {  // un pincement : sa courbe
    std::string c;
    char v[16];
    for (float e : g_s.courbe) snprintf(v, sizeof v, c.empty() ? "%.3f" : ",%.3f", e), c += v;
    deposer(TRACE, horodatage() + ";" + nomGeste(g_s.candidat) + ";" + cellule(action) + ";" +
                       std::to_string(g_s.ecartDepart) + ";" + std::to_string(g_relanceForcer) + ";" + c + "\n");
  }
  g_stats.gestes[std::string(nomGeste(g_s.candidat)) + " · " + g_s.ctx.zone]++;
  g_stats.nbGestes++;

  g_s.ctx.liberer();
  g_s = Suivi{};
  if (titre) {
    // L'inertie du défilement continue un instant : le bouclier reste 400 ms, puis se retire.
    g_bloqueeAvantQueue = g_molBloquee;
    SetTimer(g_hwnd, MINUTEUR_QUEUE, QUEUE_BOUCLIER_MS, nullptr);
  }
}

// Retour d'essai : en déplaçant une fenêtre au pavé (un doigt tient le clic, un autre glisse),
// Doigté voyait deux doigts sur une barre de titre et prenait un geste. Un bouton de souris enfoncé, ou une fenêtre en
// cours de déplacement ou de redimensionnement : ce n'est pas un geste. Rien n'est pris jusqu'à ce que tous les doigts
// se lèvent, même si le déplacement commence au milieu d'un geste.
void annulerGesteEnCours();  // plus bas
bool g_deplacementFenetre = false, g_ignorerJusquALever = false;
HWND g_fenetreDeplacee = nullptr;
bool boutonEnfonce() {
  return ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) | GetAsyncKeyState(VK_MBUTTON)) & 0x8000) != 0;
}
void ignorerGeste(const char* raison) {
  if (!g_ignorerJusquALever) ecrire("%s · geste ignoré : %s.\n", horodatage().c_str(), raison);
  g_ignorerJusquALever = true;
  annulerGesteEnCours();
  if (g_hwnd) SetTimer(g_hwnd, MINUTEUR_RELACHE, DELAI_RELACHE_MS, nullptr);
}
void CALLBACK surDeplacementFenetre(HWINEVENTHOOK, DWORD evenement, HWND f, LONG, LONG, DWORD, DWORD) {
  g_deplacementFenetre = evenement == EVENT_SYSTEM_MOVESIZESTART;
  g_fenetreDeplacee = g_deplacementFenetre ? f : nullptr;
  if (g_deplacementFenetre && g_s.actif) ignorerGeste("une fenêtre est déplacée ou redimensionnée");
}

// La fin d'un déplacement peut ne jamais être annoncée (fenêtre détruite ou programme arrêté en plein déplacement) : on
// demande alors à Windows si la fenêtre est encore déplacée. Un déplacement à la souris reste couvert par boutonEnfonce.
void verifierDeplacement() {
  if (!g_deplacementFenetre || !g_fenetreDeplacee) return;
  DWORD fil = GetWindowThreadProcessId(g_fenetreDeplacee, nullptr);
  GUITHREADINFO i{sizeof i};
  if (fil && (!GetGUIThreadInfo(fil, &i) || (i.flags & GUI_INMOVESIZE))) return;
  g_deplacementFenetre = false;
  g_fenetreDeplacee = nullptr;
  ecrire("%s · déplacement de fenêtre terminé sans que Windows l'annonce : les gestes reprennent.\n", horodatage().c_str());
}
// Tous les doigts sont levés, ou le pavé n'envoie plus rien : Doigté écoute de nouveau.
void finIgnorer() {
  g_ignorerJusquALever = false;
  if (g_hwnd) KillTimer(g_hwnd, MINUTEUR_RELACHE);
}

void surTrame(std::vector<Contact>& actifs) {
  if (g_pause) return;  // en pause, Doigté ne réagit à rien
  if (g_ignorerJusquALever) {  // déplacement ou clic tenu : on attend que tous les doigts se lèvent
    if (actifs.empty()) finIgnorer();
    else if (g_hwnd) SetTimer(g_hwnd, MINUTEUR_RELACHE, DELAI_RELACHE_MS, nullptr);  // le pavé se tait : doigts levés
    return;
  }
  if (actifs.size() >= 2) verifierDeplacement();
  if (actifs.size() >= 2 && (g_deplacementFenetre || boutonEnfonce())) {
    ignorerGeste(g_deplacementFenetre ? "une fenêtre est déplacée ou redimensionnée"
                                      : "un bouton est enfoncé (déplacement, sélection ou clic droit au pavé)");
    return;
  }
  std::sort(actifs.begin(), actifs.end(), [](const Contact& a, const Contact& b) { return a.id < b.id; });
  if (g_opt.brut) {
    std::string t = "  trame :";
    char b[64];
    for (auto& c : actifs) {
      snprintf(b, sizeof b, " #%lu(%.3f ; %.3f)", c.id, c.x, c.y);
      t += b;
    }
    deposer(false, t + (actifs.empty() ? " doigts levés\n" : "\n"));
  }

  if (!g_s.actif) {
    if (actifs.size() < 2) return;  // un doigt : déplacement normal du curseur, on ne fait rien
    g_s.actif = true;
    g_s.tDebut = maintenantMs();
    g_s.doigtsMax = actifs.size();
    g_s.id1 = actifs[0].id;
    g_s.id2 = actifs[1].id;
    g_s.d0 = std::max(ECART_MIN, std::hypot(actifs[1].x - actifs[0].x, actifs[1].y - actifs[0].y));
    g_s.ecartDepart = g_s.d0;
    g_s.cx0 = (actifs[0].x + actifs[1].x) / 2;
    g_s.cy0 = (actifs[0].y + actifs[1].y) / 2;
    {
      Chrono ch{g_stats.msContexte, g_msImbrique};
      verifierRegles();  // regles.json modifié depuis le dernier geste : relu maintenant
      g_s.ctx = resoudreContexte();  // une seule fois par geste
      g_s.capture = dansZoneCapture();
    }
    KillTimer(g_hwnd, MINUTEUR_QUEUE);
    retablirPointeur();  // un nouveau geste repart de la flèche, même si le précédent n'avait pas fini de s'effacer
    // Le hook n'est posé que là où il doit bloquer : ailleurs, le défilement de Windows reste intact.
    if (g_s.ctx.bouclierUtile() || g_s.capture) bouclier(true);
    else bouclier(false);
    g_s.molVue0 = g_molVue;
    g_s.molBloquee0 = g_molBloquee;
    std::string cible;
    if (g_s.ctx.zone == "barre des tâches")
      cible = g_s.ctx.fenetresBouton.empty()
                  ? std::string(" → aucune fenêtre visée")
                  : " → " + std::to_string(g_s.ctx.fenetresBouton.size()) + " fenêtre(s) de " + g_s.ctx.exe +
                        " (par " + g_s.ctx.trouveePar + ")";
    ecrire("● %zu doigts posés · zone : %s · %s%s%s%s%s\n", actifs.size(), g_s.ctx.zone.c_str(), g_s.ctx.exe.c_str(),
           g_s.ctx.element.empty() ? "" : " · ", g_s.ctx.element.c_str(), cible.c_str(),
           g_s.capture ? " · encadré « Geste » des réglages : décrit, pas exécuté" : g_s.ctx.onglet ? " · sur un onglet" : "");
    SetTimer(g_hwnd, MINUTEUR_RELACHE, DELAI_RELACHE_MS, nullptr);
    return;
  }

  SetTimer(g_hwnd, MINUTEUR_RELACHE, DELAI_RELACHE_MS, nullptr);
  // Les sécurités de 5 s comptent depuis la dernière activité, pas depuis le début du geste : à l'essai,
  // un pincement de 5,5 s perdait son bouclier et son pointeur en plein geste.
  // Tant que le pavé envoie des trames, on les relance (au plus une fois par seconde pour le hook).
  if (double t = maintenantMs(); t - g_s.tSecurite >= 1000) {
    g_s.tSecurite = t;
    if (g_bouclierPose) bouclier(true);  // MSG_POSER relance le délai de sécurité du fil du hook
    if (g_pointeurModifie) SetTimer(g_hwnd, MINUTEUR_POINTEUR_SECU, POINTEUR_SECU_MS, nullptr);
  }
  if (actifs.empty()) {
    terminer("relâchement");
    return;
  }
  g_s.doigtsMax = std::max(g_s.doigtsMax, actifs.size());
  if (actifs.size() < 2) return;  // un doigt levé avant l'autre : on garde le dernier état

  const Contact *a = nullptr, *b = nullptr;
  for (auto& c : actifs) {
    if (c.id == g_s.id1) a = &c;
    if (c.id == g_s.id2) b = &c;
  }
  bool rebase = !a || !b;
  if (rebase) a = &actifs[0], b = &actifs[1];
  double d = std::max(ECART_MIN, std::hypot(b->x - a->x, b->y - a->y));
  double cx = (a->x + b->x) / 2, cy = (a->y + b->y) / 2;
  if (rebase) {  // un doigt a changé : on raccroche sans saut
    g_s.id1 = a->id;
    g_s.id2 = b->id;
    g_s.d0 = d / g_s.rapport;
    g_s.cx0 = cx - g_s.dx;
    g_s.cy0 = cy - g_s.dy;
  }
  g_s.rapport = d / g_s.d0;
  g_s.dx = cx - g_s.cx0;
  g_s.dy = cy - g_s.cy0;
  g_s.ecartMin = std::min(g_s.ecartMin, std::hypot(b->x - a->x, b->y - a->y));
  if (double t = maintenantMs(); t - g_s.tCourbe >= 20 && g_s.courbe.size() < 1500) {
    g_s.tCourbe = t;
    g_s.courbe.push_back(float(std::hypot(b->x - a->x, b->y - a->y)));
  }

  g_s.depMax = std::max(g_s.depMax, std::hypot(g_s.dx, g_s.dy));
  if (!rebase) g_s.varMax = std::max(g_s.varMax, std::fabs(d - g_s.d0));
  // Le second serrage transforme le pincement en 2e cran (fermeture forcée).
  Geste c = classer(g_s.d0, d, g_s.dx, g_s.dy);
  c = serrage(g_s.d0, d, c, maintenantMs(), cx, cy);
  // Immobiles depuis 700 ms : le toucher long se montre déjà (bulle), il se valide au relâchement.
  if (c == Geste::Aucun && g_s.phaseSerrage == 0 && g_s.depMax < TOUCHER_IMMOBILE && g_s.varMax < TOUCHER_IMMOBILE &&
      maintenantMs() - g_s.tDebut >= TOUCHER_LONG_MS)
    c = Geste::ToucherLong;
  if (c != g_s.candidat) {
    g_s.candidat = c;
    if (c == Geste::Aucun) ecrire("    … retour au neutre : relâcher maintenant annule\n");
    else ecrire("    … %s (relâcher pour valider) · écart %.3f\n", nomGeste(c), d);
  }
  // Un pincement commence sur un onglet : le bouclier arrête le zoom que Windows en ferait. Glisser reste un défilement.
  if (g_s.ctx.onglet && !g_s.ctx.ongletVise && (c == Geste::Pincer || c == Geste::PincerFort) &&
      planifier(c, g_s.ctx, g_s.doigtsMax).a == FERMER_ONGLET) {
    g_s.ctx.ongletVise = true;
    bouclier(true);
  }
  majPointeur();  // aussi quand seul le nombre de doigts change : le plan peut devenir « annulé »
}

// --- Lecture HID : assemble les trames (modes parallèle et hybride) -----------
// --- Pavé miroir : les doigts en direct vers la fenêtre de réglages ---------------------------------------
// Demande : dans l'accueil et l'encadré « 2 Geste », le schéma du pavé montre les vrais doigts.
// Seulement quand la fenêtre de réglages a déclaré une zone de capture ET que le pointeur y est : en usage
// normal, rien n'est envoyé ni même décodé de plus. Au plus 60 trames par seconde (toujours quand le nombre
// de doigts change, dont la trame « plus aucun doigt »), et l'agent n'attend jamais plus de 30 ms.
// Format : {"r": hauteur/largeur du pavé, "c": [[id, x, y], …]}, x et y de 0 à 1 (coin haut gauche).
double g_tFlux = 0;
size_t g_nFlux = 0;           // doigts de la dernière trame envoyée (0 : rien en cours)
void envoyerContacts(const std::vector<Contact>& actifs, double rapport) {
  const double t = maintenantMs();
  const size_t n = actifs.size();
  if (n == 0 && g_nFlux == 0) return;
  if (n == g_nFlux && t - g_tFlux < 16) return;
  g_tFlux = t;
  g_nFlux = n;
  if (!g_capture || !IsWindow(g_capture)) return;
  char b[64];
  snprintf(b, sizeof b, "{\"r\":%.3f,\"c\":[", rapport);
  std::string j = b;
  for (size_t i = 0; i < n; i++) {
    snprintf(b, sizeof b, "%s[%lu,%.4f,%.4f]", i ? "," : "", actifs[i].id, std::clamp(actifs[i].x, 0.0, 1.0),
             std::clamp(actifs[i].y / std::max(rapport, 0.01), 0.0, 1.0));
    j += b;
  }
  j += "]}";
  COPYDATASTRUCT cd{REG_CONTACTS, DWORD(j.size()), j.data()};
  DWORD_PTR r = 0;
  SendMessageTimeoutW(g_capture, WM_COPYDATA, 0, LPARAM(&cd), SMTO_ABORTIFHUNG, 30, &r);
}

struct Assemblage { int attendu = 0; std::vector<std::pair<bool, Contact>> recus; };
std::map<HANDLE, Assemblage> g_assemblages;

// Hors geste, une trame à un seul doigt ne sert à rien (pavé miroir : un doigt se montre aussi). Sauf quand on attend
// le lever des doigts : le dernier levé s'annonce dans une trame à un seul contact. Sans elle, Doigté restait sourd
// jusqu'à ce que deux doigts se lèvent exactement ensemble (retour d'essai).
bool trameUnDoigtInutile(bool flux) { return !g_s.actif && !g_ignorerJusquALever && !flux; }

void surRapportHid(const RAWINPUT* ri) {
  Pave* p = pave(ri->header.hDevice);
  if (!p) return;
  double t0 = maintenantMs();
  Assemblage& a = g_assemblages[ri->header.hDevice];
  const DWORD taille = ri->data.hid.dwSizeHid;
  g_rapportPave = p->hauteurSurLargeur;
  // Pavé miroir : tant qu'une trame est en cours d'envoi, on va jusqu'au lever des doigts.
  const bool flux = g_capture && !g_pause && (g_nFlux > 0 || dansZoneCapture());

  for (DWORD r = 0; r < ri->data.hid.dwCount; r++) {
    PCHAR rap = reinterpret_cast<PCHAR>(const_cast<BYTE*>(ri->data.hid.bRawData) + r * taille);
    ULONG nb = 0;
    if (p->aNbContacts) {
      // Mode hybride : seul le premier rapport d'une trame porte le nombre de contacts.
      if (HidP_GetUsageValue(HidP_Input, PAGE_NUMERISEUR, p->lcNbContacts, U_NB_CONTACTS, &nb, p->pp(), rap, taille) ==
              HIDP_STATUS_SUCCESS && nb > 0) {
        a.attendu = int(nb);
        a.recus.clear();
        // Mesuré sur un vrai pavé : deux trames sur trois ne portent qu'un doigt (le curseur
        // qui bouge). Hors geste, aucun geste ne peut naître d'un seul doigt : on s'arrête là, sans
        // décoder les contacts.
        if (nb == 1 && trameUnDoigtInutile(flux)) {
          a.attendu = 0;
          g_unDoigt = true;
          continue;
        }
      }
    } else {
      a.attendu = int(p->doigts.size());
      a.recus.clear();
    }

    for (USHORT lc : p->doigts) {
      if (int(a.recus.size()) >= a.attendu) break;
      ULONG x = 0, y = 0, id = lc;
      if (HidP_GetUsageValue(HidP_Input, PAGE_GENERIQUE, lc, U_X, &x, p->pp(), rap, taille) != HIDP_STATUS_SUCCESS) continue;
      if (HidP_GetUsageValue(HidP_Input, PAGE_GENERIQUE, lc, U_Y, &y, p->pp(), rap, taille) != HIDP_STATUS_SUCCESS) continue;
      HidP_GetUsageValue(HidP_Input, PAGE_NUMERISEUR, lc, U_ID_CONTACT, &id, p->pp(), rap, taille);
      USAGE us[16];
      ULONG nu = 16;
      bool pointe = false;
      if (HidP_GetUsages(HidP_Input, PAGE_NUMERISEUR, lc, us, &nu, p->pp(), rap, taille) == HIDP_STATUS_SUCCESS)
        for (ULONG k = 0; k < nu; k++) pointe |= (us[k] == U_POINTE);
      Contact c{id,
                double(LONG(x) - p->xMin) / double(std::max<LONG>(1, p->xMax - p->xMin)),
                double(LONG(y) - p->yMin) / double(std::max<LONG>(1, p->yMax - p->yMin)) * p->hauteurSurLargeur};
      a.recus.push_back({pointe, c});
    }

    if (a.attendu > 0 && int(a.recus.size()) >= a.attendu) {
      std::vector<Contact> actifs;
      for (auto& [pointe, c] : a.recus)
        if (pointe) actifs.push_back(c);
      a.recus.clear();
      a.attendu = 0;
      double dt = maintenantMs() - t0;
      g_stats.trames++;
      g_stats.msAnalyse += dt;
      if (g_s.actif) {
        g_s.trames++;
        g_s.msAnalyse += dt;
      }
      if (flux) envoyerContacts(actifs, p->hauteurSurLargeur);  // avant le geste : le lever arrive avant son résultat
      surTrame(actifs);
      t0 = maintenantMs();
    }
  }
}

// --- Fenêtre de messages ------------------------------------------------------
// ---- Tests bloquants de la Bêta ---------------------
// Test 1 : veille moderne, veille prolongée, écran éteint. La fenêtre de Doigté ne reçoit pas les annonces générales
// (elle est « message-only ») : on s'abonne aux notifications de veille et à l'état de l'écran. À l'entrée, le geste
// en cours est annulé et les trames en cours oubliées ; à la sortie, l'abonnement au pavé est refait et mesuré, puis
// le premier contact est daté (« réabonné au pavé en moins de 2 s »).
bool g_enVeille = false, g_attentePremierContact = false;
double g_tReprise = 0;
int g_reprises = 0;
const GUID ETAT_ECRAN = {0x6FE69556, 0x704A, 0x47A0, {0x8F, 0x24, 0xC2, 0x8D, 0x93, 0x6F, 0xDA, 0x47}};  // GUID_CONSOLE_DISPLAY_STATE
bool abonnerPave() {
  RAWINPUTDEVICE rid{PAGE_NUMERISEUR, U_PAVE, RIDEV_INPUTSINK | RIDEV_DEVNOTIFY, g_hwnd};
  return g_hwnd && RegisterRawInputDevices(&rid, 1, sizeof rid);
}
void surVeille(bool entree, const char* raison) {
  if (entree) {
    if (g_enVeille) return;
    g_enVeille = true;
    if (g_s.actif) terminer(raison);
    g_assemblages.clear();  // une trame coupée par la veille ne doit pas se recoller à la suivante
    ecrire("%s · %s : geste en cours annulé, trames en cours oubliées.\n", horodatage().c_str(), raison);
    return;
  }
  if (!g_enVeille) return;
  g_enVeille = false;
  double t0 = maintenantMs();
  bool ok = abonnerPave();
  g_reprises++;
  g_tReprise = maintenantMs();
  g_attentePremierContact = true;
  ecrire("%s · %s : réabonné au pavé en %.1f ms%s (reprise n° %d).\n", horodatage().c_str(), raison, g_tReprise - t0,
         ok ? "" : " — ÉCHEC de l'abonnement", g_reprises);
}

// Test 2 : mise à jour du pilote du pavé. Si la description d'un pavé déjà connu change (nombre de doigts, plages
// X et Y, largeur, compte des contacts), Doigté se met en pause et l'explique, au lieu de mal lire les contacts. On
// reprend comme d'habitude (Ctrl + Alt + Échap ou le menu) : la nouvelle description est alors retenue.
std::map<std::string, std::string> g_signaturesEnAttente;  // nom de valeur → nouvelle description, à retenir à la reprise
std::string g_changementPave;                              // l'explication, tant que la pause n'est pas appliquée
// Rend vrai si cette description diffère de celle retenue pour ce modèle (la première fois, elle est retenue).
bool noterSignaturePave(const std::string& cle, const std::string& signature, std::string* avant = nullptr) {
  std::wstring nom = maj::large("Pave_" + cle);
  wchar_t v[512];
  DWORD t = sizeof v;
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Doigte", nom.c_str(), RRF_RT_REG_SZ, nullptr, v, &t) != ERROR_SUCCESS) {
    std::wstring s = maj::large(signature);
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Doigte", nom.c_str(), REG_SZ, s.c_str(), DWORD((s.size() + 1) * sizeof(wchar_t)));
    return false;
  }
  std::string connue = maj::etroit(v);
  if (avant) *avant = connue;
  return connue != signature;
}
void retenirSignaturesPave() {
  for (auto& [cle, s] : g_signaturesEnAttente) {
    std::wstring nom = maj::large("Pave_" + cle), w = maj::large(s);
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Doigte", nom.c_str(), REG_SZ, w.c_str(), DWORD((w.size() + 1) * sizeof(wchar_t)));
  }
  if (!g_signaturesEnAttente.empty()) ecrire("Pavé : nouvelle description retenue, Doigté reprend.\n");
  g_signaturesEnAttente.clear();
}
extern HWND g_hwndBarre;  // la fenêtre de l'icône, plus bas
void mettreEnPause(bool pause, UINT dureeMs, bool jusquAuRedemarrage);  // plus bas
void appliquerChangementPave() {
  if (g_changementPave.empty() || !g_hwndBarre) return;  // au lancement, attendu jusqu'à ce que l'icône existe
  std::string texte = g_changementPave;
  g_changementPave.clear();
  mettreEnPause(true, 0, false);
  annoncerEtat(texte, "Pavé changé : Doigté en pause", "alerte", 3, true);
}

// Test 4 : un écran branché, débranché ou tourné pendant un geste. La place visée a pu disparaître : on annule.
void surChangementEcran() {
  if (g_s.actif) terminer("écran changé pendant le geste");
  ecrire("%s · écrans changés (branchement, rotation ou échelle).\n", horodatage().c_str());
}

// --test-bloquants : ce que Doigté fait lui-même pour les tests bloquants de la Bêta (veille, pavé changé, question
// en attente). Le reste (pilotes, écrans, applications) se vérifie sur les PC d'essai : voir docs/BETA.md.
int testerBloquants() {
  g_opt.agir = true;
  int echecs = 0;
  auto verifier = [&](const std::string& quoi, bool ok) {
    printf("  %s %s\n", ok ? "ok  " : "ÉCHEC", quoi.c_str());
    if (!ok) echecs++;
  };
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteTestBloquants";
  RegisterClassW(&wc);

  printf("Test 1 · veille et reprise\n");
  g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
  surVeille(true, "essai de veille");
  surVeille(true, "essai de veille");  // l'écran éteint après la veille : une seule entrée
  verifier("entrée en veille notée une fois", g_enVeille && g_reprises == 0);
  surVeille(false, "essai de reprise");
  verifier("reprise : réabonné, premier contact attendu", !g_enVeille && g_reprises == 1 && g_attentePremierContact);
  surVeille(false, "essai de reprise");
  verifier("une reprise sans veille ne compte pas", g_reprises == 1);

  printf("Test 2 · description du pavé changée\n");
  const wchar_t* NOM_ESSAI = L"Pave_ESSAI_0000";
  RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Doigte", NOM_ESSAI);
  std::string avant;
  verifier("première fois : retenue sans pause", !noterSignaturePave("ESSAI_0000", "5 doigts · X 0 à 1000"));
  verifier("même description : rien", !noterSignaturePave("ESSAI_0000", "5 doigts · X 0 à 1000"));
  bool change = noterSignaturePave("ESSAI_0000", "4 doigts · X 0 à 2000", &avant);
  verifier("description différente : changement vu (avant : " + avant + ")", change && avant == "5 doigts · X 0 à 1000");
  g_signaturesEnAttente["ESSAI_0000"] = "4 doigts · X 0 à 2000";
  retenirSignaturesPave();
  verifier("la reprise retient la nouvelle description", !noterSignaturePave("ESSAI_0000", "4 doigts · X 0 à 2000"));
  RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Doigte", NOM_ESSAI);

  printf("Déplacer une fenêtre au pavé n'est pas un geste (retour d'essai)\n");
  {
    // Un vrai déplacement au clavier (Alt+Espace › Déplacer) : Windows annonce le début et la fin comme pour la souris.
    HWINEVENTHOOK crochet = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr, surDeplacementFenetre, 0, 0, WINEVENT_OUTOFCONTEXT);
    HWND f = CreateWindowExW(0, wc.lpszClassName, L"Doigté · fenêtre à déplacer", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 240, 200, 500, 300,
                             nullptr, nullptr, wc.hInstance, nullptr);
    SetForegroundWindow(f);
    static bool vuPendant = false;
    vuPendant = false;
    SetTimer(f, 1, 150, [](HWND h, UINT, UINT_PTR, DWORD) {  // pendant la boucle de déplacement : on note, puis Échap
      vuPendant = g_deplacementFenetre;
      KillTimer(h, 1);
      PostMessageW(h, WM_KEYDOWN, VK_ESCAPE, 0);
    });
    SendMessageW(f, WM_SYSCOMMAND, SC_MOVE, 0);  // rend la main à la fin du déplacement
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    verifier("Windows annonce le déplacement pendant qu'il a lieu", vuPendant);
    verifier("et sa fin", !g_deplacementFenetre);
    DestroyWindow(f);
    UnhookWinEvent(crochet);
    // Deux doigts pendant un déplacement : ignorés jusqu'à ce que tous se lèvent, même si le déplacement finit avant.
    std::vector<Contact> deux = {{1, 0.30, 0.30}, {2, 0.50, 0.30}}, aucun;
    g_ignorerJusquALever = false;
    surDeplacementFenetre(nullptr, EVENT_SYSTEM_MOVESIZESTART, nullptr, 0, 0, 0, 0);
    surTrame(deux);
    verifier("deux doigts pendant le déplacement : pas de geste", !g_s.actif && g_ignorerJusquALever);
    surDeplacementFenetre(nullptr, EVENT_SYSTEM_MOVESIZEEND, nullptr, 0, 0, 0, 0);
    deux[1].x = 0.70;
    surTrame(deux);
    verifier("déplacement fini, doigts toujours posés : toujours rien", !g_s.actif && g_ignorerJusquALever);
    surTrame(aucun);
    verifier("doigts levés : Doigté écoute de nouveau", !g_ignorerJusquALever);
    // Retour d'essai : les doigts se lèvent presque toujours l'un après l'autre. Les trames passent par le même
    // tri que dans surRapportHid ; la dernière annonce un seul contact, déjà levé.
    auto trame = [](size_t annonces, std::vector<Contact> poses) {
      if (annonces == 1 && trameUnDoigtInutile(false)) return;
      surTrame(poses);
    };
    surDeplacementFenetre(nullptr, EVENT_SYSTEM_MOVESIZESTART, nullptr, 0, 0, 0, 0);
    trame(2, deux);
    surDeplacementFenetre(nullptr, EVENT_SYSTEM_MOVESIZEEND, nullptr, 0, 0, 0, 0);
    trame(1, {deux[0]});
    verifier("un doigt levé, l'autre posé : toujours rien", !g_s.actif && g_ignorerJusquALever);
    trame(1, {});
    verifier("doigts levés l'un après l'autre : Doigté écoute de nouveau", !g_ignorerJusquALever);
    trame(2, deux);
    verifier("et le geste suivant est pris", g_s.actif);
    annulerGesteEnCours();
    // Une fenêtre détruite en plein déplacement : la fin n'est jamais annoncée.
    HWND g = CreateWindowExW(0, wc.lpszClassName, L"Doigté · fenêtre disparue", WS_OVERLAPPEDWINDOW, 0, 0, 200, 100, nullptr, nullptr,
                             wc.hInstance, nullptr);
    surDeplacementFenetre(nullptr, EVENT_SYSTEM_MOVESIZESTART, g, 0, 0, 0, 0);
    DestroyWindow(g);
    trame(2, deux);
    verifier("déplacement sans fin annoncée : le geste est pris", g_s.actif && !g_deplacementFenetre);
    annulerGesteEnCours();
    g_ignorerJusquALever = false;
  }

  printf("Test 5 · une question en attente est ramenée, jamais forcée\n");
  std::vector<Regle> rs;
  std::string e;
  lireRegles(REGLES_PAR_DEFAUT, rs, e);
  g_regles = rs;
  g_reglesChargees = true;
  HWND principale = CreateWindowExW(0, wc.lpszClassName, L"Doigté · document non enregistré", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                    200, 160, 640, 420, nullptr, nullptr, wc.hInstance, nullptr);
  HWND question = CreateWindowExW(0, wc.lpszClassName, L"Enregistrer les modifications ?", WS_POPUP | WS_CAPTION | WS_VISIBLE,
                                  320, 260, 360, 160, principale, nullptr, wc.hInstance, nullptr);
  EnableWindow(principale, FALSE);
  Contexte c;
  c.racine = principale;
  c.zone = "barre de titre";
  c.exe = "doigteproto.exe";
  c.pid = GetCurrentProcessId();
  Plan p = planifier(Geste::Pincer, c, 2);
  verifier("pincer → " + p.quoi, p.a == RAMENER);
  p = planifier(Geste::PincerFort, c, 2);
  verifier("double pincement → " + p.quoi + " (le processus n'est pas terminé)", p.a == RAMENER);
  executer(Geste::Pincer, c, 2);
  verifier("la fenêtre principale n'a pas été fermée", IsWindow(principale) != FALSE);
  EnableWindow(principale, TRUE);
  DestroyWindow(question);
  verifier("sans question en attente : fermer normalement", planifier(Geste::Pincer, c, 2).a == FERMER);
  DestroyWindow(principale);
  printf("Test des tests bloquants : %s\n", echecs ? "ÉCHEC" : "RÉUSSI");
  return echecs ? 1 : 0;
}

LRESULT CALLBACK procedure(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_POWERBROADCAST:  // test bloquant n° 1 : veille, reprise, écran éteint ou rallumé
      if (w == PBT_APMSUSPEND) surVeille(true, "mise en veille");
      else if (w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND) surVeille(false, "sortie de veille");
      else if (w == PBT_POWERSETTINGCHANGE) {
        auto* ps = reinterpret_cast<POWERBROADCAST_SETTING*>(l);
        if (ps && IsEqualGUID(ps->PowerSetting, ETAT_ECRAN) && ps->DataLength == sizeof(DWORD)) {
          DWORD v = *reinterpret_cast<const DWORD*>(ps->Data);  // 0 éteint, 1 allumé, 2 atténué
          if (v == 0) surVeille(true, "écran éteint");
          else if (v == 1) surVeille(false, "écran rallumé");
        }
      }
      return TRUE;
    case MSG_MACRO_AFFICHER: {  // étape « afficher » d'une macro : la bulle, sur ce fil
      std::unique_ptr<std::string> s(reinterpret_cast<std::string*>(l));
      montrerLook(LookBulle{"coche", *s, 0}, true, 2200);
      return 0;
    }
    case MSG_MACRO_FINIE: {
      std::unique_ptr<std::string> raison(reinterpret_cast<std::string*>(l));
      if (!w) montrerAvis("alerte", "Macro arrêtée : " + *raison);
      if (g_essaiMacro && IsWindow(g_essaiMacro))
        envoyerAuxReglages(g_essaiMacro, REG_FIN_ESSAI,
                           std::string("{\"ok\":") + (w ? "true" : "false") + ",\"raison\":" + jsonTexte(*raison) + "}");
      g_essaiMacro = nullptr;
      return 0;
    }
    case MSG_ENR_MAJ:  // l'enregistreur a noté une étape : la barre d'enregistrement suit
      envoyerEnregistrement(false);
      return 0;
    case WM_INPUT: {
      if (g_attentePremierContact) {  // test bloquant n° 1 : combien de temps après la reprise
        g_attentePremierContact = false;
        ecrire("Reprise : premier contact reçu %.1f s après la sortie de veille.\n", (maintenantMs() - g_tReprise) / 1000);
      }
      double t0 = maintenantMs(), imbrique0 = g_msImbrique;
      g_unDoigt = false;
      // Un seul appel dans le cas courant : le tampon garde la taille du plus grand rapport vu.
      static std::vector<BYTE> tampon(512);
      UINT taille = UINT(tampon.size());
      UINT lu = GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, tampon.data(), &taille, sizeof(RAWINPUTHEADER));
      if (lu == UINT(-1)) {  // trop petit : on demande la taille, puis on relit
        taille = 0;
        GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, nullptr, &taille, sizeof(RAWINPUTHEADER));
        if (tampon.size() < taille) tampon.resize(taille);
        lu = taille ? GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, tampon.data(), &taille,
                                      sizeof(RAWINPUTHEADER))
                    : UINT(-1);
      }
      if (lu != UINT(-1)) {
        auto* ri = reinterpret_cast<RAWINPUT*>(tampon.data());
        if (ri->header.dwType == RIM_TYPEHID) surRapportHid(ri);
      }
      LRESULT r = DefWindowProcW(h, m, w, l);
      double d = maintenantMs() - t0 - (g_msImbrique - imbrique0);
      if (g_unDoigt) g_stats.msUnDoigt += d, g_stats.tramesUnDoigt++;
      else g_stats.msAutres += d;
      return r;
    }
    case WM_INPUT_DEVICE_CHANGE: {
      // Windows annonce aussi les pavés déjà présents à l'abonnement : pave() les garde en cache.
      HANDLE d = reinterpret_cast<HANDLE>(l);
      if (w == GIDC_ARRIVAL) {
        pave(d);
        appliquerChangementPave();  // un pilote mis à jour : description différente
      } else {
        g_paves.erase(d);
        g_assemblages.erase(d);
        if (g_s.actif) terminer("pavé retiré");
      }
      return 0;
    }
    case WM_TIMER:
      if (w == MINUTEUR_BULLE_TENUE) {  // la bulle a été vue : fondu de sortie
        cacherBulle(false);
        return 0;
      }
      if (w == MINUTEUR_BULLE_FONDU) {
        pasBulle();
        return 0;
      }
      if (w == MINUTEUR_POINTEUR_PULSE) {
        KillTimer(h, MINUTEUR_POINTEUR_PULSE);
        if (g_aVisuel) montrerPointeur(g_visuelAffiche, false, nullptr);
        return 0;
      }
      if (w == MINUTEUR_POINTEUR_FIN) {
        retablirPointeur();
        return 0;
      }
      if (w == MINUTEUR_POINTEUR_SECU) {
        if (g_pointeurModifie) ecrire("  ! Pointeur rétabli par sécurité après 5 s\n");
        retablirPointeur();
        return 0;
      }
      if (w == MINUTEUR_CONSO) {
        releverConso();
        return 0;
      }
      if (w == MINUTEUR_RELACHE) {
        if (g_ignorerJusquALever) finIgnorer();
        else terminer("plus de données du pavé");
      }
      else if (w == MINUTEUR_QUEUE) {
        KillTimer(h, MINUTEUR_QUEUE);
        if (!g_s.actif) {
          long queue = g_molBloquee - g_bloqueeAvantQueue;
          if (queue) ecrire("    + %ld événements de molette bloqués après le relâchement (inertie)\n", queue);
          bouclier(false);
        }
      }
      return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

HANDLE g_fini = nullptr;
double g_tLancement = 0;

BOOL WINAPI surCtrl(DWORD) {
  // Ctrl+C ou fermeture de la fenêtre : on laisse au programme le temps d'écrire le résumé.
  PostThreadMessageW(g_fil, WM_QUIT, 0, 0);
  if (g_fini) WaitForSingleObject(g_fini, 4000);
  return TRUE;
}

double processeurS() {
  FILETIME c, e, k, u;
  if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0;
  auto s = [](FILETIME t) { return double((ULONGLONG(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 1e7; };
  return s(k) + s(u);
}

// --- Relevé de consommation (réserve 1 du bilan) ---------------------------------
// Chaque minute : processeur, mémoire, gestes et trames de la minute, dans conso_minutes.csv. Le
// résumé sépare les minutes SANS geste (le vrai coût au repos, objectif < 0,1 % d'un cœur) de celles
// avec gestes, que les séances d'essai mélangeaient.
UINT g_intervalleConsoMs = 60000;
struct Conso {
  double t = 0, cpu = 0;
  unsigned long long trames = 0;
  unsigned gestes = 0;
  double reposCpu = 0, reposDuree = 0, actifCpu = 0, actifDuree = 0;
  double travailMaxMo = 0, priveeMaxMo = 0;
  int minutesRepos = 0, minutesActives = 0;
} g_conso_s;

void demarrerConso() {
  g_conso_s.t = maintenantMs();
  g_conso_s.cpu = processeurS();
  if (g_hwnd) SetTimer(g_hwnd, MINUTEUR_CONSO, g_intervalleConsoMs, nullptr);
}

void releverConso() {
  double t = maintenantMs(), cpu = processeurS();
  double duree = (t - g_conso_s.t) / 1000.0, dcpu = cpu - g_conso_s.cpu;
  if (duree < 1) return;
  unsigned gestes = g_stats.nbGestes - g_conso_s.gestes;
  unsigned long long trames = g_stats.trames - g_conso_s.trames;
  PROCESS_MEMORY_COUNTERS_EX m{};
  m.cb = sizeof m;
  GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m);
  double travail = m.WorkingSetSize / 1048576.0, privee = m.PrivateUsage / 1048576.0;
  g_conso_s.travailMaxMo = std::max(g_conso_s.travailMaxMo, travail);
  g_conso_s.priveeMaxMo = std::max(g_conso_s.priveeMaxMo, privee);
  if (gestes == 0) g_conso_s.reposCpu += dcpu, g_conso_s.reposDuree += duree, g_conso_s.minutesRepos++;
  else g_conso_s.actifCpu += dcpu, g_conso_s.actifDuree += duree, g_conso_s.minutesActives++;
  char l[256];
  snprintf(l, sizeof l, "%s;%.0f;%u;%llu;%.1f;%.3f;%.1f;%.1f\n", horodatage().c_str(), duree, gestes, trames, dcpu * 1000,
           dcpu / duree * 100.0, travail, privee);
  deposer(CONSO, l);
  g_conso_s.t = t, g_conso_s.cpu = cpu, g_conso_s.gestes = g_stats.nbGestes, g_conso_s.trames = g_stats.trames;
}

void ecrireResume(FILE* f) {
  double cpuS = processeurS();
  double dureeS = (maintenantMs() - g_tLancement) / 1000.0;
  fprintf(f, "Résumé du %s : %.0f s de fonctionnement, %llu trames analysées, %.1f µs en moyenne par trame.\n",
          horodatage().c_str(), dureeS, g_stats.trames,
          g_stats.trames ? g_stats.msAnalyse * 1000.0 / double(g_stats.trames) : 0.0);
  fprintf(f, "Processeur : %.2f s au total, soit %.3f %% d'un cœur en moyenne.\n", cpuS,
          dureeS > 0 ? cpuS / dureeS * 100.0 : 0.0);
  auto& c = g_conso_s;
  if (c.minutesRepos + c.minutesActives > 0) {
    fprintf(f, "  sans geste (%d relevés, %.0f s, pointeur compris) : %.3f %% d'un cœur\n", c.minutesRepos, c.reposDuree,
            c.reposDuree > 0 ? c.reposCpu / c.reposDuree * 100.0 : 0.0);
    // Par geste : tout le processeur des relevés avec gestes, divisé par le nombre de gestes (un plafond).
    // On retranchait le « repos », mais un relevé sans geste n'est pas un repos : le pointeur bouge (trames
    // à un doigt), la fenêtre de réglages interroge l'agent. Un essai donnait ainsi -4,4 ms.
    fprintf(f, "  avec gestes (%d relevés, %.0f s, %u gestes) : %.3f %% d'un cœur, %.1f ms de processeur par geste au plus\n",
            c.minutesActives, c.actifDuree, g_stats.nbGestes, c.actifDuree > 0 ? c.actifCpu / c.actifDuree * 100.0 : 0.0,
            g_stats.nbGestes ? c.actifCpu * 1000.0 / g_stats.nbGestes : 0.0);
    fprintf(f, "Mémoire : %.1f Mo au plus (ensemble de travail), %.1f Mo privés au plus.\n", c.travailMaxMo, c.priveeMaxMo);
  }
  auto& s = g_stats;
  fprintf(f, "Où passe le temps (horloge, ms) : trames à un doigt %.0f (%llu trames, %.1f µs chacune) ; "
             "trames de gestes %.0f ; contexte %.0f ; pointeur %.0f ; actions %.0f\n",
          s.msUnDoigt, s.tramesUnDoigt, s.tramesUnDoigt ? s.msUnDoigt * 1000.0 / double(s.tramesUnDoigt) : 0.0, s.msAutres,
          s.msContexte, g_msPointeur, s.msAction);
  for (auto& [cle, n] : g_stats.gestes) fprintf(f, "  %3d × %s\n", n, cle.c_str());
}

void ouvrirJournal() {
  wchar_t chemin[MAX_PATH];
  GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  // v2 : colonnes ajoutées pour régler les seuils et mesurer le coût. Nouveau fichier pour ne pas
  // mélanger avec l'ancien en-tête.
  wcscpy_s(chemin, fichierDonnees(L"journal_gestes_v4.csv").c_str());
  bool neuf = GetFileAttributesW(chemin) == INVALID_FILE_ATTRIBUTES;
  // Écriture partagée : la fenêtre de réglages lit ces journaux pendant que Doigté tourne (statistiques anonymes).
  if (!(g_journal = _wfsopen(chemin, L"ab", _SH_DENYNO))) return;
  if (neuf)
    fprintf(g_journal, "\xEF\xBB\xBFhorodatage;doigts;geste;zone;processus;hit_test;ecart_depart;ecart_min;rapport_ecart;"
                       "deplacement;molette_vue;molette_bloquee;duree_ms;trames;analyse_us_moy;action_ms;action\n");
  ecrire("Journal : %s\n", utf8(chemin).c_str());
  wcscpy_s(chemin, fichierDonnees(L"trace_pincements.csv").c_str());
  bool neuve = GetFileAttributesW(chemin) == INVALID_FILE_ATTRIBUTES;
  if ((g_trace = _wfsopen(chemin, L"ab", _SH_DENYNO)) != nullptr && neuve)
    fprintf(g_trace, "\xEF\xBB\xBFhorodatage;geste;action;ecart_depart;relance;ecarts_toutes_les_20_ms\n");
  wcscpy_s(chemin, fichierDonnees(L"conso_minutes.csv").c_str());
  bool nouvelle = GetFileAttributesW(chemin) == INVALID_FILE_ATTRIBUTES;
  if ((g_conso = _wfsopen(chemin, L"ab", _SH_DENYNO)) != nullptr && nouvelle)
    fprintf(g_conso, "\xEF\xBB\xBFhorodatage;duree_s;gestes;trames;processeur_ms;pourcent_coeur;memoire_travail_mo;memoire_privee_mo\n");
}

// Le résumé de fin de session (journal et resume_sessions.txt), une seule fois. Appelé à la sortie normale,
// et aussi quand Windows ferme la session : sinon, une session arrêtée par un redémarrage n'avait
// laissé aucun résumé, le processus étant arrêté sans repasser par la fin de main.
bool g_sessionEcrite = false;
void ecrireFinDeSession(const char* raison) {
  if (g_sessionEcrite) return;
  g_sessionEcrite = true;
  releverConso();  // la dernière minute, même incomplète
  arreterEcriture();
  if (g_sortie) {
    if (raison) fputs(raison, g_sortie);
    fputs("\n", g_sortie);
    ecrireResume(g_sortie);
    fflush(g_sortie);
  }
  wchar_t chemin[MAX_PATH];
  GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  wcscpy_s(chemin, fichierDonnees(L"resume_sessions.txt").c_str());
  FILE* r = nullptr;
  if (!_wfopen_s(&r, chemin, L"ab") && r) {
    ecrireResume(r);
    fprintf(r, "\n");
    fclose(r);
  }
  for (FILE* f : {g_journal, g_trace, g_conso})
    if (f) fflush(f);
}

// --- Agent : instance unique, pause d'urgence, icône près de l'horloge ------------
// Phase Moteur, premier jalon. Compilé avec DOIGTE_AGENT,
// le même code donne DoigteAgent.exe : pas de console, journal de bord dans doigte_agent.log.
// Le prototype de console a lui aussi l'icône et le raccourci de pause.

HANDLE g_instance = nullptr;
HWND g_hwndBarre = nullptr;
NOTIFYICONDATAW g_nid{};
HICON g_iconeActive = nullptr, g_iconePause = nullptr;
UINT g_msgBarreRecreee = 0;
bool g_raccourciPause = false;
constexpr UINT MSG_ICONE = WM_APP + 10;
constexpr int RACCOURCI_PAUSE = 1;
constexpr UINT_PTR MINUTEUR_PAUSE = 6;
enum { CMD_PAUSE = 100, CMD_PAUSE_1H, CMD_REGLAGES, CMD_REGLES, CMD_JOURNAUX, CMD_QUITTER, CMD_ETAT, CMD_ACCUEIL,
       CMD_PAUSE_DEMARRAGE, CMD_SANS_ECHEC, CMD_MAJ };

// Un seul Doigté à la fois : deux moteurs agiraient deux fois sur chaque geste.
bool prendreInstance() {
  g_instance = CreateMutexW(nullptr, TRUE, L"Local\\Doigte.Gestes");
  return g_instance && GetLastError() != ERROR_ALREADY_EXISTS;
}

std::wstring dossierExe() {
  wchar_t chemin[MAX_PATH];
  GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  if (wchar_t* s = wcsrchr(chemin, L'\\')) *s = 0;
  return chemin;
}

// L'icône près de l'horloge : le logo de la refonte (icones.h), gris et point ambre en pause.
HICON dessinerIcone(bool pause, int taille) {
  using namespace Gdiplus;
  Bitmap bmp(taille, taille, PixelFormat32bppARGB);
  {
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    dessinerLogoDoigte(g, 0, 0, REAL(taille), pause);
  }
  HICON h = nullptr;
  bmp.GetHICON(&h);
  return h;
}

// Annonces (demande) : plus aucune notification Windows, qui s'empilaient dans le centre de
// notifications. Fenêtre de réglages visible : un toast dans la fenêtre (REG_ANNONCE). Sinon, seulement pour
// un changement d'état critique, la bulle près du pointeur, qui s'efface seule.
HWND fenetreReglagesVisible() {
  HWND h = FindWindowW(L"DoigteReglages", nullptr);
  return h && IsWindowVisible(h) && !IsIconic(h) ? h : nullptr;
}
// texte : la phrase du toast (vide : la fenêtre s'en charge elle-même) ; court, icone, style : la bulle.
void annoncerEtat(const std::string& texte, const std::string& court, const char* icone, int style, bool critique) {
  if (HWND f = fenetreReglagesVisible()) {
    if (!texte.empty())
      envoyerAuxReglages(f, REG_ANNONCE, "{\"texte\":" + jsonTexte(texte) + ",\"erreur\":" + (style == 3 ? "true" : "false") + "}");
    return;
  }
  if (critique && g_hwnd) montrerLook(LookBulle{icone, court, style}, true, 2600);
}

void majIcone() {
  if (!g_hwndBarre) return;
  g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
  g_nid.hIcon = g_pause ? g_iconePause : g_iconeActive;
  wcscpy_s(g_nid.szTip, g_pause ? L"Doigté · en pause (Ctrl+Alt+Échap pour reprendre)"
                                : estEleve() ? L"Doigté · actif (mode administrateur)" : L"Doigté · actif");
  Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

// Un geste en cours au moment de la pause est abandonné : rien ne s'exécute, le bouclier se retire
// et la flèche de l'utilisateur revient.
void annulerGesteEnCours() {
  if (g_hwnd) KillTimer(g_hwnd, MINUTEUR_RELACHE);
  if (g_s.actif) {
    g_s.ctx.liberer();
    g_s = Suivi{};
  }
  bouclier(false);
  retablirPointeur();
  cacherBulle(true);
}

// « Pause jusqu'au redémarrage » : la pause tient même si Doigté est relancé,
// jusqu'au prochain démarrage de Windows. On retient l'instant du démarrage, en minutes.
ULONGLONG idDemarrage() {
  FILETIME f;
  GetSystemTimeAsFileTime(&f);
  ULONGLONG maintenant = (ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime;
  return (maintenant - GetTickCount64() * 10000ULL) / 600000000ULL;
}
bool pauseJusquAuRedemarrage() {  // une pause de ce genre court-elle depuis ce démarrage de Windows ?
  ULONGLONG v = 0;
  DWORD t = sizeof v;
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Doigte", L"PauseDemarrage", RRF_RT_REG_QWORD, nullptr, &v, &t) != ERROR_SUCCESS)
    return false;
  ULONGLONG id = idDemarrage();
  return (v > id ? v - id : id - v) <= 2;  // à deux minutes près : l'horloge peut être recalée
}
void mettreEnPause(bool pause, UINT dureeMs, bool jusquAuRedemarrage = false) {
  g_pause = pause;
  if (g_hwndBarre) KillTimer(g_hwndBarre, MINUTEUR_PAUSE);
  if (!pause) retenirSignaturesPave();  // la reprise vaut accord pour la nouvelle description du pavé
  if (pause) {
    annulerGesteEnCours();
    if (dureeMs && g_hwndBarre) SetTimer(g_hwndBarre, MINUTEUR_PAUSE, dureeMs, nullptr);
  }
  if (AGENT && pause && jusquAuRedemarrage) {
    ULONGLONG id = idDemarrage();
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Doigte", L"PauseDemarrage", REG_QWORD, &id, sizeof id);
  } else if (AGENT) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Doigte", L"PauseDemarrage");
  }
  majIcone();
  if (pause)
    annoncerEtat(jusquAuRedemarrage ? "Doigté est en pause jusqu'au redémarrage de Windows. Ctrl + Alt + Échap pour reprendre avant."
                 : dureeMs ? "Doigté est en pause pour une heure. Ctrl + Alt + Échap pour reprendre avant."
                           : "Doigté est en pause. Ctrl + Alt + Échap pour reprendre.",
                 jusquAuRedemarrage ? "En pause jusqu'au redémarrage" : dureeMs ? "Pause d'une heure" : "Doigté en pause", "pause", 0, true);
  else
    annoncerEtat("Doigté est de retour : les gestes fonctionnent de nouveau.", "Doigté de retour", "reprendre", 0, true);
  ecrire("%s %s\n", horodatage().c_str(),
         pause ? (jusquAuRedemarrage ? "· pause jusqu'au redémarrage" : dureeMs ? "· pause d'une heure" : "· pause") : "· reprise");
}

// Menu de l'icône (refonte) : l'état en tête (point vert ou ambre), « Réglages… » en
// gras (l'action par défaut), la pause avec son raccourci, des icônes du même jeu que la bulle, et des
// menus sombres quand Windows l'est.
bool appsClair() {
  DWORD v = 1, t = sizeof v;
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
               L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &t);
  return v != 0;
}

// Menus sombres : uxtheme n'expose ces deux fonctions que par leur numéro (Windows 10 1903 et plus,
// utilisées par l'Explorateur, le Bloc-notes, Notepad++…). Absentes : menus clairs, rien de cassé.
void autoriserMenusSombres() {
  HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!ux) return;
  using Mode = int(WINAPI*)(int);
  using Vider = void(WINAPI*)();
  auto mode = reinterpret_cast<Mode>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(135))));
  auto vider = reinterpret_cast<Vider>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(136))));
  if (mode) mode(1);  // 1 : suivre le thème de Windows
  if (vider) vider();
}

// Une icône de menu : bitmap 32 bits à alpha prémultiplié, comme le veulent les menus de Windows.
HBITMAP bitmapMenu(const char* icone, Gdiplus::Color couleur, bool point = false) {
  using namespace Gdiplus;
  int t = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
  BITMAPINFO bi{};
  bi.bmiHeader = {sizeof bi.bmiHeader, t, -t, 1, 32, BI_RGB};
  void* bits = nullptr;
  HBITMAP b = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!b) return nullptr;
  Bitmap bmp(t, t, t * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
  Graphics g(&bmp);
  g.Clear(Color(0, 0, 0, 0));
  g.SetSmoothingMode(SmoothingModeAntiAlias);
  g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
  if (point) {  // l'état : un simple point de couleur, 6 px à 96 ppp
    SolidBrush p(couleur);
    float d = t * 6.0f / 16.0f;
    g.FillEllipse(&p, (t - d) / 2, (t - d) / 2, d, d);
  } else {
    dessinerIconeDoigte(g, icone, couleur, 0, 0, REAL(t), 1.9f);
  }
  return b;
}

void afficherMenu(HWND h) {
  const bool clair = appsClair();
  const Gdiplus::Color encre = clair ? Gdiplus::Color(255, 17, 19, 24) : Gdiplus::Color(255, 236, 238, 242);
  std::vector<HBITMAP> bitmaps;
  HMENU m = CreatePopupMenu();
  auto ajouter = [&](UINT id, const wchar_t* texte, const char* icone, bool parDefaut = false) {
    AppendMenuW(m, MF_STRING, id, texte);
    if (!icone) return;
    MENUITEMINFOW mi{sizeof mi};
    mi.fMask = MIIM_BITMAP;
    mi.hbmpItem = bitmapMenu(icone, encre);
    bitmaps.push_back(mi.hbmpItem);
    SetMenuItemInfoW(m, id, FALSE, &mi);
    if (parDefaut) SetMenuDefaultItem(m, id, FALSE);
  };
  // L'état, en tête : un point vert (actif) ou ambre (en pause), comme dans la fenêtre de réglages.
  AppendMenuW(m, MF_STRING, CMD_ETAT, g_pause ? L"Doigté est en pause" : L"Doigté est actif");
  {
    MENUITEMINFOW mi{sizeof mi};
    mi.fMask = MIIM_BITMAP;
    mi.hbmpItem = bitmapMenu("", g_pause ? Gdiplus::Color(255, 217, 119, 6) : Gdiplus::Color(255, 22, 163, 74), true);
    bitmaps.push_back(mi.hbmpItem);
    SetMenuItemInfoW(m, CMD_ETAT, FALSE, &mi);
  }
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  ajouter(CMD_REGLAGES, L"Réglages…", "reglages", true);
  if (std::string dispo = maj::disponible(); !dispo.empty())  // une version plus récente a été trouvée
    ajouter(CMD_MAJ, (L"Mettre à jour vers " + maj::large(dispo) + L"…").c_str(), "importer");
  ajouter(CMD_ACCUEIL, L"Découvrir les gestes…", "geste-ecarter");
  ajouter(CMD_PAUSE, g_pause ? L"Reprendre\tCtrl+Alt+Échap" : L"Mettre en pause\tCtrl+Alt+Échap", g_pause ? "reprendre" : "pause");
  if (!g_pause) ajouter(CMD_PAUSE_1H, L"Pause d'une heure", "horloge");
  if (!g_pause) ajouter(CMD_PAUSE_DEMARRAGE, L"Pause jusqu'au redémarrage", "pause");
  if (g_sansEchec) {  // mode sans échec : la sortie est là où l'on regarde quand quelque chose a changé
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    ajouter(CMD_SANS_ECHEC, L"Réactiver les gestes de fermeture (mode sans échec)", "alerte");
  }
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  ajouter(CMD_REGLES, L"Ouvrir regles.json", "fichier");
  ajouter(CMD_JOURNAUX, L"Dossier des journaux", "dossier");
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  ajouter(CMD_QUITTER, L"Quitter Doigté", "quitter");
  POINT p;
  GetCursorPos(&p);
  SetForegroundWindow(h);  // sans cela, le menu ne se ferme pas quand on clique ailleurs
  TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, p.x, p.y, 0, h, nullptr);
  PostMessageW(h, WM_NULL, 0, 0);
  DestroyMenu(m);
  for (HBITMAP b : bitmaps) DeleteObject(b);
}

LRESULT CALLBACK procBarre(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_DISPLAYCHANGE) surChangementEcran();  // test bloquant n° 4 (cette fenêtre-ci reçoit l'annonce)
  if (g_msgBarreRecreee && m == g_msgBarreRecreee) {  // l'Explorateur a redémarré : l'icône est à remettre
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
    majIcone();
    return 0;
  }
  switch (m) {
    case MSG_ICONE:
      switch (LOWORD(l)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
        case WM_CONTEXTMENU: afficherMenu(h); break;
      }
      return 0;
    case WM_HOTKEY:
      if (w == RACCOURCI_PAUSE) mettreEnPause(!g_pause, 0);
      return 0;
    case WM_TIMER:
      if (w == MINUTEUR_PAUSE) mettreEnPause(false, 0);
      return 0;
    case WM_COMMAND:
      switch (LOWORD(w)) {
        case CMD_PAUSE: mettreEnPause(!g_pause, 0); break;
        case CMD_PAUSE_1H: mettreEnPause(true, 3600 * 1000); break;
        case CMD_PAUSE_DEMARRAGE: mettreEnPause(true, 0, true); break;
        case CMD_SANS_ECHEC: desactiverSansEchec(); break;
        case CMD_JOURNAUX: lancerCommeUtilisateur(dossierDonnees(), L"", L""); break;
        case CMD_ETAT:  // la ligne d'état ouvre les réglages, là où l'état se règle
        case CMD_REGLAGES:
          lancerDoigte(dossierExe() + L"\\DoigteReglages.exe", L"", dossierExe());
          break;
        case CMD_MAJ:  // la ligne « Mises à jour » des réglages, d'où l'on lance l'installeur vérifié
          lancerDoigte(dossierExe() + L"\\DoigteReglages.exe", L"--maj", dossierExe());
          break;
        case CMD_ACCUEIL:  // l'accueil de 60 secondes, dans la fenêtre de réglages
          lancerDoigte(dossierExe() + L"\\DoigteReglages.exe", L"--accueil", dossierExe());
          break;
        case CMD_REGLES: lancerCommeUtilisateur(L"notepad.exe", L"\"" + g_cheminRegles + L"\"", L""); break;
        case CMD_QUITTER: PostQuitMessage(0); break;
      }
      return 0;
    case WM_COPYDATA: {  // la fenêtre de réglages (DoigteReglages.exe)
      const auto* cd = reinterpret_cast<const COPYDATASTRUCT*>(l);
      HWND de = reinterpret_cast<HWND>(w);
      if (!cd || !IsWindow(de)) return FALSE;
      switch (cd->dwData) {
        case REG_PAUSE: mettreEnPause(!g_pause, 0); break;
        case REG_SANS_ECHEC: desactiverSansEchec(); break;  // « Réactiver » dans les réglages
        case REG_CAPTURE:  // avec l'encadré « Geste » (RECT, pixels de la zone cliente) ; sans : toute la fenêtre
          g_capture = de;
          if (cd->cbData == sizeof(RECT) && cd->lpData) memcpy(&g_captureZone, cd->lpData, sizeof(RECT));
          else GetClientRect(de, &g_captureZone);
          break;
        case REG_FIN_CAPTURE:
          if (g_capture == de) g_capture = nullptr, SetRectEmpty(&g_captureZone), g_nFlux = 0;
          break;
        case REG_RECHARGER: {  // regles.json vient d'être enregistré : relu tout de suite, résultat renvoyé
          bool ok = chargerRegles(false, true);
          envoyerAuxReglages(de, REG_REPONSE_RECHARGE,
                             std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"erreur\":" + jsonTexte(g_erreurRegles) + "}");
          break;
        }
        case REG_ENREGISTRER: {  // assistant de macros : « debut », « pause », « reprise », « fin »
          std::string quoi(static_cast<const char*>(cd->lpData), cd->cbData);
          if (quoi == "debut") commencerEnregistrement(de);
          else if (quoi == "fin") finirEnregistrement();
          else if (g_enr) {
            std::lock_guard<std::mutex> v(g_enr->mx);
            g_enr->enPause = quoi == "pause";
          }
          return TRUE;
        }
        case REG_ESSAYER_MACRO: {  // « Essayez ! » : la règle de l'assistant, jouée une fois tout de suite
          std::string regle(static_cast<const char*>(cd->lpData), cd->cbData), erreur;
          std::vector<Regle> rs;
          std::string raison;
          if (!lireRegles("{\"regles\":[" + regle + "]}", rs, erreur) || rs.empty()) raison = erreur;
          else {
            std::vector<Etape> etapes = rs[0].etapes;  // une action simple se joue comme une macro d'une étape
            if (rs[0].action == "touches" || rs[0].action == "lancer") etapes = {{rs[0].action, rs[0].valeur, 0}};
            if (etapes.empty()) raison = "rien à jouer";
            else if (jouerMacro(etapes, rs[0].nom + " (essai)")) g_essaiMacro = de;
            else raison = "une macro est déjà en cours";
          }
          if (!raison.empty())
            envoyerAuxReglages(de, REG_FIN_ESSAI, "{\"ok\":false,\"raison\":" + jsonTexte(raison) + "}");
          return TRUE;
        }
      }
      envoyerAuxReglages(de, REG_REPONSE_ETAT, std::string("{\"pause\":") + (g_pause ? "true" : "false") +
                                                   ",\"agent\":" + (AGENT ? "true" : "false") +
                                                   ",\"admin\":" + (estEleve() ? "true" : "false") +
                                                   // pour les essais : un geste commencé au pointeur serait-il capté ?
                                                   ",\"ici\":" + (dansZoneCapture() ? "true" : "false") +
                                                   ",\"rapport\":" + std::to_string(g_rapportPave) +
                                                   ",\"sansEchec\":" + (g_sansEchec ? jsonTexte(g_raisonSansEchec) : std::string("null")) + "}");
      return TRUE;
    }
    case WM_ENDSESSION:  // fermeture de session : la flèche revient avant tout, puis le résumé
      if (w) {           // (Windows peut arrêter le processus dès le retour de ce message)
        annulerGesteEnCours();
        retablirPointeur();
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        ecrire("%s · Windows ferme la session (arrêt, redémarrage ou déconnexion).\n", horodatage().c_str());
        ecrireFinDeSession(nullptr);
      }
      return 0;
    case WM_CLOSE:  // DoigteAgent.exe --quitter
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

void demarrerBarre() {
  autoriserMenusSombres();
  WNDCLASSW wc{};
  wc.lpfnWndProc = procBarre;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteBarre";
  RegisterClassW(&wc);
  g_hwndBarre = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"Doigté", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                wc.hInstance, nullptr);
  if (!g_hwndBarre) return;
  // Doigté en administrateur : la fenêtre de réglages (au niveau normal) doit pouvoir lui écrire, et
  // l'Explorateur doit pouvoir lui signaler une barre des tâches recréée et les clics sur l'icône.
  ChangeWindowMessageFilterEx(g_hwndBarre, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
  g_msgBarreRecreee = RegisterWindowMessageW(L"TaskbarCreated");
  ChangeWindowMessageFilterEx(g_hwndBarre, g_msgBarreRecreee, MSGFLT_ALLOW, nullptr);
  ChangeWindowMessageFilterEx(g_hwndBarre, MSG_ICONE, MSGFLT_ALLOW, nullptr);
  int taille = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
  g_iconeActive = dessinerIcone(false, taille);
  g_iconePause = dessinerIcone(true, taille);
  g_nid.cbSize = sizeof g_nid;
  g_nid.hWnd = g_hwndBarre;
  g_nid.uID = 1;
  g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
  g_nid.uCallbackMessage = MSG_ICONE;
  g_nid.hIcon = g_iconeActive;
  wcscpy_s(g_nid.szTip, estEleve() ? L"Doigté · actif (mode administrateur)" : L"Doigté · actif");
  Shell_NotifyIconW(NIM_ADD, &g_nid);
  g_nid.uVersion = NOTIFYICON_VERSION_4;
  Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
  g_raccourciPause = RegisterHotKey(g_hwndBarre, RACCOURCI_PAUSE, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_ESCAPE) != FALSE;
  if (!g_raccourciPause) ecrire("  ! Ctrl+Alt+Échap est déjà pris par un autre programme : la pause reste dans le menu de l'icône.\n");
}

void arreterBarre() {
  if (!g_hwndBarre) return;
  if (g_raccourciPause) UnregisterHotKey(g_hwndBarre, RACCOURCI_PAUSE);
  Shell_NotifyIconW(NIM_DELETE, &g_nid);
  DestroyWindow(g_hwndBarre);
  g_hwndBarre = nullptr;
  if (g_iconeActive) DestroyIcon(g_iconeActive);
  if (g_iconePause) DestroyIcon(g_iconePause);
}

// Démarrage avec Windows : une valeur dans HKCU\…\Run, pour l'utilisateur seulement.
int demarrageAuto(bool oui) {
  if (paquet::actif()) {  // Store : Windows ignore la clé Run des applications empaquetées
    printf("Doigté du Store : le démarrage se règle dans Réglages › Général ou Paramètres › Applications › Démarrage.\n");
    return 2;
  }
  HKEY k = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &k)) {
    printf("Impossible d'ouvrir la clé de démarrage.\n");
    return 1;
  }
  LONG r;
  if (oui) {
    wchar_t chemin[MAX_PATH];
    GetModuleFileNameW(nullptr, chemin, MAX_PATH);
    std::wstring ligne = L"\"" + std::wstring(chemin) + L"\" --demarrage";
    r = RegSetValueExW(k, L"Doigte", 0, REG_SZ, reinterpret_cast<const BYTE*>(ligne.c_str()),
                       DWORD((ligne.size() + 1) * sizeof(wchar_t)));
  } else {
    r = RegDeleteValueW(k, L"Doigte");
    if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
  }
  RegCloseKey(k);
  printf("%s\n", r == ERROR_SUCCESS ? (oui ? "Doigté démarrera avec Windows." : "Doigté ne démarrera plus avec Windows.")
                                    : "Échec de la modification du démarrage.");
  return r == ERROR_SUCCESS ? 0 : 1;
}

// --- Mode administrateur : une tâche planifiée « Doigte » ----------------------------
// Demandé depuis Réglages › Général (une confirmation de Windows, une seule fois). La tâche lance
// Doigté à l'ouverture de session avec les droits les plus élevés ; elle remplace alors l'entrée
// « Lancer avec Windows » (clé Run), qu'on restaure si le mode est retiré.
constexpr wchar_t CLE_DOIGTE[] = L"Software\\Doigte";
constexpr wchar_t CLE_RUN[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

std::wstring echapperXml(const std::wstring& s) {
  std::wstring r;
  for (wchar_t c : s) {
    if (c == L'&') r += L"&amp;";
    else if (c == L'<') r += L"&lt;";
    else if (c == L'>') r += L"&gt;";
    else if (c == L'"') r += L"&quot;";
    else r += c;
  }
  return r;
}

std::wstring sidUtilisateur() {
  std::wstring r;
  HANDLE jeton = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &jeton)) return r;
  BYTE tampon[256];
  DWORD n = 0;
  LPWSTR texte = nullptr;
  if (GetTokenInformation(jeton, TokenUser, tampon, sizeof tampon, &n) &&
      ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(tampon)->User.Sid, &texte)) {
    r = texte;
    LocalFree(texte);
  }
  CloseHandle(jeton);
  return r;
}

std::wstring xmlTache() {
  wchar_t chemin[MAX_PATH];
  GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  std::wstring exe = chemin, dossier = exe.substr(0, exe.rfind(L'\\')), sid = sidUtilisateur();
  return L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
         L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
         L"  <RegistrationInfo><Description>Doigté : gestes au pavé tactile, aussi dans les fenêtres administrateur."
         L"</Description></RegistrationInfo>\r\n"
         L"  <Triggers><LogonTrigger><Enabled>true</Enabled><UserId>" + sid + L"</UserId><Delay>PT3S</Delay>"
         L"</LogonTrigger></Triggers>\r\n"
         L"  <Principals><Principal id=\"Utilisateur\"><UserId>" + sid + L"</UserId><LogonType>InteractiveToken"
         L"</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n"
         L"  <Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>"
         L"<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
         L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><AllowHardTerminate>true</AllowHardTerminate>"
         L"<StartWhenAvailable>false</StartWhenAvailable><AllowStartOnDemand>true</AllowStartOnDemand>"
         L"<Enabled>true</Enabled><Hidden>false</Hidden><ExecutionTimeLimit>PT0S</ExecutionTimeLimit>"
         L"<Priority>5</Priority></Settings>\r\n"
         L"  <Actions Context=\"Utilisateur\"><Exec><Command>" + echapperXml(exe) + L"</Command>"
         L"<Arguments>--demarrage --par-tache</Arguments><WorkingDirectory>" + echapperXml(dossier) + L"</WorkingDirectory>"
         L"</Exec></Actions>\r\n"
         L"</Task>\r\n";
}

bool ecrireXmlTache(const std::wstring& chemin) {
  FILE* f = nullptr;
  if (_wfopen_s(&f, chemin.c_str(), L"wb") || !f) return false;
  std::wstring x = L"\xFEFF" + xmlTache();  // UTF-16 avec marque, comme schtasks l'attend
  bool ok = fwrite(x.data(), sizeof(wchar_t), x.size(), f) == x.size();
  fclose(f);
  return ok;
}

DWORD executerEtAttendre(std::wstring ligne) {
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, ligne.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    return GetLastError() ? GetLastError() : 1;
  DWORD code = 1;
  if (WaitForSingleObject(pi.hProcess, 20000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return code;
}

DWORD lireMarque(const wchar_t* nom) {
  DWORD v = 0, t = sizeof v;
  RegGetValueW(HKEY_CURRENT_USER, CLE_DOIGTE, nom, RRF_RT_REG_DWORD, nullptr, &v, &t);
  return v;
}
void ecrireMarque(const wchar_t* nom, DWORD v) {
  RegSetKeyValueW(HKEY_CURRENT_USER, CLE_DOIGTE, nom, REG_DWORD, &v, sizeof v);
}

void arreterAgentEnCours() {  // l'agent qui tourne (normal ou administrateur), et on attend qu'il soit parti
  HWND h = FindWindowW(L"DoigteBarre", nullptr);
  if (!h) return;
  PostMessageW(h, WM_CLOSE, 0, 0);
  for (int i = 0; i < 60 && FindWindowW(L"DoigteBarre", nullptr); i++) Sleep(50);
}

std::wstring cetExe() {
  wchar_t chemin[MAX_PATH];
  GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  return chemin;
}

void ecrireEntreeRun() {  // la même entrée que « Lancer avec Windows » dans les réglages
  std::wstring ligne = L"\"" + cetExe() + L"\" --demarrage";
  RegSetKeyValueW(HKEY_CURRENT_USER, CLE_RUN, L"Doigte", REG_SZ, ligne.c_str(), DWORD((ligne.size() + 1) * sizeof(wchar_t)));
}

// Le mode est retiré (ou sa tâche a disparu) : « Lancer avec Windows » revient tel qu'il était avant.
void oublierModeAdmin() {
  if (lireMarque(L"DemarrageAvantAdmin")) ecrireEntreeRun();
  else RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_RUN, L"Doigte");
  RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_DOIGTE, L"DemarrageAvantAdmin");
  RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE_DOIGTE, L"ModeAdmin");
}

// Le Doigté qui possède cette fenêtre tourne-t-il en administrateur ? Un processus dont Windows refuse de
// dire le niveau est, vu d'un Doigté normal, plus privilégié.
bool processusEleve(HWND w) {
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  HANDLE h = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
  if (!h) return false;
  DWORD n = niveauIntegrite(h);
  CloseHandle(h);
  return n == 0 ? !estEleve() : n >= SECURITY_MANDATORY_HIGH_RID;
}

std::string decrireTache(const InfoTache& t) {
  char code[16];
  sprintf_s(code, "0x%lX", static_cast<unsigned long>(t.resultat));
  return "dernier lancement " + utf8(dateTache(t.dernier).c_str()) + " (code " + code + ")";
}

// Retour d'essai : le mode administrateur marchait pour la session en cours, mais au
// démarrage suivant Doigté tournait avec les droits normaux alors que les réglages le disaient activé.
// Tout Doigté lancé au niveau normal (entrée « Lancer avec Windows », double-clic, « Lancer Doigté ») passe
// donc la main à la tâche planifiée, qui relance Doigté en administrateur sans confirmation, et s'efface dès
// que celui-ci est là. Vrai : ce lancement-ci doit s'arrêter.
bool g_adminManque = false;  // le mode est réglé mais Doigté n'a pas pu repartir en administrateur
bool passerLaMainALaTache(bool parTache) {
  if (paquet::actif()) return false;  // pas de mode administrateur dans la version du Store
  if (!lireMarque(L"ModeAdmin")) return false;
  InfoTache t = tacheDoigte(false);
  // Les versions d'avant ce correctif retiraient l'entrée « Lancer avec Windows » : on remet le relais.
  if (t.etat == 1 && tacheLance(t, cetExe()) &&
      RegGetValueW(HKEY_CURRENT_USER, CLE_RUN, L"Doigte", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
    ecrireEntreeRun();
  if (t.etat == 0) {
    ecrire("  ! Mode administrateur : la tâche planifiée « Doigte » n'existe plus. Retour au mode normal.\n");
    oublierModeAdmin();
    return false;
  }
  if (t.etat < 0) {
    ecrire("  ! Mode administrateur : tâche planifiée illisible (0x%08lX).\n", static_cast<unsigned long>(t.erreur));
    if (!estEleve()) g_adminManque = true;
    return false;
  }
  ecrire("Mode administrateur : tâche « Doigte » présente, %s%s.\n", decrireTache(t).c_str(),
         parTache ? ", lancement par la tâche" : "");
  if (!tacheLance(t, cetExe())) {
    ecrire("  ! La tâche lance une autre copie de Doigté (%s). Revenez au mode normal puis réactivez-le depuis "
           "celle-ci.\n", utf8(t.programme.c_str()).c_str());
    if (!estEleve()) g_adminManque = true;
    return false;
  }
  if (estEleve() || parTache) {  // le bon Doigté ; ou la tâche n'a pas pu élever (compte sans droits admin)
    if (!estEleve()) g_adminManque = true;
    return false;
  }
  HWND deja = FindWindowW(L"DoigteBarre", nullptr);
  if (deja) return false;  // un Doigté tourne : le contrôle d'instance unique s'en occupe
  InfoTache l = tacheDoigte(true);
  // Même refusée (la tâche tourne déjà, lancée à l'ouverture de session), on attend le Doigté administrateur.
  for (int i = 0; i < 100; i++) {
    HWND h = FindWindowW(L"DoigteBarre", nullptr);
    if (h && processusEleve(h)) {
      ecrire("Mode administrateur : Doigté a redémarré en administrateur par la tâche planifiée ; ce lancement "
             "s'efface.\n");
      return true;
    }
    Sleep(100);
  }
  ecrire("  ! Mode administrateur : la tâche planifiée n'a pas relancé Doigté en 10 s (demande : 0x%08lX). "
         "Doigté continue avec les droits normaux.\n", static_cast<unsigned long>(l.lancement));
  g_adminManque = true;
  return false;
}

int modeAdministrateur(bool oui) {
  if (paquet::actif()) {  // règle du Store : aucune élévation
    printf("Le mode administrateur n'existe pas dans la version du Microsoft Store.\n");
    return 2;
  }
  if (!estEleve()) {
    printf("Le mode administrateur se règle depuis un programme lancé en administrateur.\n");
    return 2;
  }
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  std::wstring schtasks = L"\"" + std::wstring(sys) + L"\\schtasks.exe\"";
  if (oui) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring xml = std::wstring(tmp) + L"doigte_tache.xml";
    if (!ecrireXmlTache(xml)) return 3;
    DWORD r = executerEtAttendre(schtasks + L" /create /tn Doigte /xml \"" + xml + L"\" /f");
    DeleteFileW(xml.c_str());
    if (r) {
      printf("La tâche planifiée n'a pas pu être créée (code %lu).\n", r);
      return 4;
    }
    // L'entrée « Lancer avec Windows » reste, en relais : à l'ouverture de session, si la tâche n'a pas
    // lancé Doigté, ce Doigté-là (droits normaux) la lance, puis s'efface (passerLaMainALaTache). On note
    // si l'entrée existait avant, pour la remettre dans le même état quand le mode est retiré.
    bool avait = RegGetValueW(HKEY_CURRENT_USER, CLE_RUN, L"Doigte", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    ecrireMarque(L"DemarrageAvantAdmin", avait ? 1 : 0);
    ecrireEntreeRun();
    ecrireMarque(L"ModeAdmin", 1);
    arreterAgentEnCours();
    executerEtAttendre(schtasks + L" /run /tn Doigte");  // Doigté repart tout de suite, en administrateur
    printf("Mode administrateur activé.\n");
    return 0;
  }
  arreterAgentEnCours();
  executerEtAttendre(schtasks + L" /delete /tn Doigte /f");
  oublierModeAdmin();
  printf("Mode administrateur retiré.\n");  // la fenêtre de réglages relance Doigté au niveau normal
  return 0;
}

int quitterAgent() {
  HWND h = FindWindowW(L"DoigteBarre", nullptr);
  if (!h) {
    printf("Doigté ne tourne pas.\n");
    return 1;
  }
  PostMessageW(h, WM_CLOSE, 0, 0);
  printf("Doigté va s'arrêter.\n");
  return 0;
}

// --test-bulle : la planche bulles.png (chaque bulle en clair et en sombre), puis une démonstration
// réelle près du pointeur, qui doit s'effacer seule en fondu.
int testerBulle() {
  using namespace Gdiplus;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  WNDCLASSW wc{};
  wc.lpfnWndProc = procedure;  // les minuteurs de la bulle passent par la procédure habituelle
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteTestBulle";
  RegisterClassW(&wc);
  g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
  auto plan = [](Action a, const char* v = "") { Plan p; p.a = a; p.valeur = v; return p; };
  const Plan plans[] = {plan(AGRANDIR), plan(RESTAURER), plan(REDUIRE), plan(GAUCHE), plan(DROITE), plan(F11),
                        plan(SORTIR_F11), plan(FERMER), plan(FERMER_ONGLET), plan(FORCER), plan(OUVRIR), plan(TOUCHES, "Ctrl+Maj+T"),
                        plan(LANCER), plan(RIEN)};
  std::vector<std::pair<std::vector<BYTE>, SIZE>> captures;
  g_capturesBulle = &captures;
  double avant = g_msPointeur;
  for (int clair : {1, 0}) {
    g_themeForce = clair;
    for (const Plan& p : plans) dessinerBulle(lookBulle(p));
  }
  double msParBulle = (g_msPointeur - avant) / (2.0 * std::size(plans));
  g_capturesBulle = nullptr;
  g_themeForce = -1;
  ShowWindow(g_bulle, SW_HIDE);

  int colW = 0, ligH = 0;
  for (auto& c : captures) colW = std::max(colW, int(c.second.cx)), ligH = std::max(ligH, int(c.second.cy));
  const int n = int(std::size(plans)), W = 2 * colW + 48, H = n * ligH + 32;
  Bitmap planche(W, H, PixelFormat32bppARGB);
  {
    Graphics g(&planche);
    SolidBrush clair(Color(255, 245, 246, 247)), sombre(Color(255, 15, 17, 21));
    g.FillRectangle(&clair, 0, 0, W / 2, H);
    g.FillRectangle(&sombre, W / 2, 0, W - W / 2, H);
    for (int i = 0; i < 2 * n; i++) {
      auto& c = captures[size_t(i)];
      Bitmap b(c.second.cx, c.second.cy, c.second.cx * 4, PixelFormat32bppPARGB, c.first.data());
      g.DrawImage(&b, (i < n ? 16 : W / 2 + 8), 16 + (i % n) * ligH);
    }
  }
  wchar_t chemin[MAX_PATH];
  GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  if (wchar_t* s = wcsrchr(chemin, L'\\')) wcscpy_s(s + 1, MAX_PATH - (s + 1 - chemin), L"bulles.png");
  CLSID png = clsidPng();
  bool ok = planche.Save(chemin, &png, nullptr) == Ok;
  printf("Planche : %s %s (%.2f ms par bulle dessinée)\n", utf8(chemin).c_str(), ok ? "écrite" : "ÉCHEC", msParBulle);

  // Démonstration : pendant le geste (la bulle suit le plan), puis relâchement, tenue et fondu.
  auto pomper = [](int ms) {
    double t = maintenantMs();
    MSG m;
    while (maintenantMs() - t < ms) {
      while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
      Sleep(5);
    }
  };
  printf("Démonstration près de votre pointeur : Réduire, puis Agrandir, relâché, puis fondu…\n");
  montrerBulle(plan(REDUIRE), false);
  pomper(500);
  bool visible = g_bulleVisible && g_bulleAlpha == 255;
  montrerBulle(plan(AGRANDIR), false);
  pomper(300);
  montrerBulle(plan(AGRANDIR), true);
  double t0 = maintenantMs();
  while (g_bulleVisible && maintenantMs() - t0 < 3000) pomper(10);
  double duree = maintenantMs() - t0;
  bool efface = !g_bulleVisible;
  printf("Bulle visible pendant le geste : %s ; effacée seule %.0f ms après le relâchement (tenue %u ms + fondu %u ms) : %s\n",
         visible ? "oui" : "NON", duree, BULLE_TENUE_MS, BULLE_FONDU_MS, efface && duree < BULLE_TENUE_MS + BULLE_FONDU_MS + 200 ? "RÉUSSI" : "ÉCHEC");
  bool reussi = ok && visible && efface && duree < BULLE_TENUE_MS + BULLE_FONDU_MS + 200;
  DestroyWindow(g_hwnd);
  g_hwnd = nullptr;
  return reussi ? 0 : 1;
}

// --test-barre : pour chaque élément de la barre des tâches, les fenêtres que pincer fermerait. Rien
// n'est fermé. Réussi si : aucun élément ne vise la barre elle-même, chaque bouton d'application ouverte
// vise au moins une fenêtre de son application, et Démarrer, l'horloge, etc. ne visent rien.
int testerBarre() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                   reinterpret_cast<void**>(&g_uia));
  HWND tb = FindWindowW(L"Shell_TrayWnd", nullptr);
  if (!g_uia || !tb) return 1;
  RECT rb{};
  GetWindowRect(tb, &rb);
  // Barre masquée automatiquement : le pointeur va un instant au bord pour la faire
  // apparaître, puis revient où il était.
  POINT avant{};
  GetCursorPos(&avant);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(tb, MONITOR_DEFAULTTOPRIMARY), &mi);
  LONG visible = std::min(rb.bottom, mi.rcMonitor.bottom) - std::max(rb.top, mi.rcMonitor.top);
  if (visible < (rb.bottom - rb.top) / 2) {
    SetCursorPos((rb.left + rb.right) / 2, mi.rcMonitor.bottom - 1);
    Sleep(900);
    GetWindowRect(tb, &rb);
    printf("Barre masquée automatiquement : affichée pour le test (%ld→%ld).\n", rb.top, rb.bottom);
  }
  std::vector<IUIAutomationElement*> vus;
  for (LONG x = rb.left + 8; x < rb.right; x += 16) {
    IUIAutomationElement* e = nullptr;
    if (FAILED(g_uia->ElementFromPoint(POINT{x, (rb.top + rb.bottom) / 2}, &e)) || !e) continue;
    bool deja = false;
    for (auto* v : vus) {
      BOOL meme = FALSE;
      g_uia->CompareElements(v, e, &meme);
      deja |= meme != FALSE;
    }
    if (deja) e->Release();
    else vus.push_back(e);
  }
  SetCursorPos(avant.x, avant.y);
  int erreurs = 0, applis = 0, ouvertes = 0;
  for (auto* e : vus) {
    BSTR b = nullptr;
    e->get_CurrentName(&b);
    std::string nom = utf8(b);
    SysFreeString(b);
    if (nom.empty()) continue;
    for (char& ch : nom)
      if (ch == '\n' || ch == '\r') ch = ' ';
    bool appli = false;
    std::string par;
    double t0 = maintenantMs();
    std::vector<HWND> fs = fenetresDuBouton(e, nom, &appli, &par);
    double ms = maintenantMs() - t0;
    // Un bouton « en cours d'exécution » : son nom le dit (« 1 fenêtre en cours d'exécution », « running window »).
    bool ouverte = nom.find(" - ") != std::string::npos;
    applis += appli;
    ouvertes += appli && ouverte;
    std::string verdict = "ok";
    for (HWND w : fs) {
      wchar_t cl[64]{};
      GetClassNameW(w, cl, 64);
      if (!wcscmp(cl, L"Shell_TrayWnd") || !wcscmp(cl, L"Shell_SecondaryTrayWnd")) verdict = "ERREUR : vise la barre";
    }
    if (!appli && !fs.empty()) verdict = "ERREUR : pas une application, mais vise une fenêtre";
    if (appli && ouverte && fs.empty()) verdict = "ERREUR : application ouverte, aucune fenêtre trouvée";
    erreurs += verdict != "ok";
    printf("  %-46.46s | %s | %zu fenêtre(s)%s%s | %.1f ms | %s\n", nom.c_str(), appli ? "appli" : "autre", fs.size(),
           par.empty() ? "" : " par ", par.c_str(), ms, verdict.c_str());
    for (HWND w : fs) {
      wchar_t t[96]{};
      GetWindowTextW(w, t, 96);
      std::string x;
      printf("      → %s · « %s »%s%s\n", nomExe(w).c_str(), utf8(t).c_str(), IsIconic(w) ? " (réduite)" : "",
             fenetreInaccessible(w, &x) ? " (administrateur : hors de portée, Doigté le dira)" : "");
    }
    if (verdict != "ok") {
      BSTR id = nullptr;
      e->get_CurrentAutomationId(&id);
      printf("      identifiant du bouton : %s\n", utf8(id).c_str());
      SysFreeString(id);
    }
    e->Release();
  }
  // Pincer hors d'un bouton (zone vide) : plus jamais la fermeture de la barre, donc plus la fenêtre d'arrêt.
  std::vector<Regle> rs;
  std::string err;
  lireRegles(R"({"version":1,"regles":[{"nom":"t","contexte":{"zone":"barre des tâches"},"geste":{"doigts":2,"mouvement":"pincer"},"action":{"type":"fermer"}},
    {"nom":"t2","contexte":{"zone":"barre des tâches"},"geste":{"doigts":2,"mouvement":"pincer-2e-cran"},"action":{"type":"forcer-fermeture"}}]})",
             rs, err);
  g_regles = rs;
  g_reglesChargees = true;
  Contexte vide;
  vide.zone = "barre des tâches";
  vide.exe = "explorer.exe";
  Plan p1 = planifier(Geste::Pincer, vide, 2), p2 = planifier(Geste::PincerFort, vide, 2);
  bool videOk = p1.a == RIEN && p2.a == RIEN;
  printf("Zone vide de la barre : pincer → %s ; double pincement → %s : %s\n", p1.quoi.c_str(), p2.quoi.c_str(),
         videOk ? "rien, comme voulu" : "ERREUR");
  erreurs += !videOk;
  if (!applis) {  // barre illisible (masquée, ou une fenêtre administrateur devant) : le test n'a rien vérifié
    printf("Aucun bouton d'application lu dans la barre des tâches : test non concluant.\n");
    erreurs++;
  }
  printf("%d applications dans la barre, dont %d ouvertes ; %d erreur(s) : %s\n", applis, ouvertes, erreurs,
         erreurs ? "ÉCHEC" : "RÉUSSI");
  return erreurs ? 1 : 0;
}

// --test-lancer : le chemin qu'emprunte Doigté en administrateur pour ouvrir un programme au niveau normal
// (par le bureau de Windows), forcé ici depuis un processus normal. Ouvre le Bloc-notes, vérifie son niveau
// de droits, puis le referme.
std::vector<DWORD> pidsDe(const wchar_t* exe) {
  std::vector<DWORD> r;
  HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  PROCESSENTRY32W e{sizeof e};
  for (BOOL ok = Process32FirstW(s, &e); ok; ok = Process32NextW(s, &e))
    if (!_wcsicmp(e.szExeFile, exe)) r.push_back(e.th32ProcessID);
  CloseHandle(s);
  return r;
}
int testerLancer() {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  std::vector<DWORD> avant = pidsDe(L"notepad.exe");
  double t0 = maintenantMs();
  bool demande = lancerCommeUtilisateur(L"notepad.exe", L"", L"", true);
  DWORD nouveau = 0;
  while (!nouveau && maintenantMs() - t0 < 6000) {
    Sleep(100);
    for (DWORD p : pidsDe(L"notepad.exe"))
      if (std::find(avant.begin(), avant.end(), p) == avant.end()) nouveau = p;
  }
  DWORD niveau = 0;
  if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, nouveau)) {
    niveau = niveauIntegrite(h);
    Sleep(800);
    TerminateProcess(h, 0);  // le Bloc-notes vide ouvert par ce test
    CloseHandle(h);
  }
  bool ok = demande && nouveau && niveau == SECURITY_MANDATORY_MEDIUM_RID;
  printf("Lancement par le bureau : demande %s, Bloc-notes %s (processus %lu, niveau 0x%lX) en %.0f ms : %s\n",
         demande ? "acceptée" : "REFUSÉE", nouveau ? "ouvert" : "NON ouvert", nouveau, niveau, maintenantMs() - t0,
         ok ? "RÉUSSI" : "ÉCHEC");
  return ok ? 0 : 1;
}

// --test-avis : le niveau de droits de Doigté, les fenêtres administrateur ouvertes en ce moment, la bulle
// d'avertissement (montrée puis effacée seule), et le lancement « au niveau normal » par le bureau.
int testerAvis() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  DWORD moi = niveauIntegrite(GetCurrentProcess());
  printf("Doigté : niveau 0x%lX (%s)\n", moi, estEleve() ? "administrateur" : "normal");
  struct Ctx { int n = 0; } ctx;
  EnumWindows([](HWND w, LPARAM l) -> BOOL {
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) || GetWindowTextLengthW(w) == 0) return TRUE;
    std::string exe;
    if (fenetreInaccessible(w, &exe)) {
      wchar_t t[96]{};
      GetWindowTextW(w, t, 96);
      printf("  hors de portée : %s · « %s »\n", exe.c_str(), utf8(t).c_str());
      reinterpret_cast<Ctx*>(l)->n++;
    }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&ctx));
  printf("%d fenêtre(s) administrateur ouverte(s).\n", ctx.n);

  WNDCLASSW wc{};
  wc.lpfnWndProc = procedure;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteTestAvis";
  RegisterClassW(&wc);
  g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
  auto pomper = [](int ms) {
    double t = maintenantMs();
    MSG m;
    while (maintenantMs() - t < ms) {
      while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
      Sleep(5);
    }
  };
  montrerAvis("alerte", "Fenêtre admin : gestes inactifs");
  pomper(400);
  bool visible = g_bulleVisible && g_bulleAlpha == 255;
  double t0 = maintenantMs();
  while (g_bulleVisible && maintenantMs() - t0 < 5000) pomper(10);
  double duree = maintenantMs() - t0 + 400;
  bool efface = !g_bulleVisible;
  printf("Bulle d'avertissement : visible %s, effacée seule après %.0f ms : %s\n", visible ? "oui" : "NON", duree,
         visible && efface ? "RÉUSSI" : "ÉCHEC");
  DestroyWindow(g_hwnd);
  g_hwnd = nullptr;
  return visible && efface ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  SetConsoleOutputCP(CP_UTF8);
  setvbuf(stdout, nullptr, _IONBF, 0);  // affichage immédiat, même redirigé vers un fichier
  Gdiplus::GdiplusStartupInput gdipEntree;
  ULONG_PTR gdip = 0;
  Gdiplus::GdiplusStartup(&gdip, &gdipEntree, nullptr);
  preparerPointeur();  // avant tout : rétablit la flèche si la session précédente a planté pointeur changé
  bool auDemarrage = false;  // lancé par Windows à l'ouverture de session : pas de bulle de bienvenue
  bool parTache = false;     // lancé par la tâche planifiée du mode administrateur
  if (AGENT) {
    // Pas de console : ce qui s'affichait va dans doigte_agent.log, recommencé au-delà de 1 Mo.
    std::wstring log = fichierDonnees(L"doigte_agent.log");
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (GetFileAttributesExW(log.c_str(), GetFileExInfoStandard, &a) && (a.nFileSizeHigh || a.nFileSizeLow > 1000000))
      DeleteFileW(log.c_str());
    // Ouvert en écriture PARTAGÉE : un second lancement doit pouvoir y écrire qu'il s'efface. Rediriger
    // stdout (freopen) échouait sur le fichier tenu par le premier agent, et l'arrêtait net (0xC0000409).
    g_sortie = _wfsopen(log.c_str(), L"a", _SH_DENYNO);
    if (g_sortie) setvbuf(g_sortie, nullptr, _IONBF, 0);
    g_opt.agir = true;  // l'agent agit : la simulation reste l'affaire du prototype de console
  }
  for (int i = 1; i < argc; i++) {
    // Outils de compilation (build.ps1) : avant tout le reste, sans toucher au pavé ni au pointeur.
    if (!strcmp(argv[i], "--icones-js") && i + 1 < argc) {
      wchar_t f[MAX_PATH];
      MultiByteToWideChar(CP_ACP, 0, argv[i + 1], -1, f, MAX_PATH);
      return ecrireFichierTexte(f, iconesEnJs()) ? 0 : 1;
    }
    if (!strcmp(argv[i], "--images-store") && i + 1 < argc) {
      wchar_t d[MAX_PATH];
      MultiByteToWideChar(CP_ACP, 0, argv[i + 1], -1, d, MAX_PATH);
      return exporterImagesStore(d);
    }
    if (!strcmp(argv[i], "--exporter-icones") && i + 1 < argc) {
      wchar_t d[MAX_PATH];
      MultiByteToWideChar(CP_ACP, 0, argv[i + 1], -1, d, MAX_PATH);
      return exporterIcones(d);
    }
    if (!strcmp(argv[i], "--agir")) g_opt.agir = true;
    else if (!strcmp(argv[i], "--quitter")) return quitterAgent();
    else if (!strcmp(argv[i], "--mode-admin") && i + 1 < argc) return modeAdministrateur(!strcmp(argv[i + 1], "oui"));
    else if (!strcmp(argv[i], "--xml-tache") && i + 1 < argc) return ecrireXmlTache(large(argv[i + 1])) ? 0 : 1;
    else if (!strcmp(argv[i], "--etat-tache")) {  // diagnostic, en lecture seule : la tâche du mode administrateur
      CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
      std::wstring nom = i + 1 < argc ? large(argv[i + 1]) : L"Doigte";
      InfoTache t = tacheDoigte(false, nom.c_str());
      printf("Tâche %s : %s\n", utf8(nom.c_str()).c_str(), t.etat == 1 ? "présente" : t.etat == 0 ? "absente" : "illisible");
      if (t.etat == 1)
        printf("  %s\n  lance : %s %s%s\n", decrireTache(t).c_str(), utf8(t.programme.c_str()).c_str(),
               utf8(t.arguments.c_str()).c_str(), tacheLance(t, cetExe()) ? " (cet exécutable)" : "");
      else printf("  0x%08lX\n", static_cast<unsigned long>(t.erreur));
      printf("Marque ModeAdmin : %lu ; Doigté ici : %s\n", lireMarque(L"ModeAdmin"), estEleve() ? "administrateur" : "normal");
      return t.etat == 1 ? 0 : 1;
    }
    else if (!strcmp(argv[i], "--test-sans-echec")) return testerSansEchec();
    else if (!strcmp(argv[i], "--test-macro")) return testerMacro();
    else if (!strcmp(argv[i], "--test-toucher")) return testerToucher();
    else if (!strcmp(argv[i], "--test-ancrages")) return testerAncrages();
    else if (!strcmp(argv[i], "--test-bloquants")) return testerBloquants();
    else if (!strcmp(argv[i], "--verifier-signature") && i + 3 < argc) return verifierSignatureFichier(argv[i + 1], argv[i + 2], argv[i + 3]);
    else if (!strcmp(argv[i], "--test-avis")) return testerAvis();
    else if (!strcmp(argv[i], "--test-barre")) return testerBarre();
    else if (!strcmp(argv[i], "--test-lancer")) return testerLancer();
    else if (!strcmp(argv[i], "--demarrage")) auDemarrage = true;
    else if (!strcmp(argv[i], "--par-tache")) parTache = true;
    else if (!strcmp(argv[i], "--conso-intervalle") && i + 1 < argc) g_intervalleConsoMs = UINT(atoi(argv[++i]));
    else if (!strcmp(argv[i], "--demarrage-auto") && i + 1 < argc) return demarrageAuto(!strcmp(argv[i + 1], "oui"));
    else if (!strcmp(argv[i], "--sans-pointeur")) g_opt.sansPointeur = true;
    else if (!strcmp(argv[i], "--fenetre-cible")) return fenetreCible();
    else if (!strcmp(argv[i], "--rejouer-trace") && i + 1 < argc) return rejouerTrace(argv[i + 1]);
    else if (!strcmp(argv[i], "--relance-forcer") && i + 1 < argc) g_relanceForcer = atof(argv[++i]);
    else if (!strcmp(argv[i], "--test-pointeurs")) {
      SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
      return testerPointeurs();
    }
    else if (!strcmp(argv[i], "--brut")) g_opt.brut = true;
    else if (!strcmp(argv[i], "--repli")) g_opt.repli = true;
    else if (!strcmp(argv[i], "--test-bouclier")) g_opt.testBouclier = true;
    else if (!strcmp(argv[i], "--sonde-barre")) {
      CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
      CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                       reinterpret_cast<void**>(&g_uia));
      sonderBarre();
      return 0;
    } else if (!strcmp(argv[i], "--test-bulle")) {
      return testerBulle();
    } else if (!strcmp(argv[i], "--test-regles")) {
      return testerRegles();
    } else if (!strcmp(argv[i], "--sonde-onglet") && i + 2 < argc) {
      // --sonde-onglet x y [fermer] : ce que pincer ferait à cet endroit de l'écran ; « fermer » le fait vraiment, sur un onglet seulement.
      SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
      CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
      CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                       reinterpret_cast<void**>(&g_uia));
      POINT avant{};
      GetCursorPos(&avant);
      SetCursorPos(atoi(argv[i + 1]), atoi(argv[i + 2]));
      Sleep(400);  // le survol fait apparaître le bouton Fermer de l'onglet, comme avec un vrai pointeur
      resoudreContexte().liberer();  // le premier appel ouvre UI Automation : mesuré à part
      double t0 = maintenantMs();
      Contexte c = resoudreContexte();
      double ms = maintenantMs() - t0;
      g_opt.agir = i + 3 < argc && !strcmp(argv[i + 3], "fermer") && planifier(Geste::Pincer, c, 2).a == FERMER_ONGLET;  // jamais une fenêtre entière
      printf("%s · %s · hit %lld · onglet : %s · contexte en %.1f ms\n", c.exe.c_str(), c.zone.c_str(), (long long)c.hit,
             c.onglet ? "oui" : "non", ms);
      printf("pincer → %s\n", planifier(Geste::Pincer, c, 2).quoi.c_str());
      if (g_opt.agir) {  // un pincement entier, trame par trame, comme le pavé l'enverrait
        g_reglages.affichage = "aucun";
        g_crochetPret = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        CreateThread(nullptr, 0, filCrochet, nullptr, 0, &g_filCrochet);
        WaitForSingleObject(g_crochetPret, 2000);
        auto trame = [](double ecart) {
          std::vector<Contact> t;
          if (ecart > 0) t = {{1, 0.5 - ecart / 2, 0.3}, {2, 0.5 + ecart / 2, 0.3}};
          surTrame(t);
          Sleep(15);
        };
        trame(0.40), trame(0.40);
        bool avantPincer = g_bouclierPose;
        for (double e = 0.36; e > 0.16; e -= 0.04) trame(e);
        Sleep(60);
        bool pendant = g_bouclierPose;
        INPUT m{};
        m.type = INPUT_MOUSE;
        m.mi.dwFlags = MOUSEEVENTF_WHEEL;
        m.mi.mouseData = WHEEL_DELTA;
        LONG b0 = g_molBloquee;
        SendInput(1, &m, sizeof m);
        Sleep(60);
        LONG bloquee = g_molBloquee - b0;
        trame(0);
        Sleep(120);
        bouclier(false);
        Sleep(60);
        printf("bouclier : %s doigts posés, %s en pinçant, molette bloquée %ld, %s à la fin\n", avantPincer ? "posé" : "absent",
               pendant ? "posé" : "ABSENT", bloquee, g_bouclierPose ? "ENCORE POSÉ" : "retiré");
      }
      Sleep(150);
      SetCursorPos(avant.x, avant.y);
      c.liberer();
      return 0;
    } else if (!strcmp(argv[i], "--test-echelle")) {
      SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
      return testerEchelle();
    } else if (!strcmp(argv[i], "--sonde") && i + 1 < argc) {
      SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
      for (int k = i + 1; k < argc; k++) sonder(argv[k]);
      return 0;
    }
    else {
      printf("DoigteProto / DoigteAgent [--agir] [--brut] [--repli] [--sans-pointeur]\n"
             "  --quitter  arrête le Doigté en cours (agent ou prototype)\n"
             "  --demarrage-auto oui|non  lance (ou plus) cet exécutable à l'ouverture de session\n"
             "  --agir   exécute les actions (sinon : simulation, aucune fenêtre modifiée)\n"
             "  --sans-pointeur  ne remplace jamais la flèche pendant les gestes\n"
             "  --relance-forcer 0.06  de combien (en largeurs de pavé) desserrer puis resserrer pour le 2e cran\n"
             "  --test-pointeurs dessine la planche pointeurs.png puis montre les 12 pointeurs pendant 5 s\n"
             "  --brut   affiche chaque trame de contacts\n"
             "  --repli  traite aussi la bande haute de 32 px comme une barre de titre\n"
             "  --test-bouclier  vérifie que le hook répond même si le fil principal est figé\n"
             "  --test-bulle     dessine bulles.png (bulle d'action, clair et sombre) puis la montre près du pointeur\n"
             "  --test-regles    vérifie que regles.json refait les gestes du MVP, la priorité et les erreurs\n"
             "  --test-echelle   vérifie glisser haut/bas et la détection du plein écran sur une fenêtre de test\n"
             "  --sonde-onglet x y [fermer]  dit si un onglet est vu à ce point de l'écran ; « fermer » ferme cet onglet\n"
             "  --sonde appli.exe  montre où le prototype voit une barre de titre dans cette application\n"
             "  --rejouer-trace trace_pincements.csv  dit ce que la règle actuelle fait de chaque pincement enregistré\n");
      return 0;
    }
  }

  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
    CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                     reinterpret_cast<void**>(&g_uia));
  g_fil = GetCurrentThreadId();
  g_tLancement = maintenantMs();
  g_fini = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  SetConsoleCtrlHandler(surCtrl, TRUE);

  g_filEcriture = std::thread(boucleEcriture);
  g_crochetPret = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE fc = CreateThread(nullptr, 0, filCrochet, nullptr, 0, &g_filCrochet);
  if (fc) {
    SetThreadPriority(fc, THREAD_PRIORITY_TIME_CRITICAL);  // le hook doit répondre en premier
    WaitForSingleObject(g_crochetPret, 2000);
  }

  ecrire("%s · Doigté · %s\n%s\n", horodatage().c_str(), AGENT ? "agent" : "prototype phase 0", g_opt.agir
             ? "Mode : ACTION. Les gestes modifient vraiment les fenêtres ; pincer, marquer une pause et serrer encore force la fermeture."
             : "Mode : simulation. Aucune fenêtre n'est modifiée ; relancez avec --agir pour exécuter.");

  if (g_opt.testBouclier) {
    // Reproduit le gel : fil principal bloqué 3 s (comme une console qui n'avance plus)
    // pendant qu'un autre fil envoie 30 événements de molette. Le bouclier les bloque : rien ne défile.
    bouclier(true);
    Sleep(200);
    std::vector<double> lat;
    std::thread envoi([&] {
      for (int i = 0; i < 30; i++) {
        long avant = g_molVue;
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        in.mi.mouseData = DWORD(-WHEEL_DELTA);
        double t0 = maintenantMs();
        SendInput(1, &in, sizeof in);
        while (g_molVue == avant && maintenantMs() - t0 < 1500) Sleep(0);
        lat.push_back(maintenantMs() - t0);
        Sleep(20);
      }
    });
    Sleep(3000);  // fil principal « figé »
    envoi.join();
    bouclier(false);
    Sleep(100);
    double maxi = *std::max_element(lat.begin(), lat.end()), somme = 0;
    for (double x : lat) somme += x;
    ecrire("Test du bouclier, fil principal figé 3 s : %ld/30 événements vus, %ld bloqués, délai moyen %.2f ms, "
           "maximum %.2f ms : %s\n",
           long(g_molVue), long(g_molBloquee), somme / lat.size(), maxi,
           (g_molBloquee == 30 && maxi < 16) ? "RÉUSSI" : "ÉCHEC");
    if (fc) PostThreadMessageW(g_filCrochet, WM_QUIT, 0, 0);
    arreterEcriture();
    return (g_molBloquee == 30 && maxi < 16) ? 0 : 1;
  }

  // Installé par le Store, Windows lance Doigté à l'ouverture de session sans « --demarrage » : la tâche du
  // paquet ne passe pas d'arguments, c'est le type d'activation qui le dit.
  if (AGENT && !auDemarrage && paquet::lanceParDemarrage()) auDemarrage = true;
  if (AGENT && passerLaMainALaTache(parTache)) {
    if (fc) PostThreadMessageW(g_filCrochet, WM_QUIT, 0, 0);
    arreterEcriture();
    return 0;
  }

  bool instance = prendreInstance();
  if (!instance && AGENT && estEleve()) {
    // Un Doigté au niveau normal tourne déjà (lancé avant que la tâche ne parte, ou par un double-clic) :
    // celui-ci, administrateur, prend la suite. L'inverse n'arrive pas : le normal passe la main ou s'efface.
    HWND autre = FindWindowW(L"DoigteBarre", nullptr);
    if (autre && !processusEleve(autre)) {
      if (g_instance) CloseHandle(g_instance), g_instance = nullptr;
      arreterAgentEnCours();
      for (int i = 0; i < 60 && !instance; i++) {
        instance = prendreInstance();
        if (!instance) {
          if (g_instance) CloseHandle(g_instance), g_instance = nullptr;
          Sleep(50);
        }
      }
      if (instance) ecrire("Un Doigté au niveau normal tournait : celui-ci, en administrateur, prend la suite.\n");
    }
  }
  if (!instance) {
    ecrire("Doigté tourne déjà (agent ou prototype) : un seul à la fois. « --quitter » arrête celui qui tourne.\n");
    // Ouvert à la main (menu Démarrer, double-clic) alors qu'il tourne déjà : on montre ses réglages plutôt
    // que de ne rien faire.
    if (AGENT && !auDemarrage && !parTache)
      lancerDoigte(dossierExe() + L"\\DoigteReglages.exe", L"", dossierExe());
    if (fc) PostThreadMessageW(g_filCrochet, WM_QUIT, 0, 0);
    arreterEcriture();
    return 0;
  }

  WNDCLASSW wc{};
  wc.lpfnWndProc = procedure;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DoigteProto";
  RegisterClassW(&wc);
  g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);

  RAWINPUTDEVICE rid{PAGE_NUMERISEUR, U_PAVE, RIDEV_INPUTSINK | RIDEV_DEVNOTIFY, g_hwnd};
  if (!g_hwnd || !RegisterRawInputDevices(&rid, 1, sizeof rid)) {
    ecrire("Échec de l'abonnement au pavé tactile (erreur %lu).\n", GetLastError());
    if (fc) PostThreadMessageW(g_filCrochet, WM_QUIT, 0, 0);
    arreterEcriture();
    return 1;
  }
  // Test bloquant n° 1 : la fenêtre « message-only » ne reçoit pas les annonces générales ; on s'abonne à la veille
  // (moderne comprise) et à l'état de l'écran.
  RegisterSuspendResumeNotification(g_hwnd, DEVICE_NOTIFY_WINDOW_HANDLE);
  RegisterPowerSettingNotification(g_hwnd, &ETAT_ECRAN, DEVICE_NOTIFY_WINDOW_HANDLE);

  UINT nb = 0;
  GetRawInputDeviceList(nullptr, &nb, sizeof(RAWINPUTDEVICELIST));
  std::vector<RAWINPUTDEVICELIST> liste(nb);
  if (nb) GetRawInputDeviceList(liste.data(), &nb, sizeof(RAWINPUTDEVICELIST));
  int trouves = 0;
  for (auto& d : liste)
    if (d.dwType == RIM_TYPEHID && pave(d.hDevice)) trouves++;
  if (!trouves) ecrire("  ! Aucun pavé tactile de précision trouvé. Le prototype attend qu'un pavé soit branché.\n");

  ouvrirJournal();
  demarrerBarre();
  appliquerChangementPave();  // un changement vu au lancement attendait l'icône
  // Une fenêtre déplacée ou redimensionnée (par n'importe quel moyen) : pas de geste pendant ce temps.
  SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr, surDeplacementFenetre, 0, 0, WINEVENT_OUTOFCONTEXT);
  chargerRegles(true);  // crée regles.json avec les gestes du MVP s'il manque
  if (AGENT && !maj::source().empty()) {
    // Mises à jour : 30 s après le lancement (pour ne pas peser sur l'ouverture de session), puis toutes les
    // 6 heures, et au plus une fois par 20 heures. Rien n'est installé ici : l'icône propose, l'installeur demande.
    std::thread([] {
      Sleep(30000);
      for (;;) {
        long long m = maj::minutesDepuis();
        if (m < 0 || m >= 20 * 60) {
          CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
          std::string avant = maj::disponible();
          maj::Info r = maj::chercher();
          maj::noter(r);
          CoUninitialize();
          if (!r.ok) ecrire("Mises à jour : vérification impossible, %s.\n", r.erreur.c_str());
          else if (!r.nouvelle) ecrire("Mises à jour : Doigté %s est à jour.\n", DOIGTE_VERSION_A);
          else if (maj::automatique()) {
            // Option « Installer automatiquement » : la tâche « Doigte-MiseAJour » (créée par l'installeur) installe la
            // version vérifiée sans invite. On attend 2 minutes sans clavier ni pavé, pour ne pas couper un geste.
            ecrire("Mises à jour : la version %s est disponible, installée dès 2 minutes d'inactivité.\n", r.version.c_str());
            for (int i = 0; i < 360; i++) {  // au plus 6 heures, puis on réessaiera au tour suivant
              LASTINPUTINFO li{sizeof li};
              if (GetLastInputInfo(&li) && GetTickCount() - li.dwTime >= 120000) break;
              Sleep(60000);
            }
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            InfoTache t = tacheDoigte(true, L"Doigte-MiseAJour");
            CoUninitialize();
            if (t.etat == 1 && SUCCEEDED(t.lancement)) ecrire("Mises à jour : installation de la version %s lancée.\n", r.version.c_str());
            else {
              ecrire("Mises à jour : la tâche Doigte-MiseAJour manque (Doigté pas installé par son installeur) : version %s proposée.\n", r.version.c_str());
              if (r.version != avant) annoncerEtat("Doigté " + r.version + " est disponible : Général › Mises à jour.", "", "importer", 0, false);
            }
          } else {
            ecrire("Mises à jour : la version %s est disponible (menu de l'icône).\n", r.version.c_str());
            if (r.version != avant)  // une fois par version : un toast si la fenêtre de réglages est ouverte
              annoncerEtat("Doigté " + r.version + " est disponible : Général › Mises à jour.", "", "importer", 0, false);
          }
        }
        Sleep(6 * 3600 * 1000);
      }
    }).detach();
  }
  if (AGENT) {
    chargerSurete();  // mode sans échec gardé, ou 3 plantages en 10 minutes
    if (pauseJusquAuRedemarrage()) mettreEnPause(true, 0, true);  // la pause tient jusqu'au redémarrage de Windows
  }
  demarrerConso();
  ecrire(estEleve() ? "Droits : administrateur. Les gestes agissent aussi sur les fenêtres administrateur.\n"
                    : "Droits : normaux. Les fenêtres lancées en administrateur restent hors de portée (bulle ambre).\n");
  HWINEVENTHOOK crochetPremierPlan = estEleve() ? nullptr
      : SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, surPremierPlan, 0, 0,
                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  if (AGENT && g_adminManque)  // le dire tout de suite, pas seulement dans les réglages
    montrerAvis("alerte", "Mode admin indisponible : droits normaux");
  else if (AGENT && !auDemarrage)  // fenêtre de réglages ouverte : elle annonce elle-même (mode administrateur…)
    annoncerEtat("", "Doigté est actif", "coche", 0, true);
  ecrire(AGENT ? "Agent prêt. Icône près de l'horloge ; Ctrl+Alt+Échap pour la pause.\n\n"
               : "Posez deux doigts sur le pavé. Ctrl+C pour quitter ; Ctrl+Alt+Échap pour la pause.\n\n");
  // Premier lancement : l'accueil de 60 secondes, proposé une seule fois. La fenêtre de réglages note
  // « AccueilVu » quand il est terminé ou passé ; il reste ensuite dans le menu de l'icône et dans Général.
  std::wstring fenetreReglages = dossierExe() + L"\\DoigteReglages.exe";
  if (AGENT && !lireMarque(L"AccueilVu") && !lireMarque(L"AccueilPropose") &&
      GetFileAttributesW(fenetreReglages.c_str()) != INVALID_FILE_ATTRIBUTES) {
    ecrireMarque(L"AccueilPropose", 1);
    lancerDoigte(fenetreReglages, L"--accueil", dossierExe());
    ecrire("Premier lancement : l'accueil de 60 secondes s'ouvre dans la fenêtre de réglages.\n\n");
  }

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  if (g_enr) finirEnregistrement();  // un enregistrement de macro en cours : ses hooks s'arrêtent avec Doigté
  if (crochetPremierPlan) UnhookWinEvent(crochetPremierPlan);
  arreterBarre();
  retablirPointeur();  // Ctrl+C, fermeture de la fenêtre : la flèche de l'utilisateur revient toujours
  if (fc) {  // retire le hook et arrête son fil
    PostThreadMessageW(g_filCrochet, WM_QUIT, 0, 0);
    WaitForSingleObject(fc, 1000);
    CloseHandle(fc);
  }
  ecrireFinDeSession(nullptr);
  if (g_journal) fclose(g_journal);
  if (g_trace) fclose(g_trace);
  if (g_conso) fclose(g_conso);
  if (g_fini) SetEvent(g_fini);
  if (g_uia) g_uia->Release();
  if (g_instance) ReleaseMutex(g_instance), CloseHandle(g_instance);
  CoUninitialize();
  return 0;
}
