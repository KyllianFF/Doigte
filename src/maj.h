// Doigté : les mises à jour (phase Bêta), partagées par l'agent (vérification quotidienne) et la fenêtre de
// réglages (« Rechercher », « Installer la mise à jour »).
//
// Une source de mises à jour est un petit fichier JSON (maj.json, joint à chaque release GitHub) :
//   { "version": "0.1.1", "installeur": "https://…/DoigteInstallation.exe", "sha256": "…64 chiffres…",
//     "signature": "…base64…", "notes": "Ce qui change, en une phrase." }
// L'installeur téléchargé est vérifié avant d'être ouvert :
//   - son empreinte SHA-256 doit être celle du fichier JSON ;
//   - sa signature (RSA, SHA-256, PKCS#1 v1.5 : « openssl dgst -sha256 -sign ») doit être valable pour la clé
//     publique intégrée à ce Doigté (cles\doigte-publique.pem, lue par build.ps1 → bin\cle_publique.h).
// Un Doigté compilé sans clé publique n'installe aucune mise à jour. L'installeur vérifié s'ouvre ensuite
// normalement : c'est sa fenêtre (« Mettre à jour Doigté ») qui demande l'accord, rien n'est installé en silence.
//
// La source vient de build.ps1 ($env:DOIGTE_SOURCE_MAJ, sinon les Releases du dépôt → bin\source_maj.h) ; la
// variable d'environnement du même nom la remplace (essais). Sans source, Doigté ne cherche rien. Seules les
// adresses https:// sont acceptées, plus file:// et http://127.0.0.1 ou localhost (essais).
// À inclure après <windows.h>.
#pragma once
#include <bcrypt.h>
#include <urlmon.h>
#include <wincrypt.h>
#include "paquet.h"  // installé par le Store : c'est le Store qui met à jour
#include <wininet.h>

#include <cstdio>
#include <string>
#include <vector>

#include "json.h"
#include "version.h"
#if __has_include("source_maj.h")
#include "source_maj.h"  // écrit par build.ps1
#endif
#ifndef DOIGTE_SOURCE_MAJ
#define DOIGTE_SOURCE_MAJ L""
#endif
#if __has_include("cle_publique.h")
#include "cle_publique.h"  // écrit par build.ps1 depuis cles\doigte-publique.pem
#endif
#ifndef DOIGTE_CLE_PUBLIQUE
#define DOIGTE_CLE_PUBLIQUE ""
#endif

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "urlmon.lib")
#pragma comment(lib, "wininet.lib")

