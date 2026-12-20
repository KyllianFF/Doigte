// Doigté : le jeu d'icônes, dessiné à l'identique dans la bulle d'action (agent), le menu de l'icône
// et la fenêtre de réglages (reglages.html en garde une copie, à tenir identique).
//
// Grille 24 × 24, trait 1,75, bouts et angles arrondis, monochrome. Chaque icône est une suite de
// primitives séparées par « | » :
//   M… : un chemin SVG absolu (commandes M, L, H, V, C, Z en majuscules) ;
//   o cx cy r : un cercle (trait) ;   d cx cy r : un point plein ;
//   R x y l h r : un rectangle arrondi (trait) ;   F x y l h r : un rectangle arrondi plein.
// À inclure après <gdiplus.h>.
#pragma once
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

struct IconeDoigte {
  const char* nom;
  const char* dessin;
};

inline const IconeDoigte ICONES_DOIGTE[] = {
    // Zones
    {"zone-titre", "R3 4 18 16 2.5|F3 4 18 5 2.5|M3 9H21"},
    {"zone-plein-ecran", "M4 9V4H9|M15 4H20V9|M20 15V20H15|M9 20H4V15"},
    {"zone-taches", "R3 4 18 16 2.5|F3 15 18 5 2.5|M3 15H21"},
    {"zone-bureau", "R3 4 18 16 2.5|F6.5 7.5 3 3 0.8|F6.5 12.5 3 3 0.8|F11.5 7.5 3 3 0.8"},
    {"zone-application", "R3 4 18 16 2.5|M7 9H17|M7 12.5H14|M7 16H11"},
    {"zone-partout", "o12 12 9|M3 12H21|M12 3C8.5 6 8.5 18 12 21|M12 3C15.5 6 15.5 18 12 21"},
    // Gestes (les glissements se composent dans la page : points des doigts + flèche)
    {"geste-pincer", "M4 4L9.5 9.5|M9.5 5V9.5H5|M20 20L14.5 14.5|M14.5 19V14.5H19"},
    {"geste-ecarter", "M9.5 9.5L4 4|M4 8.5V4H8.5|M14.5 14.5L20 20|M20 15.5V20H15.5"},
    {"geste-double-pincement", "M4 4L9.5 9.5|M9.5 5V9.5H5|M20 20L14.5 14.5|M14.5 19V14.5H19|M15 4.5C17.5 4.5 19.5 6.5 19.5 9|M15 7.5C16 7.5 16.5 8 16.5 9"},
    // Actions
    {"agrandir", "R8 4 12 12 2|M4 10V18C4 19.1 4.9 20 6 20H14"},
    {"reduire", "M5 19H19|M12 4V14|M8 10.5L12 14.5L16 10.5"},
    {"ancrer-gauche", "R3 5 18 14 2.5|F3 5 9 14 2.5|M12 5V19"},
    {"ancrer-droite", "R3 5 18 14 2.5|F12 5 9 14 2.5|M12 5V19"},
    {"ancrer-haut-gauche", "R3 5 18 14 2.5|F3 5 9 7 2.5"},
    {"ancrer-haut-droite", "R3 5 18 14 2.5|F12 5 9 7 2.5"},
    {"ancrer-bas-gauche", "R3 5 18 14 2.5|F3 12 9 7 2.5"},
    {"ancrer-bas-droite", "R3 5 18 14 2.5|F12 12 9 7 2.5"},
    {"centrer", "R3 5 18 14 2.5|F8 9 8 6 1.5|M12 5V7|M12 17V19|M3 12H5|M19 12H21"},
    {"retrecir", "R3 5 18 14 2.5|F9 8.5 6 7 1.5|M5 7.5L7 9|M19 7.5L17 9|M5 16.5L7 15|M19 16.5L17 15"},
    {"plein-ecran", "M4 9V4H9|M15 4H20V9|M20 15V20H15|M9 20H4V15"},
    {"sortir-plein-ecran", "M9 4V9H4|M15 4V9H20|M20 15H15V20|M4 15H9V20"},
    {"fermer", "M6 6L18 18|M18 6L6 18"},
    {"forcer", "M4.5 4.5L12.5 12.5|M12.5 4.5L4.5 12.5|M17.5 10L14.5 15.5H19L16 21"},
    {"rouvrir", "M5.5 13C5.5 16.6 8.4 19.5 12 19.5C15.6 19.5 18.5 16.6 18.5 13C18.5 9.4 15.6 6.5 12 6.5H8|M10.5 3.5L7.5 6.5L10.5 9.5"},
    {"touches", "R3 6 18 12 2.5|M7 10H7.01|M10.5 10H10.51|M14 10H14.01|M17 10H17.01|M8 14H16"},
    {"lancer", "M14 4H20V10|M20 4L11 13|M18 14V18C18 19.1 17.1 20 16 20H6C4.9 20 4 19.1 4 18V8C4 6.9 4.9 6 6 6H10"},
    {"rien", "o12 12 8.5|M6 18L18 6"},
    // Interface (menu de l'icône, fenêtre de réglages)
    {"reglages", "M4 7H13|M17 7H20|M4 17H7|M11 17H20|o15 7 2|o9 17 2"},
    {"pause", "M9 6V18|M15 6V18"},
    {"reprendre", "M8 5.5L18.5 12L8 18.5Z"},
    {"horloge", "o12 12 8.5|M12 7.5V12L15 14"},
    {"fichier", "M14 3H7C5.9 3 5 3.9 5 5V19C5 20.1 5.9 21 7 21H17C18.1 21 19 20.1 19 19V8Z|M14 3V8H19"},
    {"dossier", "M3 7C3 5.9 3.9 5 5 5H9.5L11.5 7.5H19C20.1 7.5 21 8.4 21 9.5V17C21 18.1 20.1 19 19 19H5C3.9 19 3 18.1 3 17Z"},
    {"quitter", "M12 3.5V11|M7.5 6.5C5.4 7.9 4 10.3 4 13C4 17.4 7.6 21 12 21C16.4 21 20 17.4 20 13C20 10.3 18.6 7.9 16.5 6.5"},
    {"importer", "M12 4V15|M7.5 10.5L12 15L16.5 10.5|M4 17V19C4 20.1 4.9 21 6 21H18C19.1 21 20 20.1 20 19V17"},
    {"exporter", "M12 15V4|M7.5 8.5L12 4L16.5 8.5|M4 17V19C4 20.1 4.9 21 6 21H18C19.1 21 20 20.1 20 19V17"},
    {"recharger", "M19.5 12C19.5 16.1 16.1 19.5 12 19.5C7.9 19.5 4.5 16.1 4.5 12C4.5 7.9 7.9 4.5 12 4.5C14.6 4.5 16.9 5.8 18.2 7.8|M18.5 3.5V8H14"},
    {"coche", "M5 12.5L10 17.5L19 7"},
    {"alerte", "M10.3 4.6C11 3.4 13 3.4 13.7 4.6L20.8 17C21.5 18.2 20.6 19.7 19.2 19.7H4.8C3.4 19.7 2.5 18.2 3.2 17Z|M12 9.5V13.5|M12 16.5H12.01"},
    {"plus", "M12 5V19|M5 12H19"},
};

