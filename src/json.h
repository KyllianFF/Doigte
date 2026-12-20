// Doigté : petit lecteur JSON pour regles.json.
//
// Volontairement minimal (objets, listes, textes, nombres, vrai/faux, null), sans dépendance, et
// avec des messages d'erreur en français qui donnent la ligne et la colonne : le fichier de règles
// est fait pour être modifié à la main par des gens qui ne sont pas développeurs.
#pragma once
#include <cstdlib>
#include <string>
#include <vector>

namespace json {

struct Valeur {
  enum Type { Nul, Booleen, Nombre, Texte, Liste, Objet } type = Nul;
  bool b = false;
  double n = 0;
  std::string s;
  std::vector<Valeur> elements;   // Liste
  std::vector<std::string> cles;  // Objet : clés et valeurs, dans l'ordre du fichier
  std::vector<Valeur> valeurs;

  const Valeur* champ(const char* cle) const {
    for (size_t i = 0; i < cles.size(); i++)
      if (cles[i] == cle) return &valeurs[i];
    return nullptr;
  }
  std::string texte(const char* cle, const std::string& defaut = "") const {
    const Valeur* v = champ(cle);
    return v && v->type == Texte ? v->s : defaut;
  }
  double nombre(const char* cle, double defaut) const {
    const Valeur* v = champ(cle);
    return v && v->type == Nombre ? v->n : defaut;
  }
  bool booleen(const char* cle, bool defaut) const {
    const Valeur* v = champ(cle);
    return v && v->type == Booleen ? v->b : defaut;
  }
};

struct Erreur {
  size_t ligne = 0, colonne = 0;
  std::string message;
};

namespace detail {
class Lecteur {
 public:
  Lecteur(const std::string& t, Erreur& e) : t_(t), e_(e) {}

  bool document(Valeur& v) {
    if (t_.compare(0, 3, "\xEF\xBB\xBF") == 0) i_ = 3;  // marque UTF-8 du Bloc-notes
    espaces();
    if (!valeur(v, 0)) return false;
    espaces();
    if (i_ < t_.size()) return echec("texte en trop après la fin du document");
    return true;
  }

 private:
  const std::string& t_;
  Erreur& e_;
  size_t i_ = 0;

  bool echec(const std::string& message) {
    size_t ligne = 1, colonne = 1;
    for (size_t k = 0; k < i_ && k < t_.size(); k++) {
      if (t_[k] == '\n') ligne++, colonne = 1;
      else if ((static_cast<unsigned char>(t_[k]) & 0xC0) != 0x80) colonne++;  // un caractère, pas un octet
    }
    e_ = {ligne, colonne, message};
    return false;
  }
  void espaces() {
    while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\t' || t_[i_] == '\r' || t_[i_] == '\n')) i_++;
  }
  bool mot(const char* m) {
    size_t n = std::char_traits<char>::length(m);
    if (t_.compare(i_, n, m) != 0) return false;
    i_ += n;
    return true;
  }

  bool valeur(Valeur& v, int profondeur) {
    if (profondeur > 32) return echec("imbrication trop profonde");
    espaces();
    if (i_ >= t_.size()) return echec("fin du fichier inattendue : une valeur manque");
    char c = t_[i_];
    if (c == '{') return objet(v, profondeur);
    if (c == '[') return liste(v, profondeur);
    if (c == '"') return v.type = Valeur::Texte, texte(v.s);
    if (mot("true")) return v.type = Valeur::Booleen, v.b = true, true;
    if (mot("false")) return v.type = Valeur::Booleen, v.b = false, true;
    if (mot("null")) return v.type = Valeur::Nul, true;
    if (c == '-' || (c >= '0' && c <= '9')) return nombre(v);
    if (c == '\'') return echec("les textes s'écrivent entre guillemets droits \" \", pas entre apostrophes");
    return echec(std::string("caractère inattendu « ") + c + " »");
  }

  bool objet(Valeur& v, int profondeur) {
    v.type = Valeur::Objet;
    i_++;
    espaces();
    if (i_ < t_.size() && t_[i_] == '}') return i_++, true;
    for (;;) {
      espaces();
      if (i_ < t_.size() && t_[i_] == '\'')
        return echec("les noms s'écrivent entre guillemets droits \" \", pas entre apostrophes");
      if (i_ >= t_.size() || t_[i_] != '"') return echec("un nom de champ entre guillemets est attendu");
      std::string cle;
      if (!texte(cle)) return false;
      espaces();
      if (i_ >= t_.size() || t_[i_] != ':') return echec("« : » est attendu après le nom « " + cle + " »");
      i_++;
      Valeur w;
      if (!valeur(w, profondeur + 1)) return false;
      v.cles.push_back(cle);
      v.valeurs.push_back(std::move(w));
      espaces();
      if (i_ < t_.size() && t_[i_] == ',') {
        i_++;
        espaces();
        if (i_ < t_.size() && t_[i_] == '}') return echec("virgule en trop avant « } »");
        continue;
      }
      if (i_ < t_.size() && t_[i_] == '}') return i_++, true;
      return echec("« , » ou « } » est attendu (une virgule manque peut-être)");
    }
  }

