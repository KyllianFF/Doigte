// Doigté : le numéro de version, lu par l'installeur (« Applications installées »), les mises à jour et les
// propriétés des fichiers (versioninfo.rc2). Les quatre nombres de DOIGTE_VERSION_NUM suivent DOIGTE_VERSION_A.
#pragma once
#define DOIGTE_VERSION_A "0.1.1"
#define DOIGTE_VERSION_NUM 0, 1, 1, 0
#define DOIGTE_EDITEUR_A "KyllianFF"
#ifndef RC_INVOKED
#define DOIGTE_LARGE2(x) L##x
#define DOIGTE_LARGE(x) DOIGTE_LARGE2(x)
#define DOIGTE_VERSION DOIGTE_LARGE(DOIGTE_VERSION_A)
#define DOIGTE_EDITEUR DOIGTE_LARGE(DOIGTE_EDITEUR_A)
#endif