inline const char* dessinIcone(const char* nom) {
  for (const IconeDoigte& i : ICONES_DOIGTE)
    if (!strcmp(i.nom, nom)) return i.dessin;
  return "";
}

// Dessine une icône de la grille 24 dans un carré de « taille » pixels, en (x, y).
inline void dessinerIconeDoigte(Gdiplus::Graphics& g, const char* nom, Gdiplus::Color couleur, float x, float y,
                                float taille, float epaisseur = 1.75f) {
  using namespace Gdiplus;
  const float k = taille / 24.0f;
  Pen pen(couleur, epaisseur * k);
  pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
  pen.SetLineJoin(LineJoinRound);
  SolidBrush plein(couleur);
  auto X = [&](float v) { return x + v * k; };
  auto Y = [&](float v) { return y + v * k; };
  std::string tout = dessinIcone(nom);
  size_t debut = 0;
  while (debut <= tout.size()) {
    size_t fin = tout.find('|', debut);
    std::string p = tout.substr(debut, fin == std::string::npos ? std::string::npos : fin - debut);
    debut = fin == std::string::npos ? tout.size() + 1 : fin + 1;
    if (p.empty()) continue;
    const char* s = p.c_str();
    char op = *s;
    std::vector<float> n;
    auto lireNombres = [&](const char* q) {
      n.clear();
      while (*q) {
        while (*q == ' ' || *q == ',') q++;
        if (!*q) break;
        char* e = nullptr;
        float v = strtof(q, &e);
        if (e == q) break;
        n.push_back(v);
        q = e;
      }
    };
    if (op == 'o' || op == 'd') {
      lireNombres(s + 1);
      if (n.size() < 3) continue;
      RectF r(X(n[0] - n[2]), Y(n[1] - n[2]), 2 * n[2] * k, 2 * n[2] * k);
      if (op == 'o') g.DrawEllipse(&pen, r);
      else g.FillEllipse(&plein, r);
      continue;
    }
    if (op == 'R' || op == 'F') {
      lireNombres(s + 1);
      if (n.size() < 5) continue;
      float rx = X(n[0]), ry = Y(n[1]), rl = n[2] * k, rh = n[3] * k, ra = std::max(0.01f, n[4] * k), d = 2 * ra;
      GraphicsPath c;
      c.AddArc(rx, ry, d, d, 180, 90);
      c.AddArc(rx + rl - d, ry, d, d, 270, 90);
      c.AddArc(rx + rl - d, ry + rh - d, d, d, 0, 90);
      c.AddArc(rx, ry + rh - d, d, d, 90, 90);
      c.CloseFigure();
      if (op == 'R') g.DrawPath(&pen, &c);
      else g.FillPath(&plein, &c);
      continue;
    }
    // Chemin : M L H V C Z, coordonnées absolues.
    GraphicsPath chemin;
    float cx = 0, cy = 0, departX = 0, departY = 0;
    const char* q = s;
    char cmd = 0;
    auto nombre = [&](float& v) {
      while (*q == ' ' || *q == ',') q++;
      char* e = nullptr;
      v = strtof(q, &e);
      bool ok = e != q;
      q = e;
      return ok;
    };
    while (*q) {
      while (*q == ' ' || *q == ',') q++;
      if (!*q) break;
      if (strchr("MLHVCZ", *q)) cmd = *q++;
      float a, b, c2, d2, e2, f2;
      if (cmd == 'M' && nombre(a) && nombre(b)) { chemin.StartFigure(); cx = departX = a; cy = departY = b; cmd = 'L'; }
      else if (cmd == 'L' && nombre(a) && nombre(b)) { chemin.AddLine(X(cx), Y(cy), X(a), Y(b)); cx = a; cy = b; }
      else if (cmd == 'H' && nombre(a)) { chemin.AddLine(X(cx), Y(cy), X(a), Y(cy)); cx = a; }
      else if (cmd == 'V' && nombre(a)) { chemin.AddLine(X(cx), Y(cy), X(cx), Y(a)); cy = a; }
      else if (cmd == 'C' && nombre(a) && nombre(b) && nombre(c2) && nombre(d2) && nombre(e2) && nombre(f2)) {
        chemin.AddBezier(X(cx), Y(cy), X(a), Y(b), X(c2), Y(d2), X(e2), Y(f2));
        cx = e2; cy = f2;
      } else if (cmd == 'Z') { chemin.CloseFigure(); cx = departX; cy = departY; cmd = 0; }
      else break;  // dessin mal formé : on s'arrête là
    }
    // Un « point » (segment de longueur 0,01) se dessine comme un rond grâce aux bouts arrondis.
    g.DrawPath(&pen, &chemin);
  }
}