  bool liste(Valeur& v, int profondeur) {
    v.type = Valeur::Liste;
    i_++;
    espaces();
    if (i_ < t_.size() && t_[i_] == ']') return i_++, true;
    for (;;) {
      Valeur w;
      if (!valeur(w, profondeur + 1)) return false;
      v.elements.push_back(std::move(w));
      espaces();
      if (i_ < t_.size() && t_[i_] == ',') {
        i_++;
        espaces();
        if (i_ < t_.size() && t_[i_] == ']') return echec("virgule en trop avant « ] »");
        continue;
      }
      if (i_ < t_.size() && t_[i_] == ']') return i_++, true;
      return echec("« , » ou « ] » est attendu (une virgule manque peut-être)");
    }
  }

  static void utf8(std::string& s, unsigned cp) {
    if (cp < 0x80) s += char(cp);
    else if (cp < 0x800) s += char(0xC0 | (cp >> 6)), s += char(0x80 | (cp & 0x3F));
    else if (cp < 0x10000)
      s += char(0xE0 | (cp >> 12)), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F));
    else
      s += char(0xF0 | (cp >> 18)), s += char(0x80 | ((cp >> 12) & 0x3F)), s += char(0x80 | ((cp >> 6) & 0x3F)),
          s += char(0x80 | (cp & 0x3F));
  }

  bool hex4(unsigned& cp) {
    if (i_ + 4 > t_.size()) return echec("séquence \\u incomplète");
    cp = 0;
    for (int k = 0; k < 4; k++) {
      char c = t_[i_++];
      cp <<= 4;
      if (c >= '0' && c <= '9') cp |= unsigned(c - '0');
      else if (c >= 'a' && c <= 'f') cp |= unsigned(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') cp |= unsigned(c - 'A' + 10);
      else return echec("séquence \\u invalide");
    }
    return true;
  }

  bool texte(std::string& s) {
    i_++;  // guillemet ouvrant
    for (;;) {
      if (i_ >= t_.size()) return echec("texte non terminé : un guillemet fermant manque");
      char c = t_[i_++];
      if (c == '"') return true;
      if (c == '\n') return echec("texte non terminé sur cette ligne : un guillemet fermant manque");
      if (c != '\\') {
        s += c;
        continue;
      }
      if (i_ >= t_.size()) return echec("texte non terminé");
      char e = t_[i_++];
      switch (e) {
        case '"': s += '"'; break;
        case '\\': s += '\\'; break;
        case '/': s += '/'; break;
        case 'b': s += '\b'; break;
        case 'f': s += '\f'; break;
        case 'n': s += '\n'; break;
        case 'r': s += '\r'; break;
        case 't': s += '\t'; break;
        case 'u': {
          unsigned cp;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp < 0xDC00 && t_.compare(i_, 2, "\\u") == 0) {  // paire de substitution
            i_ += 2;
            unsigned bas;
            if (!hex4(bas)) return false;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (bas - 0xDC00);
          }
          utf8(s, cp);
          break;
        }
        default:
          return echec(std::string("barre oblique inverse suivie de « ") + e +
                       " » : pour un chemin Windows, doublez-la (C:\\\\Dossier)");
      }
    }
  }

  bool nombre(Valeur& v) {
    size_t debut = i_;
    if (t_[i_] == '-') i_++;
    while (i_ < t_.size() && ((t_[i_] >= '0' && t_[i_] <= '9') || t_[i_] == '.' || t_[i_] == 'e' || t_[i_] == 'E' ||
                              t_[i_] == '+' || t_[i_] == '-'))
      i_++;
    std::string n = t_.substr(debut, i_ - debut);
    char* fin = nullptr;
    v.type = Valeur::Nombre;
    v.n = std::strtod(n.c_str(), &fin);
    if (!fin || *fin) return i_ = debut, echec("nombre invalide « " + n + " »");
    return true;
  }
};
}  // namespace detail

// Lit un document JSON complet. En cas d'erreur, `erreur` donne la ligne, la colonne et la cause.
inline bool lire(const std::string& texte, Valeur& sortie, Erreur& erreur) {
  return detail::Lecteur(texte, erreur).document(sortie);
}

}  // namespace json
