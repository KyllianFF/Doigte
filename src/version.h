// Doigté : le numéro de version, lu par l'installeur (« Applications installées ») et par les mises à jour.
#pragma once
#define DOIGTE_VERSION_A "0.1.0"
#define DOIGTE_LARGE2(x) L##x
#define DOIGTE_LARGE(x) DOIGTE_LARGE2(x)
#define DOIGTE_VERSION DOIGTE_LARGE(DOIGTE_VERSION_A)