// Le logo de Doigté (refonte) : un pavé tactile anthracite, deux traces de geste parallèles
// qui montent vers la droite, un point bleu à l'endroit du toucher. En pause : tracés gris, point ambre.
inline void dessinerLogoDoigte(Gdiplus::Graphics& g, float x, float y, float taille, bool pause) {
  using namespace Gdiplus;
  const float k = taille / 64.0f;
  GraphicsPath fond;
  float r = 15 * k, d = 2 * r;
  fond.AddArc(x, y, d, d, 180, 90);
  fond.AddArc(x + taille - d, y, d, d, 270, 90);
  fond.AddArc(x + taille - d, y + taille - d, d, d, 0, 90);
  fond.AddArc(x, y + taille - d, d, d, 90, 90);
  fond.CloseFigure();
  SolidBrush anthracite(Color(255, 20, 23, 31));
  g.FillPath(&anthracite, &fond);
  // En 16 à 24 px (barre des tâches, zone de notification), un trait plus épais reste lisible.
  Pen trace(pause ? Color(255, 120, 128, 140) : Color(255, 236, 238, 242), (taille <= 24 ? 7.5f : 6.0f) * k);
  trace.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
  // Deux traces parallèles : un glissement à deux doigts, vers le haut et la droite.
  g.DrawBezier(&trace, x + 17 * k, y + 42 * k, x + 24 * k, y + 39 * k, x + 33 * k, y + 31 * k, x + 41 * k, y + 18 * k);
  g.DrawBezier(&trace, x + 26 * k, y + 50 * k, x + 33 * k, y + 47 * k, x + 42 * k, y + 39 * k, x + 50 * k, y + 26 * k);
  SolidBrush point(pause ? Color(255, 217, 119, 6) : Color(255, 79, 131, 241));
  g.FillEllipse(&point, x + 10 * k, y + 37 * k, 12 * k, 12 * k);
}