namespace maj {

constexpr wchar_t CLE[] = L"Software\\Doigte";

struct Info {
  bool ok = false;        // le fichier de la source a été lu et il est valable
  bool nouvelle = false;  // sa version est plus récente que celle-ci
  std::string version, installeur, sha256, signature, notes, erreur;
};

inline std::wstring large(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
}
inline std::string etroit(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

// permettreEnv = false pour la mise à jour automatique (lancée avec les droits d'administrateur) : seule la source
// compilée compte, pas une variable d'environnement de la session.
inline std::wstring source(bool permettreEnv = true) {
  if (paquet::actif()) return L"";  // Store : ses propres mises à jour, jamais celles de GitHub (règle du Store)
  wchar_t v[1024];
  DWORD n = permettreEnv ? GetEnvironmentVariableW(L"DOIGTE_SOURCE_MAJ", v, 1024) : 0;
  return n && n < 1024 ? std::wstring(v) : std::wstring(DOIGTE_SOURCE_MAJ);
}
inline bool adresseAcceptee(const std::wstring& u) {
  auto debut = [&](const wchar_t* p) { return _wcsnicmp(u.c_str(), p, wcslen(p)) == 0; };
  return debut(L"https://") || debut(L"file:///") || debut(L"http://127.0.0.1:") || debut(L"http://127.0.0.1/") ||
         debut(L"http://localhost:") || debut(L"http://localhost/");
}

// « 0.1.10 » > « 0.1.9 » : comparaison nombre par nombre.
inline int comparer(const std::string& a, const std::string& b) {
  int x[3]{}, y[3]{};
  sscanf_s(a.c_str(), "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf_s(b.c_str(), "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; i++)
    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}
inline bool versionValable(const std::string& v) {
  int points = 0;
  for (char c : v)
    if (c == '.') points++;
    else if (c < '0' || c > '9') return false;
  return !v.empty() && v.size() <= 20 && points <= 2;
}

// Télécharge sans passer par le cache d'Internet Explorer (sinon un vieux fichier JSON reviendrait).
inline bool telecharger(const std::wstring& url, const std::wstring& chemin) {
  DeleteUrlCacheEntryW(url.c_str());
  DeleteFileW(chemin.c_str());
  return URLDownloadToFileW(nullptr, url.c_str(), chemin.c_str(), 0, nullptr) == S_OK;
}
inline std::wstring temporaire(const std::wstring& nom) {
  wchar_t t[MAX_PATH];
  GetTempPathW(MAX_PATH, t);
  return std::wstring(t) + nom;
}

// Lit la source. Ne garde rien : voir noter().
inline Info chercher(bool permettreEnv = true) {
  Info r;
  std::wstring src = source(permettreEnv);
  if (src.empty()) return r.erreur = "aucune source de mises à jour dans cette version", r;
  if (!adresseAcceptee(src)) return r.erreur = "adresse de la source refusée (https:// seulement)", r;
  std::wstring f = temporaire(L"doigte_maj.json");
  if (!telecharger(src, f)) return r.erreur = "source injoignable", r;
  std::string texte;
  FILE* h = nullptr;
  if (!_wfopen_s(&h, f.c_str(), L"rb") && h) {
    char b[4096];
    size_t n;
    while ((n = fread(b, 1, sizeof b, h)) > 0 && texte.size() < 65536) texte.append(b, n);
    fclose(h);
  }
  DeleteFileW(f.c_str());
  json::Valeur v;
  json::Erreur e;
  if (!json::lire(texte, v, e) || v.type != json::Valeur::Objet) return r.erreur = "fichier de la source illisible", r;
  r.version = v.texte("version");
  r.installeur = v.texte("installeur");
  r.sha256 = v.texte("sha256");
  r.signature = v.texte("signature");
  r.notes = v.texte("notes").substr(0, 400);
  for (char& c : r.sha256) c = char(tolower(static_cast<unsigned char>(c)));
  bool hex = r.sha256.size() == 64 && r.sha256.find_first_not_of("0123456789abcdef") == std::string::npos;
  if (!versionValable(r.version) || r.installeur.empty() || !hex) return r.erreur = "fichier de la source incomplet", r;
  r.ok = true;
  r.nouvelle = comparer(r.version, DOIGTE_VERSION_A) > 0;
  return r;
}

// Ce qui a été trouvé, gardé pour l'icône et la fenêtre de réglages : MajDerniere (date de la vérification),
// MajVersion et MajNotes (seulement s'il y a plus récent).
inline void noter(const Info& r) {
  FILETIME t;
  GetSystemTimeAsFileTime(&t);
  ULONGLONG q = (ULONGLONG(t.dwHighDateTime) << 32) | t.dwLowDateTime;
  RegSetKeyValueW(HKEY_CURRENT_USER, CLE, L"MajDerniere", REG_QWORD, &q, sizeof q);
  if (!r.ok) return;  // erreur passagère : on garde ce qu'on savait
  if (r.nouvelle) {
    std::wstring v = large(r.version), n = large(r.notes);
    RegSetKeyValueW(HKEY_CURRENT_USER, CLE, L"MajVersion", REG_SZ, v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t)));
    RegSetKeyValueW(HKEY_CURRENT_USER, CLE, L"MajNotes", REG_SZ, n.c_str(), DWORD((n.size() + 1) * sizeof(wchar_t)));
  } else {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE, L"MajVersion");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, CLE, L"MajNotes");
  }
}
inline std::string lireTexte(const wchar_t* nom) {
  wchar_t v[1024];
  DWORD t = sizeof v;
  return RegGetValueW(HKEY_CURRENT_USER, CLE, nom, RRF_RT_REG_SZ, nullptr, v, &t) == ERROR_SUCCESS ? etroit(v) : "";
}
// Option « Installer automatiquement les mises à jour » (Général › Mises à jour), désactivée par défaut.
inline bool automatique() {
  DWORD v = 0, t = sizeof v;
  return RegGetValueW(HKEY_CURRENT_USER, CLE, L"MajAuto", RRF_RT_REG_DWORD, nullptr, &v, &t) == ERROR_SUCCESS && v == 1;
}
// La version plus récente connue (vide : aucune, ou déjà installée depuis).
inline std::string disponible() {
  std::string v = lireTexte(L"MajVersion");
  return versionValable(v) && comparer(v, DOIGTE_VERSION_A) > 0 ? v : "";
}
// Minutes depuis la dernière vérification (-1 : jamais).
inline long long minutesDepuis() {
  ULONGLONG q = 0;
  DWORD t = sizeof q;
  if (RegGetValueW(HKEY_CURRENT_USER, CLE, L"MajDerniere", RRF_RT_REG_QWORD, nullptr, &q, &t) != ERROR_SUCCESS) return -1;
  FILETIME f;
  GetSystemTimeAsFileTime(&f);
  ULONGLONG m = (ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime;
  return m > q ? (long long)((m - q) / 600000000ULL) : 0;
}

// L'empreinte SHA-256 d'un fichier (32 octets ; vide si illisible).
inline std::vector<unsigned char> empreinte(const std::wstring& chemin) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE h = nullptr;
  std::vector<unsigned char> d;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return d;
  HANDLE f = CreateFileW(chemin.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f != INVALID_HANDLE_VALUE && BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
    std::vector<unsigned char> b(1 << 16);
    DWORD n = 0;
    bool ok = true;
    while (ok && ReadFile(f, b.data(), DWORD(b.size()), &n, nullptr) && n) ok = BCryptHashData(h, b.data(), n, 0) == 0;
    d.resize(32);
    if (!ok || BCryptFinishHash(h, d.data(), 32, 0) != 0) d.clear();
    BCryptDestroyHash(h);
  }
  if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
  BCryptCloseAlgorithmProvider(alg, 0);
  return d;
}
inline std::string sha256(const std::wstring& chemin) {
  std::string r;
  for (unsigned char c : empreinte(chemin)) {
    char x[3];
    sprintf_s(x, "%02x", c);
    r += x;
  }
  return r;
}

