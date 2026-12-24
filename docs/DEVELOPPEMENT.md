# Doigté : guide de développement

`build.ps1` produit quatre exécutables :

- **`DoigteProto.exe`**, le prototype de console décrit ci-dessous : il affiche tout ce qu'il voit et, par défaut, n'agit pas.
- **`DoigteAgent.exe`**, le premier jalon de la phase Moteur : il tourne sans fenêtre et agit vraiment.
- **`DoigteReglages.exe`**, la fenêtre de réglages : elle modifie `regles.json` et parle à l'agent.
- **`DoigteInstallation.exe`**, l'installeur : un seul fichier à donner, qui contient l'agent et la fenêtre de réglages (voir « L'installeur » ci-dessous).

## L'agent (DoigteAgent.exe)

- **Lancer :** double-cliquer sur `DoigteAgent.exe`. Une bulle « Doigté est prêt » apparaît, puis l'icône Doigté (deux points corail et un arc bleu) reste près de l'horloge, parfois dans les icônes masquées (flèche ^).
- **Pause d'urgence :** `Ctrl + Alt + Échap` met tous les gestes en pause, ou les réactive. L'icône devient grise et une bulle le confirme. Le menu de l'icône propose aussi « Pause d'une heure ».
- **Menu de l'icône** (clic gauche ou droit) : l'état en tête (point vert ou ambre), « Réglages… » (en gras), pause avec son raccourci, pause d'une heure, ouvrir `regles.json`, dossier des journaux, quitter. Menus sombres quand Windows l'est.
- **Bulle d'action :** pendant un geste, une petite étiquette (icône + un ou deux mots) près du pointeur montre l'action, la confirme au relâchement et s'efface en fondu. Elle suit le thème clair ou sombre de Windows et ne touche pas au pointeur. L'ancien pointeur-icône reste disponible dans Réglages › Général › Retour visuel.
- **Un seul Doigté à la fois :** relancer l'agent, ou lancer le prototype pendant qu'il tourne, ne fait rien. `DoigteAgent.exe --quitter` arrête celui qui tourne.
- **Démarrage avec Windows :** `DoigteAgent.exe --demarrage-auto oui` (ou `non` pour retirer). Cela ajoute une entrée au démarrage de votre session (clé `HKCU\...\Run`), sans droits administrateur. Au démarrage de la session, aucune annonce. Doigté n'envoie plus de notification Windows : un toast dans la fenêtre de réglages si elle est ouverte, sinon une bulle près du pointeur pour la pause, la reprise, le lancement et une erreur de regles.json.
- **Journaux** (dans `%APPDATA%\Doigte`, menu de l'icône › « Dossier des journaux ») : `doigte_agent.log` (journal de bord, recommencé au-delà de 1 Mo), `journal_gestes_v4.csv`, `trace_pincements.csv`, `conso_minutes.csv` (processeur, mémoire, gestes et trames de chaque minute) et `resume_sessions.txt` (qui sépare la consommation au repos de celle des minutes avec gestes). Le journal des gestes ne contient plus le titre des fenêtres, seulement le nom du programme.
- **Onglets :** pincer un onglet (navigateurs, Explorateur, Terminal, Bloc-notes : la liste est dans `appliAOnglets`) ne ferme que lui, même au 2e cran. L'onglet est trouvé par UI Automation, seulement dans les 48 px du haut de la fenêtre. Doigté appuie sur son bouton Fermer, sinon fait un clic du milieu, si le pointeur est toujours sur cet onglet. Le geste suit la règle « pincer → fermer » de la barre de titre ; `"fermer_onglet_seul": false` dans `reglages` le coupe.
- **Barre des tâches :** pincer, double pincement et les autres actions de fenêtre visent les fenêtres du bouton survolé (toutes, comme « Fermer toutes les fenêtres »), retrouvées par l'identifiant d'application que Windows 11 donne au bouton. Hors d'un bouton d'application (zone vide, Démarrer, horloge, icônes près de l'horloge), elles ne font rien : plus de fenêtre « Arrêter Windows ».
- **Fenêtres administrateur :** Windows empêche un programme ordinaire d'agir sur une fenêtre lancée en administrateur (Gestionnaire des tâches, invites admin) : Doigté ne voit même plus le pavé quand une telle fenêtre est devant. Il le signale par une bulle ambre « Fenêtre admin : gestes inactifs », une fois par fenêtre. Le **mode administrateur** (Réglages › Général) lève cette limite : une tâche planifiée « Doigte » lance Doigté avec les droits les plus élevés à l'ouverture de session (Windows demande une confirmation, une seule fois) ; « Lancer avec Windows » reste en relais : tout Doigté lancé avec les droits normaux (ouverture de session, double-clic) lance la tâche puis s'efface, et un Doigté administrateur remplace un Doigté normal déjà lancé. Général › Fenêtres administrateur montre l'état réel (en administrateur, ou activé mais droits normaux avec « Relancer en administrateur », dernier lancement par la tâche) ; une tâche supprimée retire le mode. En mode administrateur, ce que Doigté ouvre (programme d'un geste, réglages, Bloc-notes) s'ouvre quand même avec les droits normaux.

## L'installeur (DoigteInstallation.exe)

Un seul fichier à donner : il contient `DoigteAgent.exe` et `DoigteReglages.exe`. C'est une boîte de dialogue de Windows en trois pages : choix, travail, fin.

- **Installer :** double-cliquer. La case « Lancer Doigté à l'ouverture de session » est cochée la première fois ; ensuite, elle reprend le choix actuel. « Installer » porte le bouclier de Windows : l'autorisation d'administrateur n'est demandée qu'à ce moment-là.
- **Ce qui est installé :** les programmes dans `C:\Program Files\Doigte` (avec `DoigteDesinstallation.exe`), un raccourci « Doigté » dans le menu Démarrer pour tous les comptes, et une entrée dans Paramètres › Applications installées. Les gestes et les journaux restent dans `%APPDATA%\Doigte`.
- **Ensuite :** Doigté se lance au niveau normal, et son accueil s'ouvre la première fois. Si Doigté tourne déjà, le relancer (menu Démarrer) ouvre ses réglages.
- **Mettre à jour :** relancer un installeur plus récent. Doigté et sa fenêtre de réglages sont fermés, les fichiers remplacés, puis Doigté est relancé. En mode administrateur, la tâche planifiée est refaite vers le programme installé, et c'est elle qui relance Doigté.
- **Désinstaller :** depuis Applications installées. La case « Supprimer aussi mes gestes et mes journaux » est décochée par défaut. Sont retirés : le mode administrateur (tâche planifiée), le lancement avec Windows, le raccourci, les programmes et l'entrée. Le désinstalleur travaille depuis une copie dans le dossier temporaire, effacée au redémarrage suivant.
- **Sans fenêtre :** `--silencieux` (installation ou mise à jour), et `--desinstaller --silencieux` (la `QuietUninstallString`).
- **Essai sans rien toucher :** `--essai <dossier>`. Programmes, raccourci et données d'essai vont dans ce dossier, et l'entrée sous `HKCU\Software\Doigte\EssaiInstallation`. Pas de droits d'administrateur ; le Doigté qui tourne et le démarrage de Windows ne sont pas touchés.
- **Signature :** pas encore signé. Si la variable `DOIGTE_CERTIFICAT` désigne un certificat `.pfx` (mot de passe dans `DOIGTE_CERTIFICAT_MDP`), `build.ps1` signe l'agent et la fenêtre de réglages avant de les intégrer, puis l'installeur, avec horodatage. Sans signature, Windows SmartScreen avertit au premier lancement (« Informations complémentaires › Exécuter quand même »).
- **Version :** `src\version.h`, affichée dans Applications installées.
- **Mises à jour :** Doigté lit une source (un petit fichier JSON : `version`, `installeur`, `sha256`, `notes`). L'agent la vérifie 30 s après son lancement, puis au plus une fois par jour. S'il y a plus récent, le menu de l'icône propose « Mettre à jour vers 0.1.1… », qui ouvre Général › Mises à jour. Là, « Installer 0.1.1 » télécharge l'installeur et vérifie son empreinte SHA-256 et sa signature par la clé du projet (`cles/doigte-publique.pem`, intégrée par `build.ps1`) avant de l'ouvrir. L'installeur demande lui-même l'accord : rien ne s'installe en silence. La source est le `maj.json` de la dernière release du dépôt, ou `$env:DOIGTE_SOURCE_MAJ` à la compilation. `DoigteProto.exe --verifier-signature fichier fichier.sig cle.pem` vérifie une signature avec le code de l'application. `--test-ancrages` essaie les quarts, centrer et rétrécir sur une vraie fenêtre. `--test-bloquants` vérifie ce que Doigté fait lui-même pour les tests bloquants de la Bêta (veille, pavé changé, question en attente) ; le protocole complet est dans [BETA.md](BETA.md). L'installeur a un mode `--maj-auto` (lancé par la tâche « Doigte-MiseAJour ») pour l'option « Installer automatiquement les mises à jour ». La variable d'environnement du même nom la remplace pour les essais (`file:///` et `http://127.0.0.1` y sont aussi acceptés).

## Les règles (regles.json)

Les gestes ne sont plus écrits dans le code. Ils sont lus dans `regles.json`, dans `%APPDATA%\Doigte` (un Doigté installé dans Program Files ne peut pas écrire à côté de lui). Un `regles.json` laissé à côté de l'exécutable par une version d'avant est repris au premier lancement, puis renommé `regles.json.ancien` : il n'est plus lu. La variable d'environnement `DOIGTE_DONNEES` choisit un autre dossier (essais, version portable). L'agent et le prototype le créent au premier lancement avec les gestes du MVP, donc rien ne change tant qu'on n'y touche pas.

- **Ouvrir :** la fenêtre de réglages le modifie pour vous ; menu de l'icône › « Modifier regles.json à la main » ouvre le Bloc-notes.
- **Réglages généraux :** `"reglages": { "affichage": "bulle", "forcer_fermeture": true, "fermer_onglet_seul": true, "plein_ecran": ["chrome.exe", …] }`, facultatif (valeurs par défaut si absent). `affichage` vaut `bulle`, `pointeur` ou `aucun` ; l'ancien `"pointeur": false` vaut `aucun`.
- **Format :** chaque règle dit « contexte + geste = action ».

  ```json
  { "nom": "Rouvrir l'onglet fermé", "contexte": { "zone": "barre de titre", "application": "chrome.exe" },
    "geste": { "doigts": 3, "mouvement": "glisser", "direction": "bas" },
    "action": { "type": "touches", "valeur": "Ctrl+Maj+T" } }
  ```

  - **Zones :** barre de titre, haut du plein écran, barre des tâches, bureau, application, partout. `"application"` est facultatif (`outlook.exe` ou simplement `Outlook`).
  - **Mouvements :** glisser (avec `direction` : haut, bas, gauche, droite), pincer, pincer-2e-cran, écarter. `doigts` va de 2 à 5 (2 par défaut).
  - **Actions :** agrandir-ou-taille-d-avant, réduire, moitié-gauche, moitié-droite, plein-écran, sortir-plein-écran, fermer, forcer-fermeture, ouvrir-depuis-la-barre, `touches` (avec `valeur` : « Ctrl+Maj+T », « Win+D », « Alt+F4 »…), `lancer` (avec `valeur` : un programme, un document ou une adresse web ; un chemin Windows s'écrit avec des doubles barres `C:\\Outils\\x.exe`) et rien.
  - `"actif": false` éteint une règle sans l'effacer. Les accents et les majuscules sont acceptés.
- **Priorité :** une règle limitée à une application passe avant une règle de zone, qui passe avant « partout ». À égalité, la première du fichier gagne. Sans règle à lui, le 2e cran de pincement fait comme pincer.
- **Deux doigts :** seulement sur la barre de titre, le haut du plein écran, la barre des tâches et le bureau. Une règle à deux doigts dans « application » ou « partout » est refusée, parce que deux doigts y servent à défiler et zoomer.
- **Trois et quatre doigts :** Windows a déjà ses propres gestes (vue des tâches, bureau). Doigté ne peut pas les bloquer : libérez d'abord le geste dans Paramètres › Bluetooth et appareils › Pavé tactile › Gestes à trois / quatre doigts (« Rien »). Le fichier contient un exemple éteint.
- **Relecture :** Doigté relit le fichier au geste qui suit chaque enregistrement et l'annonce par une bulle. En cas d'erreur, il garde les règles d'avant et la bulle donne la ligne, la colonne et la cause.


## La fenêtre de réglages (DoigteReglages.exe)

Elle permet de modifier les gestes sans toucher à `regles.json` à la main. Pour l'ouvrir : menu de l'icône › « Réglages… », ou double-cliquer sur `DoigteReglages.exe`. Elle doit rester dans le même dossier que `DoigteAgent.exe`.

- **Vos gestes :** tous les gestes, rangés par endroit, chacun lu comme une phrase (où · geste → action). Un interrupteur par geste pour l'activer ou le désactiver, et « Modifier ». En haut, l'état de Doigté (actif, en pause, pas lancé) avec un bouton pour le mettre en pause ou le lancer. Un avertissement s'affiche si un geste à 3 ou 4 doigts est actif alors que Windows garde ses propres balayages.
- **Nouveau geste / Modifier :** où (zone, et éventuellement une application, choisie parmi celles qui sont ouvertes), quel geste, que faire.
  - **Reconnaissance du geste :** pointeur sur l'encadré « 2 Geste » (contour bleu, « En écoute »), faites le geste sur le pavé : Doigté ne l'exécute pas, il le décrit à la fenêtre, qui coche le nombre de doigts et le mouvement. Partout ailleurs, y compris sur la barre de titre de la fenêtre de réglages, les gestes agissent normalement. Les balayages à 3 et 4 doigts de Windows, eux, ne peuvent pas être bloqués : l'éditeur le rappelle tant qu'ils ne sont pas réglés sur « Rien ».
  - **Raccourcis :** cliquez dans la case des touches puis appuyez sur la combinaison (Ctrl, Alt, Maj, Win), ou écrivez-la (`Win+D`).
  - **Messages en direct :** refus d'un geste à deux doigts « partout » ou « dans une application », conflit avec un geste existant (« Conflit avec « Agrandir / Restaurer » (Barre de titre) » : l'ancien sera désactivé), priorité d'une règle d'application sur une règle générale, balayages de Windows. Survoler « Enregistrer » grisé en donne la raison.
- **Macros :** une macro est l'action « Suite d'actions » d'un geste : ses étapes se créent, s'enregistrent, se réordonnent et s'essaient dans l'éditeur. Action `macro` dans regles.json : étapes `touches`, `texte`, `attendre`, `afficher`, `lancer`, `cliquer` (bouton retrouvé par son nom). Gestes : glisser, pincer, écarter, double pincement, toucher (moins de 250 ms) et toucher long (700 ms, immobile) ; toucher à 2 doigts est refusé, c'est le clic droit de Windows. L'enregistreur n'écoute le clavier et les clics que pendant l'enregistrement et ignore les mots de passe. `--test-macro` vérifie le format et le lecteur.
- **Filets de sécurité :** `Ctrl+Alt+Échap` ; menu de l'icône « Pause d'une heure » et « Pause jusqu'au redémarrage » (tient même si Doigté est relancé) ; mode sans échec automatique : 3 plantages en 10 minutes ou 3 gestes de fermeture en moins de 5 s coupent pincer et le double pincement, jusqu'à « Réactiver » (bandeau de Mes gestes ou menu de l'icône). `--test-sans-echec` le vérifie.
- **Pavé miroir :** dans l'accueil et l'encadré « 2 Geste », le schéma montre les vrais doigts dès qu'ils touchent le pavé (flux de contacts de l'agent, seulement pendant une capture et le pointeur sur la fenêtre), en vert si le geste est le bon, en ambre sinon, puis revient au modèle animé.
- **Accueil de 60 secondes :** au tout premier lancement, l'agent ouvre la fenêtre de réglages sur l'accueil : six gestes à essayer (agrandir, réduire, moitié d'écran, fermer, plein écran, application bloquée), puis un récapitulatif. Pendant l'accueil, toute la page capte : Doigté reconnaît le geste et dit s'il est réussi, sans rien exécuter. Proposé une seule fois (marques `AccueilPropose` et `AccueilVu` sous `HKCU\Software\Doigte`), puis dans le menu de l'icône (**Découvrir les gestes…**) et dans Général. `DoigteReglages.exe --accueil` l'ouvre directement, y compris dans une fenêtre déjà ouverte.
- **Général :** découvrir les gestes (l'accueil), lancer Doigté avec Windows (l'interrupteur montre ce que Windows fera vraiment : désactivé dans le Gestionnaire des tâches, ou entrée qui lance une autre copie), fenêtres administrateur (mode administrateur), retour visuel (bulle, pointeur ou aucun), fermeture forcée par double pincement, applications où « Écarter » envoie F11 (puces à cocher), et le fichier de règles : **Importer…** (vérifié comme l'agent le lirait, l'ancien gardé dans `regles.json.avant`), **Exporter…**, **Recharger**, ouvrir dans le Bloc-notes, dossier des journaux.
- **Fichier surveillé :** modifié ailleurs (Bloc-notes, copie), la liste se met à jour d'elle-même ; s'il contient une erreur, un bandeau donne la ligne et la colonne, et les interrupteurs se figent jusqu'à correction.
- **Apparence :** claire ou sombre comme Windows (barre de titre comprise), un seul accent bleu, largeur minimale 760 px ; en fenêtre étroite, la barre latérale passe en icônes. Seule la zone de contenu défile (sans rebond) ; ni pincer ni Ctrl + molette ne zooment.
- **Enregistrement :** chaque changement est enregistré tout de suite. La fenêtre vérifie le fichier avec le même code que l'agent avant de l'écrire, le remplace d'un seul bloc, puis prévient l'agent, qui le relit aussitôt. Avant le premier enregistrement d'une session, l'ancien fichier est copié dans `regles.json.avant`.
- **Moteur :** WebView2, fourni avec Windows 11. La fenêtre range ses données de navigateur dans `%LOCALAPPDATA%\Doigte\Reglages`.
- **Diagnostic :** `DoigteReglages.exe --journal` écrit les échanges avec la page et avec l'agent dans `doigte_reglages.log`.

## Le prototype (DoigteProto.exe)

Le prototype sert à vérifier trois choses sur un pavé :

1. **Lecture.** On peut lire les doigts du pavé tactile de précision (Raw Input HID) en arrière-plan.
2. **Reconnaissance.** On peut reconnaître écarter, pincer et glisser à 2 doigts, validés au relâchement.
3. **Bouclier.** On peut empêcher le défilement et le zoom natifs de Windows pendant un geste sur une barre de titre.

Par défaut, il ne modifie aucune fenêtre : il écrit seulement ce qu'il ferait.

## Installer le compilateur (une seule fois)

Le prototype se compile avec MSVC. Il faut Visual Studio Build Tools avec la charge de travail C++ (environ 6 à 8 Go) :

```powershell
winget install --id Microsoft.VisualStudio.BuildTools --override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
```

## Compiler et lancer

```powershell
.\build.ps1  # le kit WebView2 est déjà dans tiers\webview2 : rien à télécharger
```

```powershell
.\bin\DoigteProto.exe
```

Options :

- `--agir` : exécute vraiment les actions (agrandir, F11, réduire, moitiés d'écran, fermeture normale, fermeture forcée, ouvrir depuis la barre des tâches). La fermeture forcée perd le travail non enregistré : faites l'essai sur un Bloc-notes sans importance.
- `--brut` : affiche chaque trame de contacts, pour diagnostiquer un pavé inhabituel.
- `--relance-forcer 0.035` : de combien (en largeurs de pavé) il faut serrer encore, après une pause ou un léger desserrage, dans le même pincement, pour passer au 2e cran (fermeture forcée). Au démarrage, le prototype affiche cette valeur en millimètres ; après chaque pincement, il dit s'il a vu un ou deux serrages. La courbe de l'écart entre les doigts de chaque pincement (toutes les 20 ms) est ajoutée à `trace_pincements.csv`, à côté de l'exécutable.
- `--sans-pointeur` : ne remplace jamais la flèche pendant les gestes.
- `--test-barre` : pour chaque élément de la barre des tâches, les fenêtres que pincer fermerait (rien n'est fermé). Échoue si un élément vise la barre elle-même. Barre masquée automatiquement : le pointeur va un instant au bord pour la faire apparaître.
- `--test-avis` : niveau de droits de Doigté, fenêtres administrateur ouvertes, bulle ambre d'avertissement.
- `--test-lancer` : ouvre puis referme un Bloc-notes par le bureau de Windows, le chemin du mode administrateur pour lancer au niveau normal.
- `--mode-admin oui|non` (avec les droits administrateur, ce que fait la fenêtre de réglages) : crée ou retire la tâche planifiée. `--xml-tache fichier.xml` écrit la définition de la tâche sans rien créer. `--etat-tache` dit si la tâche existe, quel exécutable elle lance, et quand elle l'a fait pour la dernière fois (lecture seule).
- `--test-bulle` : dessine `bulles.png` (chaque bulle d'action en clair et en sombre), puis montre la bulle près de votre pointeur et vérifie qu'elle s'efface seule.
- `--exporter-icones dossier` : écrit `doigte.ico`, les icônes en SVG et `planche-icones.png` depuis `src\icones.h` (à relancer après un changement d'icône, puis recompiler).
- `--test-pointeurs` (option « pointeur ») : dessine `pointeurs.png` (les 12 pointeurs, clair, sombre, taille réelle), puis montre chacun pendant 0,4 s à la place de votre flèche, et vérifie que la flèche et le pointeur « démarrage en cours » reviennent à l'identique.
- `--test-bouclier` : auto-test sans toucher le pavé. Le fil principal est figé 3 s pendant que 30 événements de molette sont envoyés ; le bouclier doit tous les bloquer en moins de 16 ms chacun. À lancer en premier sur chaque nouveau PC.
- `--test-regles` : auto-test des règles, sans toucher le pavé ni aucune fenêtre visible. Il vérifie que les règles par défaut refont exactement les gestes du MVP, la priorité application › zone › partout, les réglages généraux (pointeur, 2e cran, liste F11), les messages d'erreur (virgule manquante, apostrophes, chemin Windows, touche inconnue, deux doigts dans une application…) et la relecture à chaud.
- `--test-echelle` : auto-test sans toucher le pavé. Le prototype ouvre sa propre fenêtre de test et vérifie l'aller-retour de « glisser vers le haut » (moitié, taille normale, agrandie), la réduction directe par « glisser vers le bas », la barre des tâches, la détection du plein écran et les deux crans de fermeture. Sa fenêtre couvre l'écran une fraction de seconde.
- `--rejouer-trace trace_pincements.csv` : sans toucher le pavé, passe chaque pincement enregistré dans la règle actuelle et dit quel cran il aurait donné, à quel moment, et ce qu'aurait fait le relâchement. Les glissements y apparaissent comme des pincements : la courbe ne garde que l'écart entre les doigts, pas leur déplacement.
- `--sonde-barre` : liste ce que le prototype voit sous la ligne médiane de la barre des tâches (nom de chaque bouton et actions acceptées). La barre doit être visible : sans masquage automatique.
- `--sonde-onglet x y [fermer]` : place le pointeur à ce point de l'écran (en pixels) et dit si un onglet y est vu et ce que pincer ferait. Avec `fermer`, rejoue un pincement entier et ferme l'onglet (jamais une fenêtre).
- `--sonde appli.exe [autre.exe…]` : sans toucher le pavé, affiche pour chaque fenêtre visible de ces applications, de 4 à 300 px sous le haut, si le prototype verrait une barre de titre ou l'application. Par exemple : `.\DoigteProto.exe --sonde windowsterminal.exe brave.exe`.
- `--repli` : traite aussi les 32 px du haut d'une fenêtre comme une barre de titre (pour les applications qui ne répondent pas `HTCAPTION`).

Chaque geste est ajouté à `journal_gestes_v4.csv`, dans `%APPDATA%\Doigte` (lisible dans Excel) : zone, application, geste reconnu, écart de départ et déplacement des doigts, événements de molette vus et bloqués, durée, coût d'analyse et temps d'exécution de l'action.

À la sortie (Ctrl+C ou fermeture de la fenêtre), un résumé est ajouté à `resume_sessions.txt` : nombre de trames, coût moyen par trame et part du processeur utilisée.