// --- Les mêmes icônes en SVG : pour la page des réglages (injectées à la compilation) et l'export ---
inline std::string svgPrimitives(const char* nom) {
  std::string tout = dessinIcone(nom), r;
  size_t debut = 0;
  while (debut <= tout.size()) {
    size_t fin = tout.find('|', debut);
    std::string p = tout.substr(debut, fin == std::string::npos ? std::string::npos : fin - debut);
    debut = fin == std::string::npos ? tout.size() + 1 : fin + 1;
    if (p.empty()) continue;
    float n[5] = {};
    if (p[0] == 'o' || p[0] == 'd') {
      sscanf_s(p.c_str() + 1, "%f %f %f", &n[0], &n[1], &n[2]);
      char b[160];
      snprintf(b, sizeof b, "<circle cx=\"%g\" cy=\"%g\" r=\"%g\"%s/>", n[0], n[1], n[2],
               p[0] == 'd' ? " fill=\"currentColor\" stroke=\"none\"" : "");
      r += b;
    } else if (p[0] == 'R' || p[0] == 'F') {
      sscanf_s(p.c_str() + 1, "%f %f %f %f %f", &n[0], &n[1], &n[2], &n[3], &n[4]);
      char b[200];
      snprintf(b, sizeof b, "<rect x=\"%g\" y=\"%g\" width=\"%g\" height=\"%g\" rx=\"%g\"%s/>", n[0], n[1], n[2], n[3], n[4],
               p[0] == 'F' ? " fill=\"currentColor\" stroke=\"none\"" : "");
      r += b;
    } else {
      r += "<path d=\"" + p + "\"/>";
    }
  }
  return r;
}

inline std::string svgIcone(const char* nom) {
  return "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" viewBox=\"0 0 24 24\" fill=\"none\" "
         "stroke=\"currentColor\" stroke-width=\"1.75\" stroke-linecap=\"round\" stroke-linejoin=\"round\">" +
         svgPrimitives(nom) + "</svg>";
}

inline std::string svgLogo(bool pause) {
  return std::string("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"64\" height=\"64\" viewBox=\"0 0 64 64\">"
                     "<rect width=\"64\" height=\"64\" rx=\"15\" fill=\"#14171F\"/>"
                     "<g fill=\"none\" stroke=\"") + (pause ? "#78808C" : "#ECEEF2") +
         "\" stroke-width=\"6\" stroke-linecap=\"round\">"
         "<path d=\"M17 42C24 39 33 31 41 18\"/><path d=\"M26 50C33 47 42 39 50 26\"/></g>"
         "<circle cx=\"16\" cy=\"43\" r=\"6\" fill=\"" + (pause ? "#D97706" : "#4F83F1") + "\"/></svg>";
}

// Table JavaScript { nom: "<path …/>…" } pour la page des réglages.
inline std::string iconesEnJs() {
  auto echapper = [](const std::string& s) {
    std::string r;
    for (char c : s) { if (c == '"' || c == '\\') r += '\\'; r += c; }
    return r;
  };
  std::string r = "{";
  for (const IconeDoigte& i : ICONES_DOIGTE) r += std::string("\"") + i.nom + "\":\"" + echapper(svgPrimitives(i.nom)) + "\",";
  r += "\"logo\":\"" + echapper(svgLogo(false)) + "\",\"logo-pause\":\"" + echapper(svgLogo(true)) + "\"}";
  return r;
}
