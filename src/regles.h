// Doigté : le fichier de règles (regles.json), partagé par l'agent et la fenêtre de réglages.
//
// Les deux programmes lisent et vérifient le fichier avec ce même code : la fenêtre de réglages
// refuse d'enregistrer ce que l'agent refuserait de lire, avec les mêmes messages.
// À inclure après <windows.h>.
#pragma once
#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

#include <shlobj.h>  // SHGetFolderPathW : le dossier %APPDATA% de l'utilisateur, même sans variable d'environnement

#include "json.h"
#include "paquet.h"  // installé par le Store : les données vont dans le dossier du paquet

inline std::wstring large(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
  return w;
}

// « Moitié gauche » → « moitie-gauche » : minuscules, accents courants retirés, espaces en tirets.
// Les gens écrivent les règles à la main : on accepte les deux orthographes.
inline std::string normaliser(std::string s) {
  static const char* accents[][2] = {{"é", "e"}, {"è", "e"}, {"ê", "e"}, {"ë", "e"}, {"à", "a"}, {"â", "a"},
                                     {"ç", "c"}, {"î", "i"}, {"ï", "i"}, {"ô", "o"}, {"û", "u"}, {"ù", "u"},
                                     {"É", "e"}, {"È", "e"}, {"Ê", "e"}, {"À", "a"}, {"Ç", "c"}, {"’", "-"}};
  for (auto& a : accents)
    for (size_t p; (p = s.find(a[0])) != std::string::npos;) s.replace(p, strlen(a[0]), a[1]);
  std::string r;
  for (unsigned char ch : s) {
    char c = (ch == ' ' || ch == '_' || ch == '\'') ? '-' : char(tolower(ch));
    if (c == '-' && (r.empty() || r.back() == '-')) continue;
    r += c;
  }
  while (!r.empty() && r.back() == '-') r.pop_back();
  return r;
}

// Une étape de macro (« on la fait une fois, Doigté la refait »). faire : touches
// (valeur « Ctrl+Entrée »), texte (valeur), attendre (ms), afficher (message), lancer (valeur), cliquer
// (nom : le bouton, retrouvé par UI Automation dans la fenêtre au premier plan, jamais par coordonnées).
struct Etape {
  std::string faire, valeur;
  int ms = 0;
};

struct Regle {
  std::string nom, zone, application, mouvement, direction, action, valeur;
  int doigts = 2;
  bool actif = true;
  std::vector<Etape> etapes;  // action « macro »
};

inline const char* ZONES[] = {"barre-de-titre", "haut-du-plein-ecran", "barre-des-taches", "bureau", "application", "partout"};
inline const char* MOUVEMENTS[] = {"glisser", "pincer", "pincer-2e-cran", "ecarter", "toucher", "toucher-long"};
inline const char* DIRECTIONS[] = {"haut", "bas", "gauche", "droite", "haut-gauche", "haut-droite", "bas-gauche", "bas-droite"};
inline const char* ACTIONS[] = {"agrandir-ou-taille-d-avant", "reduire", "moitie-gauche", "moitie-droite", "plein-ecran",
                         "sortir-plein-ecran", "haut-gauche", "haut-droite", "bas-gauche", "bas-droite", "centrer",
                         "retrecir", "fermer", "forcer-fermeture", "ouvrir-depuis-la-barre", "touches",
                         "lancer", "macro", "rien"};
inline const char* ETAPES[] = {"touches", "texte", "attendre", "afficher", "lancer", "cliquer"};
constexpr size_t ETAPES_MAX = 50;

template <size_t N>
bool parmi(const std::string& s, const char* (&liste)[N]) {
  for (const char* x : liste)
    if (s == x) return true;
  return false;
}
template <size_t N>
std::string enumerer(const char* (&liste)[N]) {
  std::string r;
  for (const char* x : liste) r += (r.empty() ? "" : ", ") + std::string(x);
  return r;
}

// --- Raccourcis clavier : « Ctrl+Maj+T », « Win+D », « Ctrl+Entrée » -----------------
struct Touches {
  std::vector<WORD> modificateurs;
  WORD touche = 0;
};

