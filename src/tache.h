// La tâche planifiée « Doigte » du mode administrateur, vue par l'agent et par la fenêtre de réglages.
// Retour d'essai : le mode restait affiché « activé » alors que Doigté tournait avec les
// droits normaux. On lit donc l'état réel de la tâche (présente ? quand a-t-elle lancé Doigté pour la
// dernière fois ? quelle copie lance-t-elle ?) et on peut la lancer : sans confirmation de Windows, puisque
// l'utilisateur l'a déjà donnée en l'activant.
#pragma once
#include <windows.h>
#include <taskschd.h>
#include <string>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

struct InfoTache {
  int etat = -1;              // 1 présente, 0 absente, -1 illisible (droits, service arrêté)
  HRESULT erreur = S_OK;      // pourquoi elle est illisible
  DATE dernier = 0;           // dernier lancement ; 0 : jamais
  LONG resultat = 0;          // code de fin du dernier lancement (0x41301 : en cours ; 0x41303 : jamais lancée)
  std::wstring programme;     // l'exécutable qu'elle lance
  std::wstring arguments;
  HRESULT lancement = S_FALSE;  // résultat de la demande de lancement, si on l'a faite
};

// COM doit être initialisé sur ce fil.
inline InfoTache tacheDoigte(bool lancer = false, const wchar_t* chemin = L"Doigte") {
  InfoTache r;
  ITaskService* service = nullptr;
  ITaskFolder* dossier = nullptr;
  IRegisteredTask* tache = nullptr;
  VARIANT vide;
  VariantInit(&vide);
  BSTR racine = SysAllocString(L"\\"), nom = SysAllocString(chemin);
  HRESULT hr = CoCreateInstance(__uuidof(TaskScheduler), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&service));
  if (SUCCEEDED(hr)) hr = service->Connect(vide, vide, vide, vide);
  if (SUCCEEDED(hr)) hr = service->GetFolder(racine, &dossier);
  if (SUCCEEDED(hr)) hr = dossier->GetTask(nom, &tache);
  if (SUCCEEDED(hr)) {
    r.etat = 1;
    tache->get_LastRunTime(&r.dernier);
    tache->get_LastTaskResult(&r.resultat);
    ITaskDefinition* def = nullptr;
    IActionCollection* actions = nullptr;
    IAction* action = nullptr;
    IExecAction* exec = nullptr;
    if (SUCCEEDED(tache->get_Definition(&def)) && SUCCEEDED(def->get_Actions(&actions)) &&
        SUCCEEDED(actions->get_Item(1, &action)) && SUCCEEDED(action->QueryInterface(IID_PPV_ARGS(&exec)))) {
      BSTR b = nullptr;
      if (SUCCEEDED(exec->get_Path(&b)) && b) r.programme = b, SysFreeString(b);
      b = nullptr;
      if (SUCCEEDED(exec->get_Arguments(&b)) && b) r.arguments = b, SysFreeString(b);
    }
    if (exec) exec->Release();
    if (action) action->Release();
    if (actions) actions->Release();
    if (def) def->Release();
    if (lancer) {
      IRunningTask* enCours = nullptr;
      r.lancement = tache->Run(vide, &enCours);
      if (enCours) enCours->Release();
    }
  } else {
    r.etat = hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND) ? 0 : -1;
    r.erreur = hr;
  }
  if (tache) tache->Release();
  if (dossier) dossier->Release();
  if (service) service->Release();
  SysFreeString(racine);
  SysFreeString(nom);
  return r;
}

// « 20/12 à 16:12 », ou « jamais ».
inline std::wstring dateTache(DATE d) {
  SYSTEMTIME s{};
  if (d <= 0 || !VariantTimeToSystemTime(d, &s)) return L"jamais";
  wchar_t t[32];
  swprintf_s(t, L"%02u/%02u à %02u:%02u", s.wDay, s.wMonth, s.wHour, s.wMinute);
  return t;
}

// Vrai si la tâche lance bien cet exécutable-là (et pas une copie restée dans un autre dossier).
inline bool tacheLance(const InfoTache& t, const std::wstring& exe) {
  std::wstring p = t.programme;
  if (p.size() >= 2 && p.front() == L'"' && p.back() == L'"') p = p.substr(1, p.size() - 2);
  return t.etat == 1 && CompareStringOrdinal(p.c_str(), -1, exe.c_str(), -1, TRUE) == CSTR_EQUAL;
}
