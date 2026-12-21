#pragma once
// Doigté installé par le Microsoft Store (paquet MSIX) : les mêmes exécutables, qui le voient à l'exécution.
// Dans un paquet, Windows détourne les écritures dans %APPDATA% et HKCU vers un espace privé au paquet,
// le démarrage passe par une « tâche de démarrage » déclarée dans le manifeste, et le Store fait les mises à
// jour. Ce fichier ne dit que « suis-je dans un paquet ? » et où ranger les données ; demarrage_paquet.h
// parle au démarrage (WinRT).
#include <windows.h>
#include <appmodel.h>
#include <shlobj.h>
#include <string>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")

namespace paquet {

// Le nom de famille du paquet (« KyllianFF.Doigte_xxxxxxxx »), vide hors paquet.
inline const std::wstring& famille() {
  static const std::wstring f = [] {
    UINT32 n = 0;
    if (GetCurrentPackageFamilyName(&n, nullptr) != ERROR_INSUFFICIENT_BUFFER || !n) return std::wstring();
    std::wstring s(n, L'\0');
    if (GetCurrentPackageFamilyName(&n, s.data()) != ERROR_SUCCESS) return std::wstring();
    s.resize(n - 1);
    return s;
  }();
  return f;
}
inline bool actif() { return !famille().empty(); }

// Le dossier de données du paquet (LocalState), par son vrai chemin : l'Explorateur et le Bloc-notes, lancés
// hors du paquet, l'ouvrent tel quel, alors qu'ils ne verraient pas le %APPDATA% détourné. Vide hors paquet.
inline std::wstring dossierLocal() {
  if (!actif()) return L"";
  PWSTR p = nullptr;
  std::wstring r;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)))
    r = std::wstring(p) + L"\\Packages\\" + famille() + L"\\LocalState";
  CoTaskMemFree(p);
  return r;
}

}  // namespace paquet