inline bool analyserTouches(const std::string& texte, Touches& t, std::string& erreur) {
  static const struct { const char* nom; WORD vk; } noms[] = {
      {"ctrl", VK_CONTROL}, {"controle", VK_CONTROL}, {"alt", VK_MENU}, {"maj", VK_SHIFT}, {"shift", VK_SHIFT},
      {"win", VK_LWIN}, {"windows", VK_LWIN}, {"entree", VK_RETURN}, {"enter", VK_RETURN}, {"echap", VK_ESCAPE},
      {"esc", VK_ESCAPE}, {"tab", VK_TAB}, {"espace", VK_SPACE}, {"space", VK_SPACE}, {"retour", VK_BACK},
      {"backspace", VK_BACK}, {"suppr", VK_DELETE}, {"supprimer", VK_DELETE}, {"delete", VK_DELETE},
      {"inser", VK_INSERT}, {"debut", VK_HOME}, {"home", VK_HOME}, {"fin", VK_END}, {"end", VK_END},
      {"page-haut", VK_PRIOR}, {"pageup", VK_PRIOR}, {"page-bas", VK_NEXT}, {"pagedown", VK_NEXT}, {"haut", VK_UP},
      {"up", VK_UP}, {"bas", VK_DOWN}, {"down", VK_DOWN}, {"gauche", VK_LEFT}, {"left", VK_LEFT}, {"droite", VK_RIGHT},
      {"right", VK_RIGHT}, {"impr-ecran", VK_SNAPSHOT}, {"printscreen", VK_SNAPSHOT}, {"volume-haut", VK_VOLUME_UP},
      {"volume-bas", VK_VOLUME_DOWN}, {"muet", VK_VOLUME_MUTE}, {"lecture", VK_MEDIA_PLAY_PAUSE},
      {"suivant", VK_MEDIA_NEXT_TRACK}, {"precedent", VK_MEDIA_PREV_TRACK}, {"arret", VK_MEDIA_STOP}, {"stop", VK_MEDIA_STOP},
      {"point", VK_OEM_PERIOD}, {"virgule", VK_OEM_COMMA}, {"plus", VK_OEM_PLUS}, {"moins", VK_OEM_MINUS}, {"menu", VK_APPS},
      {"pause-attn", VK_PAUSE}};
  t = Touches{};
  std::string morceau;
  std::vector<std::string> morceaux;
  for (char ch : texte + "+") {
    if (ch == '+') {
      std::string n = normaliser(morceau);
      if (n.empty()) return erreur = "« " + texte + " » : une touche manque autour d'un « + »", false;
      morceaux.push_back(n);
      morceau.clear();
    } else {
      morceau += ch;
    }
  }
  for (const std::string& n : morceaux) {
    WORD vk = 0;
    for (auto& x : noms)
      if (n == x.nom) vk = x.vk;
    if (!vk && n.size() == 1 && ((n[0] >= 'a' && n[0] <= 'z') || (n[0] >= '0' && n[0] <= '9'))) vk = WORD(toupper(n[0]));
    if (!vk && n.size() >= 2 && n[0] == 'f' && atoi(n.c_str() + 1) >= 1 && atoi(n.c_str() + 1) <= 24)
      vk = WORD(VK_F1 + atoi(n.c_str() + 1) - 1);
    if (!vk) return erreur = "touche « " + n + " » inconnue dans « " + texte + " »", false;
    bool modif = vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN;
    if (modif) t.modificateurs.push_back(vk);
    else if (t.touche) return erreur = "« " + texte + " » : une seule touche autre que Ctrl, Alt, Maj ou Win", false;
    else t.touche = vk;
  }
  if (!t.touche) {  // « Win » seul ouvre le menu Démarrer : on l'accepte
    if (t.modificateurs.size() != 1) return erreur = "« " + texte + " » : aucune touche principale", false;
    t.touche = t.modificateurs.back();
    t.modificateurs.pop_back();
  }
  bool ctrl = false, alt = false;
  for (WORD m : t.modificateurs) ctrl |= m == VK_CONTROL, alt |= m == VK_MENU;
  if (ctrl && alt && t.touche == VK_DELETE)
    return erreur = "Ctrl+Alt+Suppr est réservé à Windows : aucun programme ne peut l'envoyer", false;
  return true;
}

