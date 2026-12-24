# Doigté

Des gestes à plusieurs doigts sur le pavé tactile de Windows pour gérer vos fenêtres : agrandir, ancrer, réduire, fermer, sans viser les petits boutons.

**Site : [kyllianff.github.io/Doigte](https://kyllianff.github.io/Doigte/)** · [Télécharger la dernière version](https://github.com/KyllianFF/Doigte/releases/latest/download/DoigteInstallation.exe) · [Microsoft Store](https://apps.microsoft.com/detail/9P70C2T36TXB)

> **Statut : bêta (0.1).** Testé sur un seul modèle de PC portable. Les retours sont bienvenus : voir [Contribuer](#contribuer).

## Les gestes de départ

Sur la **barre de titre** d'une fenêtre, à deux doigts :

| Geste | Action |
|---|---|
| Glisser vers le haut | Agrandir, ou revenir à la taille d'avant |
| Glisser vers le bas | Réduire |
| Glisser à gauche / à droite | Ancrer sur la moitié de l'écran (ou revenir) |
| Écarter | Plein écran (F11) |
| Pincer | Fermer (sur un onglet : cet onglet seulement) |
| Pincer, marquer une pause, pincer encore | Forcer la fermeture d'une application bloquée |

Sur un **bouton de la barre des tâches** : glisser vers le haut rouvre l'application, pincer la ferme. En **plein écran**, pincer en haut de l'écran en sort.

Tout se change dans la fenêtre de réglages, qui écrit les règles en phrases : « Sur la barre de titre, quand je fais pincer à 2 doigts, alors fermer ». On peut créer ses propres gestes (2 à 5 doigts ; glisser, pincer, écarter, toucher, toucher long) et leur associer une position de fenêtre (moitiés, quarts, centrer, rétrécir), des touches, un programme ou une macro enregistrée.

## Configuration requise

- Windows 11 (Windows 10 non testé).
- Un **pavé tactile de précision** (Paramètres › Bluetooth et appareils › Pavé tactile).
- Le runtime WebView2, déjà présent sur Windows 11, pour la fenêtre de réglages.

## Installer

Le plus simple : [Doigté sur le Microsoft Store](https://apps.microsoft.com/detail/9P70C2T36TXB). Microsoft vérifie et signe cette version, et Windows la met à jour ; elle n'a pas de mode administrateur.

Ou avec l'installeur du projet :

1. Téléchargez `DoigteInstallation.exe` depuis la [dernière release](https://github.com/KyllianFF/Doigte/releases/latest).
2. Lancez-le, puis cliquez sur **Installer**. Windows demande l'accord d'administrateur, car Doigté s'installe dans `C:\Program Files\Doigte`.
3. Doigté démarre près de l'horloge et propose une minute de découverte des gestes.

L'installeur n'a pas de certificat de signature de code (Authenticode), donc Windows SmartScreen affiche « Windows a protégé votre ordinateur ». Pour continuer, cliquez sur **Informations complémentaires › Exécuter quand même**, après avoir vérifié le fichier (ci-dessous).

### Vérifier un téléchargement

Chaque release contient `DoigteInstallation.exe.sig`, sa signature par la clé du projet. Avec OpenSSL (fourni avec [Git pour Windows](https://git-scm.com/download/win)) :

```powershell
openssl dgst -sha256 -verify doigte-publique.pem -signature DoigteInstallation.exe.sig DoigteInstallation.exe
```

`Verified OK` : le fichier est celui publié par le projet. La clé publique est [`cles/doigte-publique.pem`](cles/doigte-publique.pem) ; si la release indique « signé avec la clé de secours », utilisez [`cles/doigte-publique-secours.pem`](cles/doigte-publique-secours.pem). Si PowerShell ne reconnaît pas `openssl`, lancez d'abord `Set-Alias openssl "C:\Program Files\Git\ucrt64\bin\openssl.exe"`.

## Mises à jour

Doigté vérifie une fois par jour s'il existe une nouvelle release. Quand c'est le cas, le menu de l'icône et la page Général › Mises à jour la proposent. Avec l'option « Installer automatiquement les mises à jour » (désactivée par défaut), elle s'installe seule après 2 minutes sans clavier ni pavé, grâce à une tâche planifiée créée par l'installeur. Avant d'ouvrir l'installeur téléchargé, Doigté vérifie son empreinte SHA-256 et sa signature avec les clés publiques intégrées. **Un installeur qui n'est pas signé par une clé du projet n'est jamais ouvert.** Sans l'option automatique, rien ne s'installe sans votre clic.

## Désinstaller

Paramètres › Applications › Applications installées › Doigté › Désinstaller. Vos gestes restent dans `%APPDATA%\Doigte`, sauf si vous cochez « Supprimer aussi mes gestes et mes journaux ».

## Vie privée

Doigté fonctionne entièrement sur votre PC. Il n'envoie rien, à une exception près : la vérification des mises à jour, qui télécharge `maj.json` depuis GitHub. Ses journaux, rangés dans `%APPDATA%\Doigte`, ne contiennent jamais le titre de vos fenêtres.

Pour aider le projet, Général › Aider le projet prépare un résumé anonyme de vos gestes (des nombres par geste et par endroit, sans programme, fenêtre ni règle). Vous le relisez, puis vous décidez de le coller ou non dans un ticket GitHub : Doigté ne l'envoie jamais lui-même.

## Compiler

Avec Visual Studio Build Tools (charge de travail C++) et PowerShell 7 :

```powershell
.\build.ps1
```

Le résultat est dans `bin\`. Les détails sont dans le [guide de développement](docs/DEVELOPPEMENT.md) : options de l'agent, auto-tests, format de `regles.json`.

## Documentation

- [Guide de développement](docs/DEVELOPPEMENT.md) : programmes, format des règles, compilation, auto-tests.
- [Essai avec des débutants](docs/NOVICES.md) : faire passer l'accueil mesuré à quelqu'un qui découvre Doigté, et partager le résultat.
- [Journal des versions](CHANGELOG.md).

## Participer à la bêta

Doigté sort de bêta quand cinq tests bloquants (veille, mises à jour du pilote, barres de titre, plusieurs écrans, aucune perte de données) sont réussis sur trois marques de PC. Le protocole est dans [docs/BETA.md](docs/BETA.md), et le formulaire est [« Rapport de test bêta »](https://github.com/KyllianFF/Doigte/issues/new?template=beta.yml).

## Contribuer

Signalements de bogues, idées et corrections : voir [CONTRIBUTING.md](CONTRIBUTING.md). Pour une faille de sécurité, suivez [SECURITY.md](SECURITY.md) et n'ouvrez pas de ticket public. La participation suit le [code de conduite](CODE_OF_CONDUCT.md).

## Licence

[MIT](LICENSE). Le SDK WebView2 inclus dans `tiers/webview2` est © Microsoft, sous sa [propre licence](tiers/webview2/LICENSE.txt).