inline bool cleIntegree() { return DOIGTE_CLE_PUBLIQUE[0] != 0; }

// Vrai si « signature » (base64) est la signature RSA SHA-256 de ce fichier par la clé privée qui correspond à cette
// clé publique (un seul bloc PEM « BEGIN PUBLIC KEY »). C'est ce que produit :
//   openssl dgst -sha256 -sign doigte-prive-1.pem -out DoigteInstallation.exe.sig DoigteInstallation.exe
inline bool signatureValableUne(const std::wstring& chemin, const std::string& signatureBase64, const std::string& clePemStr) {
  const char* clePem = clePemStr.c_str();
  auto decoder = [](const std::string& texte, DWORD format, std::vector<BYTE>& sortie) {
    DWORD n = 0;
    if (!CryptStringToBinaryA(texte.c_str(), DWORD(texte.size()), format, nullptr, &n, nullptr, nullptr) || !n) return false;
    sortie.resize(n);
    return CryptStringToBinaryA(texte.c_str(), DWORD(texte.size()), format, sortie.data(), &n, nullptr, nullptr) != 0;
  };
  std::vector<BYTE> der, sig;
  if (!clePem || !*clePem || !decoder(clePem, CRYPT_STRING_BASE64HEADER, der) || !decoder(signatureBase64, CRYPT_STRING_BASE64, sig))
    return false;
  CERT_PUBLIC_KEY_INFO* info = nullptr;
  DWORD n = 0;
  if (!CryptDecodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO, der.data(), DWORD(der.size()), CRYPT_DECODE_ALLOC_FLAG,
                           nullptr, &info, &n))
    return false;
  bool ok = false;
  BCRYPT_KEY_HANDLE cle = nullptr;
  if (info->Algorithm.pszObjId && strcmp(info->Algorithm.pszObjId, szOID_RSA_RSA) == 0 &&
      CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, info, 0, nullptr, &cle)) {
    std::vector<unsigned char> h = empreinte(chemin);
    BCRYPT_PKCS1_PADDING_INFO pad{BCRYPT_SHA256_ALGORITHM};
    ok = h.size() == 32 && BCryptVerifySignature(cle, &pad, h.data(), 32, sig.data(), DWORD(sig.size()), BCRYPT_PAD_PKCS1) == 0;
    BCryptDestroyKey(cle);
  }
  LocalFree(info);
  return ok;
}