// Le nom d'une touche tel qu'analyserTouches le relit ; vide : touche sans nom (elle ne s'écrit pas). Partagé par
// l'enregistreur de macros (agent) et la saisie d'un raccourci (fenêtre de réglages).
inline std::string nomTouche(DWORD vk) {
  if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, char(vk));
  if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return std::string(1, char('0' + vk - VK_NUMPAD0));
  if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
  switch (vk) {
    case VK_RETURN: return "Entrée";
    case VK_ESCAPE: return "Échap";
    case VK_TAB: return "Tab";
    case VK_SPACE: return "Espace";
    case VK_BACK: return "Retour";
    case VK_DELETE: return "Suppr";
    case VK_INSERT: return "Inser";
    case VK_HOME: return "Début";
    case VK_END: return "Fin";
    case VK_PRIOR: return "Page-haut";
    case VK_NEXT: return "Page-bas";
    case VK_UP: return "Haut";
    case VK_DOWN: return "Bas";
    case VK_LEFT: return "Gauche";
    case VK_RIGHT: return "Droite";
    case VK_SNAPSHOT: return "Impr-écran";
    case VK_VOLUME_UP: return "Volume-haut";
    case VK_VOLUME_DOWN: return "Volume-bas";
    case VK_VOLUME_MUTE: return "Muet";
    case VK_MEDIA_PLAY_PAUSE: return "Lecture";
    case VK_MEDIA_NEXT_TRACK: return "Suivant";
    case VK_MEDIA_PREV_TRACK: return "Précédent";
    case VK_MEDIA_STOP: return "Arrêt";
    case VK_OEM_PERIOD: return "Point";
    case VK_OEM_COMMA: return "Virgule";
    case VK_OEM_PLUS: case VK_ADD: return "Plus";
    case VK_OEM_MINUS: case VK_SUBTRACT: return "Moins";
    case VK_APPS: return "Menu";
    case VK_PAUSE: return "Pause-attn";
    default: return "";
  }
}

inline bool envoyerTouches(const Touches& t) {
  // Win+L : Windows ignore ce raccourci quand un programme le simule (retour d'essai : « rien ne se
  // passe »). La fonction faite pour ça verrouille la session de la même façon.
  if (t.touche == 'L' && t.modificateurs.size() == 1 && t.modificateurs[0] == VK_LWIN) return LockWorkStation() != FALSE;
  auto etendue = [](WORD vk) {
    return vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_INSERT || vk == VK_DELETE ||
           vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT || vk == VK_LWIN;
  };
  std::vector<INPUT> in;
  auto ajouter = [&](WORD vk, bool relache) {
    INPUT i{};
    i.type = INPUT_KEYBOARD;
    i.ki.wVk = vk;
    i.ki.dwFlags = (relache ? KEYEVENTF_KEYUP : 0) | (etendue(vk) ? KEYEVENTF_EXTENDEDKEY : 0);
    in.push_back(i);
  };
  for (WORD m : t.modificateurs) ajouter(m, false);
  ajouter(t.touche, false);
  ajouter(t.touche, true);
  for (auto it = t.modificateurs.rbegin(); it != t.modificateurs.rend(); ++it) ajouter(*it, true);
  return SendInput(UINT(in.size()), in.data(), sizeof(INPUT)) == in.size();
}

