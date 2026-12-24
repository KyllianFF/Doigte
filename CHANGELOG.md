# Journal des versions

Ce fichier suit [Keep a Changelog](https://keepachangelog.com/fr/1.1.0/) et le [versionnage sémantique](https://semver.org/lang/fr/).

## [Non publié]

## [0.1.9] - 2026-12-24

### Ajouté
- Pincer un onglet ne ferme que cet onglet, dans Chrome, Edge, Brave, Opera, Vivaldi, Firefox, l'Explorateur, le Terminal et le Bloc-notes. Un onglet n'est jamais fermé de force, et deux doigts font toujours défiler la barre d'onglets. L'option « Pincer un onglet ne ferme que lui » est dans Général.

### Modifié
- Dans le Terminal, pincer sur un onglet fermait toute la fenêtre : seul l'onglet se ferme.

## [0.1.8] - 2026-12-23

### Corrigé
- Les gestes ne cessent plus d'être reconnus par moments. Après un clic tenu ou une fenêtre déplacée avec deux doigts sur le pavé, Doigté pouvait rester sourd jusqu'à ce que deux doigts se lèvent exactement en même temps (défaut apparu en 0.1.6).
- Une fenêtre qui disparaît pendant son déplacement ne bloque plus les gestes.

### Ajouté
- Le site et le README renvoient vers Doigté sur le Microsoft Store.

## [0.1.7] - 2026-12-21

### Ajouté
- Les macros se créent et se modifient dans l'éditeur de geste, action « Suite d'actions » : chaque étape a son propre « Que voulez-vous faire ? », les étapes s'enregistrent en les faisant et la macro s'essaie sans quitter l'éditeur. L'assistant à part et le bouton « Nouvelle macro » disparaissent : une macro se crée avec « Nouveau geste ».
- 43 actions Windows rangées en cinq catégories (son et musique, fenêtres et bureaux, captures, Windows, navigateur et documents), pour l'action d'un geste comme pour une étape de macro.
- Les étapes d'une macro se réordonnent en les glissant par leur poignée.
- Les listes déroulantes suivent le style et le thème de l'interface.
- Refonte de la mise en page (thème, couleurs et polices inchangés) :
  - Mes gestes : chaque ligne en quatre colonnes alignées (geste, flèche, action, interrupteur) ; recherche et boutons sur une ligne qui passe à la ligne sans chevauchement ; la version en clair sous le nom.
  - Éditeur : l'aperçu reste visible en défilant, le pied (Supprimer, Annuler, Enregistrer) est une barre fixe en bas de la vue, dans la continuité du panneau, les étapes s'ouvrent en glissant, les actions ont toutes la même hauteur, les mouvements sont centrés.
  - Les messages (conflit, zone, étape à compléter) s'affichent sous la section qu'ils concernent ; un conflit qui apparaît se signale par une courte secousse, un geste reconnu par une impulsion.
  - Macro : le film marque l'étape ouverte et l'ouvre au clic ; les outils d'une étape sont rangés en trois groupes (déplacer, délai, supprimer).
- Version Microsoft Store (paquet MSIX) : les mêmes programmes reconnaissent qu'ils sont installés par le Store. Le démarrage avec Windows passe par la tâche de démarrage du paquet, les mises à jour par le Store, et les données vont dans le dossier du paquet. Le mode administrateur n'existe pas dans cette version, car le Store n'accepte pas d'élévation.
- Site public : https://kyllianff.github.io/Doigte/ et sa politique de confidentialité.
- Essai avec un débutant (Général › Aider le projet) : l'accueil en mode mesuré note, pour chaque geste, les essais, le temps, l'astuce vue et le geste passé, puis prépare un résumé anonyme à partager dans le formulaire « Essai avec un débutant ». Protocole dans docs/NOVICES.md.

### Corrigé
- Win+L verrouille enfin la session depuis un geste ou une macro : Windows ignore ce raccourci quand il est simulé, Doigté utilise maintenant la fonction de verrouillage de Windows.
- Saisie d'un raccourci : la touche Win est prise en compte, et la combinaison est retenue pendant la saisie (plus de menu Démarrer, d'Alt+Tab ni d'Alt+F4 par erreur). Seuls Win+L et Ctrl+Alt+Suppr restent à Windows.
- Enregistrement d'une macro : Win appuyé seul (menu Démarrer) devient une étape ; l'étape suivante attend que le menu soit ouvert.
- Macro : l'application ouverte par une étape passe au premier plan avant l'étape suivante, au lieu de rester derrière.
- Fenêtre étroite : la phrase et l'aperçu de l'éditeur ne passent plus par-dessus les étapes en défilant.
- Les noms des gestes ne débordent plus de leur bouton.
- Barre de titre : Réduire et Fermer touchent le bord haut de la fenêtre, sans bande ni liseré au-dessus, et Fermer épouse son coin arrondi.
- Éditeur : seul le dessin du pavé capte le geste et bloque le défilement, plus tout l'encadré « Geste ».
- Éditeur : après un choix (endroit, geste, action), l'étape suivante s'ouvre après un court délai, le temps de voir ce qui est choisi.
- Effet de transparence (Mica) : Doigté suit l'état réel des effets de Windows, qui peut les couper sans changer le réglage (économiseur d'énergie) ; la fenêtre ne garde plus alors un fond gris et plat.

