#pragma once
// Le démarrage avec Windows de Doigté installé par le Store : la tâche « DoigteDemarrage » du manifeste.
// Une application empaquetée ne peut pas utiliser la clé Run : Windows l'ignore.
// Les appels WinRT se font sur un fil à part (appartement multithread) : la fenêtre ne fige pas et .get()
// n'est jamais appelé depuis un fil d'interface.
#include "paquet.h"
#include <string>
#include <thread>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#pragma comment(lib, "runtimeobject.lib")

namespace paquet {

constexpr wchar_t TACHE_DEMARRAGE[] = L"DoigteDemarrage";

template <class F>
std::string surFilWinrt(F f) {
  std::string r = "erreur";
  std::thread([&] {
    try {
      winrt::init_apartment(winrt::apartment_type::multi_threaded);
      r = f();
    } catch (...) {
      r = "erreur";
    }
    winrt::uninit_apartment();
  }).join();
  return r;
}

// « oui », « non », « bloque » (coupé par la personne dans Paramètres ou le Gestionnaire des tâches : seule
// elle peut le rétablir), « politique » (réglé par l'organisation), « erreur ».
inline std::string nomEtat(winrt::Windows::ApplicationModel::StartupTaskState s) {
  using winrt::Windows::ApplicationModel::StartupTaskState;
  switch (s) {
    case StartupTaskState::Enabled:
    case StartupTaskState::EnabledByPolicy: return "oui";
    case StartupTaskState::DisabledByUser: return "bloque";
    case StartupTaskState::DisabledByPolicy: return "politique";
    default: return "non";
  }
}
inline std::string etatDemarrage() {
  return surFilWinrt([] {
    using namespace winrt::Windows::ApplicationModel;
    return nomEtat(StartupTask::GetAsync(TACHE_DEMARRAGE).get().State());
  });
}
// Rend l'état obtenu : « bloque » reste « bloque », Windows ne laisse pas l'application passer outre.
inline std::string changerDemarrage(bool oui) {
  return surFilWinrt([oui] {
    using namespace winrt::Windows::ApplicationModel;
    StartupTask t = StartupTask::GetAsync(TACHE_DEMARRAGE).get();
    if (oui) return nomEtat(t.RequestEnableAsync().get());
    t.Disable();
    return nomEtat(t.State());
  });
}
// Lancé par la tâche de démarrage (ouverture de session) plutôt que depuis le menu Démarrer ?
inline bool lanceParDemarrage() {
  if (!actif()) return false;
  return surFilWinrt([] {
           using namespace winrt::Windows::ApplicationModel;
           auto a = AppInstance::GetActivatedEventArgs();
           return std::string(a && a.Kind() == Activation::ActivationKind::StartupTask ? "oui" : "non");
         }) == "oui";
}

}  // namespace paquet