// Réglages généraux (écran « Général » de la fenêtre de réglages), facultatifs dans le fichier :
// « "reglages": { "affichage": "bulle", "forcer_fermeture": true, "plein_ecran": ["chrome.exe", …] } ».
struct Reglages {
  // Ce qui montre l'action pendant le geste : « bulle » près du pointeur (défaut, refonte),
  // « pointeur » (l'icône remplace la flèche, ancienne option A) ou « aucun ». L'ancien « "pointeur": false »
  // des fichiers déjà écrits vaut « aucun ».
  std::string affichage = "bulle";
  bool forcer = true;    // le 2e cran de pincement peut forcer la fermeture
  bool ongletSeul = true;  // pincer un onglet ne ferme que cet onglet (absent du fichier : oui)
  // Applications où écarter envoie F11 : ailleurs, la touche a un autre sens.
  std::vector<std::string> pleinEcran = {"chrome.exe", "msedge.exe", "firefox.exe", "brave.exe", "opera.exe",
                                         "explorer.exe", "vlc.exe", "mpc-hc64.exe", "windowsterminal.exe"};
};

inline std::string nomProgramme(std::string s) {  // « Outlook » → « outlook.exe »
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return char(tolower(ch)); });
  if (!s.empty() && s.find('.') == std::string::npos) s += ".exe";
  return s;
}