## [0.1.6] - 2026-12-20

### Corrigé
- Déplacer ou redimensionner une fenêtre au pavé ne déclenche plus de geste Doigté : pendant un déplacement, ou tant qu'un bouton est enfoncé (clic tenu, sélection, clic droit), rien n'est pris jusqu'à ce que tous les doigts se lèvent.

## [0.1.5] - 2026-12-20

### Ajouté
- Une question en attente (« Enregistrer les modifications ? ») est ramenée devant quand on pince ou double-pince : rien n'est fermé ni forcé tant qu'elle attend.
- Veille et reprise suivies : le geste en cours est annulé à la mise en veille, l'abonnement au pavé est refait et mesuré à la reprise.
- Si la description du pavé change (pilote mis à jour), Doigté se met en pause et l'explique au lieu de mal lire les doigts.
- Un écran branché, débranché ou tourné pendant un geste annule ce geste.
- Programme de test bêta : protocole des cinq tests bloquants (docs/BETA.md) et formulaire « Rapport de test bêta ».
- Quatre glissements en diagonale : en haut à gauche, en haut à droite, en bas à gauche, en bas à droite (entre 30° et 60°). Reconnus seulement si une règle les utilise, pour ne rien changer aux gestes existants.

### Modifié
- L'assistant de macros reprend le cadre de l'éditeur de geste : la phrase et le film des étapes à gauche, les six étapes numérotées à droite, des tuiles visuelles.
- « Agrandir » ne s'affiche plus sur une fenêtre qui ne s'agrandit pas (dont les réglages de Doigté).

### Corrigé
- Les statistiques anonymes disaient « pas encore de geste » tant que Doigté tournait : ses journaux sont désormais lisibles pendant qu'il écrit.
- Plus de menu « Retour, Actualiser, Enregistrer sous… » au clic droit dans la fenêtre de réglages.
- Une bande blanche pouvait apparaître en haut de la fenêtre de réglages quand elle devenait active ou inactive.

## [0.1.4] - 2026-12-20

### Modifié
- La fenêtre de réglages a sa propre barre de titre, aux couleurs de l'interface, avec seulement Réduire et Fermer.
- Elle ne dépasse plus 1280 × 900 (à 100 %) et ne s'agrandit plus : l'interface n'est pas faite pour tout un grand écran.

## [0.1.3] - 2026-12-20

### Modifié
- Nouvel éditeur de geste, plus visuel : un aperçu animé montre où le geste commence, vos doigts et la fenêtre qui se déplace ; trois étapes (Où, Geste, Action) dont une seule est ouverte, avec des zones en miniature, des moitiés et quarts d'écran à cliquer comme les dispositions de Windows, et une réglette pour rétrécir (40 à 90 %).

## [0.1.2] - 2026-12-20

### Ajouté
- Six actions de fenêtre : en haut à gauche, en haut à droite, en bas à gauche, en bas à droite, centrer, rétrécir (une colonne de lecture centrée, de 50 à 80 % de la largeur de l'écran). Refaire le même geste rend la taille d'avant.
- Mises à jour automatiques, sur option (Général › Mises à jour) : les versions signées par le projet s'installent seules après 2 minutes sans clavier ni pavé, sans invite de Windows.

### Modifié
- Mica sous toute la fenêtre, comme les Paramètres de Windows 11 : le contenu repose sur un calque translucide, sans cassure avec le menu et l'en-tête.

## [0.1.1] - 2026-12-20

### Ajouté
- Statistiques anonymes sur demande (Général › Aider le projet) : un résumé en nombres, sans programme, fenêtre ni règle, à relire puis à partager dans un ticket GitHub. Rien n'est envoyé tout seul.
- KyllianFF comme éditeur : dans Applications installées et dans les propriétés des fichiers (version, description, droits).

## [0.1.0] - 2026-12-20

Première version publique.

### Ajouté
- Gestes à 2, 3, 4 ou 5 doigts sur le pavé tactile : glisser, pincer, écarter, double pincement, toucher, toucher long, selon l'endroit (barre de titre, plein écran, barre des tâches, bureau, applications).
- Actions : agrandir, réduire, ancrer à gauche ou à droite, plein écran, fermer, forcer la fermeture, rouvrir, envoyer des touches, lancer un programme, macros.
- Fenêtre de réglages en phrases, avec un éditeur qui reconnaît le geste fait sur le pavé, et un assistant de macros qui enregistre clavier et clics.
- Accueil d'une minute pour découvrir les gestes.
- Filets de sécurité : pause d'urgence (Ctrl + Alt + Échap), pause jusqu'au redémarrage, mode sans échec automatique.
- Mode administrateur, pour agir sur les fenêtres lancées en administrateur.
- Installeur unique, avec désinstallation, et mises à jour vérifiées par signature.

[Non publié]: https://github.com/KyllianFF/Doigte/compare/v0.1.9...HEAD
[0.1.9]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.9
[0.1.8]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.8
[0.1.7]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.7
[0.1.6]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.6
[0.1.5]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.5
[0.1.4]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.4
[0.1.3]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.3
[0.1.2]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.2
[0.1.1]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.1
[0.1.0]: https://github.com/KyllianFF/Doigte/releases/tag/v0.1.0
