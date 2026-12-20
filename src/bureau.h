// Doigté : lancer un programme au niveau normal depuis un programme lancé en administrateur.
//
// Un programme élevé (l'agent en mode administrateur, l'installeur) ne doit rien lancer avec ses droits : il
// demande au bureau de Windows (l'Explorateur, lui au niveau normal, dans la session de l'utilisateur) de le
// faire. Méthode connue (Raymond Chen) : la vue du bureau → IShellDispatch2::ShellExecute.
// À inclure après <windows.h> et <shlobj.h> ; COM doit être initialisé.
#pragma once
#include <exdisp.h>
#include <shldisp.h>

#include <initializer_list>
#include <string>

inline bool lancerParLeBureau(const std::wstring& cible, const std::wstring& params, const std::wstring& dossier) {
  bool ok = false;
  IShellWindows* fenetres = nullptr;
  if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&fenetres)))) return false;
  VARIANT vide{};
  VariantInit(&vide);
  long hwnd = 0;
  IDispatch* disp = nullptr;
  if (SUCCEEDED(fenetres->FindWindowSW(&vide, &vide, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &disp)) && disp) {
    IServiceProvider* sp = nullptr;
    IShellBrowser* nav = nullptr;
    IShellView* vue = nullptr;
    IDispatch* fond = nullptr;
    IShellFolderViewDual* dossierVue = nullptr;
    IDispatch* appli = nullptr;
    IShellDispatch2* shell = nullptr;
    if (SUCCEEDED(disp->QueryInterface(IID_PPV_ARGS(&sp))) &&
        SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&nav))) &&
        SUCCEEDED(nav->QueryActiveShellView(&vue)) &&
        SUCCEEDED(vue->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&fond))) &&
        SUCCEEDED(fond->QueryInterface(IID_PPV_ARGS(&dossierVue))) && SUCCEEDED(dossierVue->get_Application(&appli)) &&
        SUCCEEDED(appli->QueryInterface(IID_PPV_ARGS(&shell)))) {
      BSTR f = SysAllocString(cible.c_str());
      VARIANT p{}, d{}, op{}, montrer{};
      p.vt = VT_BSTR, p.bstrVal = SysAllocString(params.c_str());
      d.vt = VT_BSTR, d.bstrVal = SysAllocString(dossier.c_str());
      op.vt = VT_BSTR, op.bstrVal = SysAllocString(L"open");
      montrer.vt = VT_I4, montrer.lVal = SW_SHOWNORMAL;
      ok = SUCCEEDED(shell->ShellExecute(f, p, d, op, montrer));
      SysFreeString(f);
      VariantClear(&p), VariantClear(&d), VariantClear(&op);
    }
    for (IUnknown* u : std::initializer_list<IUnknown*>{shell, appli, dossierVue, fond, vue, nav, sp, disp})
      if (u) u->Release();
  }
  fenetres->Release();
  return ok;
}