// --- Lecture et validation de regles.json -------------------------------------------
inline bool lireRegles(const std::string& texte, std::vector<Regle>& sortie, std::string& erreur,
                       Reglages* reglages = nullptr) {
  json::Valeur doc;
  json::Erreur e;
  if (!json::lire(texte, doc, e)) {
    erreur = "ligne " + std::to_string(e.ligne) + ", colonne " + std::to_string(e.colonne) + " : " + e.message;
    return false;
  }
  const json::Valeur* liste = doc.type == json::Valeur::Objet ? doc.champ("regles") : nullptr;
  if (!liste || liste->type != json::Valeur::Liste) return erreur = "le champ « regles » (une liste) est introuvable", false;
  Reglages rg;
  if (const json::Valeur* g = doc.champ("reglages")) {
    if (g->type != json::Valeur::Objet) return erreur = "« reglages » doit être un objet { … }", false;
    rg.affichage = normaliser(g->texte("affichage", g->booleen("pointeur", true) ? "bulle" : "aucun"));
    if (rg.affichage != "bulle" && rg.affichage != "pointeur" && rg.affichage != "aucun")
      return erreur = "« affichage » vaut « bulle », « pointeur » ou « aucun », pas « " + rg.affichage + " »", false;
    rg.forcer = g->booleen("forcer_fermeture", true);
    rg.ongletSeul = g->booleen("fermer_onglet_seul", true);
    if (const json::Valeur* pe = g->champ("plein_ecran")) {
      if (pe->type != json::Valeur::Liste) return erreur = "« plein_ecran » doit être une liste de programmes", false;
      rg.pleinEcran.clear();
      for (const json::Valeur& x : pe->elements) {
        if (x.type != json::Valeur::Texte || x.s.empty())
          return erreur = "« plein_ecran » : chaque élément est un nom de programme entre guillemets", false;
        rg.pleinEcran.push_back(nomProgramme(x.s));
      }
    }
  }
  std::vector<Regle> rs;
  for (size_t i = 0; i < liste->elements.size(); i++) {
    const json::Valeur& v = liste->elements[i];
    Regle r;
    r.nom = v.texte("nom", "règle " + std::to_string(i + 1));
    std::string ou = "règle " + std::to_string(i + 1) + (v.champ("nom") ? " (« " + r.nom + " »)" : std::string()) + " : ";
    const json::Valeur* ctx = v.champ("contexte");
    const json::Valeur* geste = v.champ("geste");
    const json::Valeur* action = v.champ("action");
    if (!geste || geste->type != json::Valeur::Objet) return erreur = ou + "le champ « geste » manque", false;
    if (!action || action->type != json::Valeur::Objet) return erreur = ou + "le champ « action » manque", false;
    r.zone = normaliser(ctx ? ctx->texte("zone", "partout") : "partout");
    r.application = nomProgramme(ctx ? ctx->texte("application") : "");
    r.doigts = int(geste->nombre("doigts", 2));
    r.mouvement = normaliser(geste->texte("mouvement"));
    r.direction = normaliser(geste->texte("direction"));
    r.action = normaliser(action->texte("type"));
    r.valeur = action->texte("valeur");
    r.actif = v.booleen("actif", true);
    if (!parmi(r.zone, ZONES)) return erreur = ou + "zone « " + r.zone + " » inconnue (" + enumerer(ZONES) + ")", false;
    if (r.doigts < 2 || r.doigts > 5) return erreur = ou + "« doigts » doit valoir de 2 à 5", false;
    if (!parmi(r.mouvement, MOUVEMENTS))
      return erreur = ou + "mouvement « " + r.mouvement + " » inconnu (" + enumerer(MOUVEMENTS) + ")", false;
    if (r.mouvement == "glisser" && !parmi(r.direction, DIRECTIONS))
      return erreur = ou + "glisser demande une direction (" + enumerer(DIRECTIONS) + ")", false;
    if (!parmi(r.action, ACTIONS)) return erreur = ou + "action « " + r.action + " » inconnue (" + enumerer(ACTIONS) + ")", false;
    if (r.action == "touches") {
      Touches t;
      std::string e2;
      if (!analyserTouches(r.valeur, t, e2)) return erreur = ou + e2, false;
    }
    if (r.action == "lancer" && r.valeur.empty()) return erreur = ou + "« lancer » demande une « valeur » (programme ou adresse)", false;
    if (r.action == "retrecir") {  // valeur facultative : largeur en % de l'écran (60 par défaut)
      if (const json::Valeur* nb = action->champ("valeur"); nb && nb->type == json::Valeur::Nombre) r.valeur = std::to_string(int(nb->n));
      if (!r.valeur.empty() && (r.valeur.find_first_not_of("0123456789") != std::string::npos || atoi(r.valeur.c_str()) < 30 || atoi(r.valeur.c_str()) > 95))
        return erreur = ou + "« rétrécir » : la valeur est une largeur en % de l'écran, de 30 à 95", false;
    }
    if (r.action == "macro") {
      const json::Valeur* et = action->champ("etapes");
      if (!et || et->type != json::Valeur::Liste || et->elements.empty())
        return erreur = ou + "« macro » demande une liste « etapes » non vide", false;
      if (et->elements.size() > ETAPES_MAX)
        return erreur = ou + "une macro a au plus " + std::to_string(ETAPES_MAX) + " étapes", false;
      for (size_t k = 0; k < et->elements.size(); k++) {
        const json::Valeur& x = et->elements[k];
        std::string ouE = ou + "étape " + std::to_string(k + 1) + " : ";
        if (x.type != json::Valeur::Objet) return erreur = ouE + "chaque étape est un objet { \"faire\": … }", false;
        Etape s;
        s.faire = normaliser(x.texte("faire"));
        if (!parmi(s.faire, ETAPES)) return erreur = ouE + "« faire » vaut " + enumerer(ETAPES), false;
        if (s.faire == "attendre") {
          s.ms = int(x.nombre("ms", 0));
          if (s.ms < 50 || s.ms > 10000) return erreur = ouE + "« attendre » demande « ms » entre 50 et 10000", false;
        } else {
          s.valeur = s.faire == "afficher" ? x.texte("message") : s.faire == "cliquer" ? x.texte("nom") : x.texte("valeur");
          const char* cle = s.faire == "afficher" ? "message" : s.faire == "cliquer" ? "nom" : "valeur";
          if (s.valeur.empty()) return erreur = ouE + "« " + s.faire + " » demande « " + cle + " »", false;
          if (s.valeur.size() > 500) return erreur = ouE + "« " + cle + " » est trop long (500 caractères au plus)", false;
          if (s.faire == "touches") {
            Touches t;
            std::string e2;
            if (!analyserTouches(s.valeur, t, e2)) return erreur = ouE + e2, false;
          }
        }
        r.etapes.push_back(s);
      }
    }
    // Toucher à deux doigts : c'est le clic droit de Windows, que Doigté ne peut pas empêcher.
    if (r.doigts == 2 && r.actif && r.mouvement == "toucher")
      return erreur = ou + "toucher à deux doigts fait déjà le clic droit de Windows : prenez 3 doigts ou plus, ou "
                           "un toucher long",
             false;
    // Constaté à l'essai : un geste à deux doigts pris dans une application bloquait le défilement.
    // À deux doigts, Doigté n'agit qu'aux endroits où défiler et zoomer n'ont pas de sens.
    if (r.doigts == 2 && r.actif && (r.zone == "application" || r.zone == "partout"))
      return erreur = ou + "à deux doigts, ce geste sert déjà à défiler et zoomer dans les applications : choisissez "
                           "la barre de titre, le haut du plein écran, la barre des tâches ou le bureau, ou 3 doigts et plus",
             false;
    rs.push_back(r);
  }
  sortie = std::move(rs);
  if (reglages) *reglages = rg;
  return true;
}