// Les clés intégrées : la principale et celle de secours (cles\*.pem, mises bout à bout par build.ps1). Une
// signature est acceptée si l'une d'elles la vérifie : perdre la clé principale n'arrête pas les mises à jour.
inline bool signatureValable(const std::wstring& chemin, const std::string& signatureBase64, const char* cles = DOIGTE_CLE_PUBLIQUE) {
  const std::string tout = cles ? cles : "", debut = "-----BEGIN PUBLIC KEY-----", fin = "-----END PUBLIC KEY-----";
  for (size_t p = tout.find(debut); p != std::string::npos; p = tout.find(debut, p + 1)) {
    size_t q = tout.find(fin, p);
    if (q == std::string::npos) break;
    if (signatureValableUne(chemin, signatureBase64, tout.substr(p, q + fin.size() - p))) return true;
  }
  return false;
}

// Télécharge l'installeur annoncé et le vérifie. Rend son chemin, ou vide avec l'erreur. « dossier » : où le poser
// (par défaut le dossier temporaire ; pour la mise à jour automatique, un dossier que seuls les administrateurs
// peuvent modifier, pour que le fichier vérifié ne puisse pas être remplacé avant d'être lancé).
inline std::wstring preparer(const Info& r, std::string& erreur, const std::wstring& dossier = L"") {
  if (!cleIntegree())
    return erreur = "cette version de Doigté n'a pas de clé de vérification : téléchargez la nouvelle depuis la page du projet", L"";
  if (r.signature.empty()) return erreur = "la version annoncée n'est pas signée : rien n'a été téléchargé", L"";
  std::wstring url = large(r.installeur);
  if (!adresseAcceptee(url)) return erreur = "adresse de l'installeur refusée (https:// seulement)", L"";
  std::wstring nom = L"DoigteInstallation-" + large(r.version) + L".exe";
  std::wstring f = dossier.empty() ? temporaire(nom) : dossier + L"\\" + nom;
  if (!telecharger(url, f)) return erreur = "téléchargement impossible", L"";
  if (sha256(f) != r.sha256) {
    DeleteFileW(f.c_str());
    return erreur = "le fichier téléchargé n'est pas celui annoncé (empreinte différente) : rien n'a été ouvert", L"";
  }
  if (!signatureValable(f, r.signature)) {
    DeleteFileW(f.c_str());
    return erreur = "la signature de l'installeur ne correspond pas à la clé de Doigté : rien n'a été ouvert", L"";
  }
  return f;
}

}  // namespace maj