// Les gestes du MVP, tels que décidés et essayés sur un vrai pavé.
inline const char* REGLES_PAR_DEFAUT = R"JSON({
  "version": 1,
  "reglages": { "affichage": "bulle", "forcer_fermeture": true, "fermer_onglet_seul": true, "plein_ecran": ["chrome.exe", "msedge.exe", "firefox.exe", "brave.exe", "opera.exe", "explorer.exe", "vlc.exe", "mpc-hc64.exe", "windowsterminal.exe"] },
  "aide": "Chaque règle : contexte + geste = action. Zones : barre de titre, haut du plein écran, barre des tâches, bureau, application, partout. Mouvements : glisser (direction : haut, bas, gauche, droite, haut-gauche, haut-droite, bas-gauche, bas-droite), pincer, pincer-2e-cran, écarter, toucher, toucher-long. Actions : agrandir-ou-taille-d-avant, réduire, moitié-gauche, moitié-droite, haut-gauche, haut-droite, bas-gauche, bas-droite, centrer, rétrécir (valeur : largeur en %, 60 par défaut), plein-écran, sortir-plein-écran, fermer, forcer-fermeture, ouvrir-depuis-la-barre, touches (valeur : \"Ctrl+Maj+T\"), lancer (valeur : programme ou adresse), macro (etapes : [{ \"faire\": \"touches\", \"valeur\": \"Ctrl+Entrée\" }, { \"faire\": \"attendre\", \"ms\": 500 }] ; faire : touches, texte, attendre, afficher, lancer, cliquer), rien. Une règle limitée à une application (\"application\": \"outlook.exe\") passe avant une règle de zone, qui passe avant « partout ». À deux doigts, seuls la barre de titre, le haut du plein écran, la barre des tâches et le bureau sont permis : ailleurs, deux doigts servent à défiler et zoomer. Doigté relit ce fichier au geste suivant chaque enregistrement ; en cas d'erreur, il garde les règles d'avant et l'indique.",
  "regles": [
    { "nom": "Agrandir / Restaurer", "contexte": { "zone": "barre de titre" }, "geste": { "doigts": 2, "mouvement": "glisser", "direction": "haut" }, "action": { "type": "agrandir-ou-taille-d-avant" } },
    { "nom": "Réduire", "contexte": { "zone": "barre de titre" }, "geste": { "doigts": 2, "mouvement": "glisser", "direction": "bas" }, "action": { "type": "réduire" } },
    { "nom": "Ancrer à gauche (ou revenir)", "contexte": { "zone": "barre de titre" }, "geste": { "doigts": 2, "mouvement": "glisser", "direction": "gauche" }, "action": { "type": "moitié-gauche" } },
    { "nom": "Ancrer à droite (ou revenir)", "contexte": { "zone": "barre de titre" }, "geste": { "doigts": 2, "mouvement": "glisser", "direction": "droite" }, "action": { "type": "moitié-droite" } },
    { "nom": "Plein écran (F11)", "contexte": { "zone": "barre de titre" }, "geste": { "doigts": 2, "mouvement": "écarter" }, "action": { "type": "plein-écran" } },
    { "nom": "Fermer", "contexte": { "zone": "barre de titre" }, "geste": { "doigts": 2, "mouvement": "pincer" }, "action": { "type": "fermer" } },
    { "nom": "Double pincement : forcer la fermeture", "contexte": { "zone": "barre de titre" }, "geste": { "doigts": 2, "mouvement": "pincer-2e-cran" }, "action": { "type": "forcer-fermeture" } },
    { "nom": "Quitter le plein écran", "contexte": { "zone": "haut du plein écran" }, "geste": { "doigts": 2, "mouvement": "pincer" }, "action": { "type": "sortir-plein-écran" } },
    { "nom": "Rouvrir une application depuis la barre des tâches", "contexte": { "zone": "barre des tâches" }, "geste": { "doigts": 2, "mouvement": "glisser", "direction": "haut" }, "action": { "type": "ouvrir-depuis-la-barre" } },
    { "nom": "Fermer depuis la barre des tâches", "contexte": { "zone": "barre des tâches" }, "geste": { "doigts": 2, "mouvement": "pincer" }, "action": { "type": "fermer" } },
    { "nom": "Double pincement sur la barre des tâches : forcer la fermeture", "contexte": { "zone": "barre des tâches" }, "geste": { "doigts": 2, "mouvement": "pincer-2e-cran" }, "action": { "type": "forcer-fermeture" } },
    { "nom": "Exemple : afficher le bureau à 3 doigts (libérer d'abord ce geste dans Paramètres › Pavé tactile)", "contexte": { "zone": "partout" }, "geste": { "doigts": 3, "mouvement": "glisser", "direction": "bas" }, "action": { "type": "touches", "valeur": "Win+D" }, "actif": false }
  ]
}
)JSON";

// ---- Où vivent les données ----------------------------------------------------------------------------------
// regles.json, les journaux et les marqueurs vont dans %APPDATA%\Doigte : un Doigté installé dans Program Files
// ne peut pas écrire à côté de lui. DOIGTE_DONNEES remplace ce dossier (essais, version portable).
inline std::wstring dossierProgramme() {
  wchar_t chemin[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, chemin, MAX_PATH);
  std::wstring d(chemin, n);
  return d.substr(0, d.find_last_of(L'\\'));
}
inline const std::wstring& dossierDonnees() {
  static const std::wstring d = [] {
    wchar_t v[MAX_PATH];
    std::wstring r;
    DWORD n = GetEnvironmentVariableW(L"DOIGTE_DONNEES", v, MAX_PATH);
    if (n && n < MAX_PATH) r = v;
    else if (paquet::actif()) r = paquet::dossierLocal() + L"\\Doigte";  // le vrai chemin, pas %APPDATA% détourné
    else if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, v))) r = std::wstring(v) + L"\\Doigte";
    while (r.size() > 3 && (r.back() == L'\\' || r.back() == L'/')) r.pop_back();
    if (r.empty() || (!CreateDirectoryW(r.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS))
      r = dossierProgramme();  // dernier recours : comme avant, à côté du programme
    return r;
  }();
  return d;
}
inline std::wstring fichierDonnees(const wchar_t* nom) { return dossierDonnees() + L"\\" + nom; }

// Les versions d'avant gardaient regles.json à côté du programme. S'il n'y a pas encore de règles dans le dossier
// des données, celles d'à côté du programme y sont copiées, et l'ancien fichier renommé regles.json.ancien pour
// qu'on ne le modifie plus par erreur. Rend le chemin repris (vide : rien à reprendre).
inline std::wstring reprendreAnciennesRegles() {
  const std::wstring avant = dossierProgramme() + L"\\regles.json", apres = fichierDonnees(L"regles.json");
  if (_wcsicmp(avant.c_str(), apres.c_str()) == 0) return L"";
  if (GetFileAttributesW(apres.c_str()) != INVALID_FILE_ATTRIBUTES) return L"";
  if (GetFileAttributesW(avant.c_str()) == INVALID_FILE_ATTRIBUTES) return L"";
  if (!CopyFileW(avant.c_str(), apres.c_str(), TRUE)) return L"";  // l'autre programme l'a peut-être déjà fait
  MoveFileExW(avant.c_str(), (avant + L".ancien").c_str(), MOVEFILE_REPLACE_EXISTING);  // dossier en lecture seule : tant pis
  return avant;
}
