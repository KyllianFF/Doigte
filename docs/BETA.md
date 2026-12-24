# Tester la bêta

Doigté sort de bêta quand **les cinq tests bloquants sont réussis sur trois marques de PC**. Chaque test prend de 10 à 30 minutes. Envoyez vos résultats avec le formulaire [« Rapport de test bêta »](https://github.com/KyllianFF/Doigte/issues/new?template=beta.yml), même partiels.

## Avant de commencer

1. Installez la dernière version depuis les [Releases](https://github.com/KyllianFF/Doigte/releases/latest).
2. Notez la marque et le modèle du PC, et la version de Windows (`winver`).
3. Ouvrez le dossier des journaux : menu de l'icône › Dossier des journaux. Le fichier à lire est `doigte_agent.log`. Les lignes citées ci-dessous y apparaissent telles quelles.
4. Dans le journal, la ligne `Pavé : \\?\HID#VID_xxxx&PID_yyyy…` donne le modèle du pavé tactile. Recopiez `VID_xxxx&PID_yyyy` dans le rapport.

## Test 1 · Batterie faible et veille

1. Activez l'économiseur de batterie, ou attendez 10 % de batterie.
2. Fermez le capot (veille), rouvrez-le, puis faites un geste. Recommencez une vingtaine de fois.
3. Faites une mise en veille prolongée (`shutdown /h`), puis rallumez.
4. Laissez le PC allumé sans y toucher une nuit (8 h).

**Réussi si :**
- après chaque reprise, le premier geste marche ;
- le journal montre `réabonné au pavé en … ms`, puis `premier contact reçu … s après la sortie de veille` ;
- le relevé de nuit reste à 0,0 % d'un cœur sans geste (`conso_minutes.csv`, colonne `pourcent_coeur`, ou le résumé de session).

## Test 2 · Mise à jour de Windows et du pilote du pavé

1. Installez une mise à jour de fonctionnalité de Windows, puis le pilote du pavé proposé par le fabricant (Lenovo Vantage, MyASUS, HP Support Assistant, Dell Update…).
2. Faites les gestes de départ (voir le README) sans réinstaller Doigté.

**Réussi si :**
- les gestes marchent, ou bien Doigté s'est mis en pause en disant « La description du pavé tactile a changé » ;
- dans ce dernier cas, la reprise (Ctrl + Alt + Échap) rend des gestes justes, et le journal montre `Pavé … : description changée` avec l'avant et l'après.

Un geste mal reconnu après la mise à jour, sans pause : **échec**, joignez le journal.

## Test 3 · Barres de titre de toutes sortes

Essayez « pincer » et « glisser vers le haut » sur la barre de titre de : Chrome, Edge, Firefox, VS Code, Teams, Word, Excel, l'Explorateur, Spotify, Discord, Steam, une application du Microsoft Store, une application lancée en administrateur et une application figée.

**Réussi si :**
- chaque barre de titre réagit ; l'application administrateur affiche la bulle ambre (ou agit, en mode administrateur) ;
- les mêmes gestes faits **hors** des barres de titre (au milieu d'une page, sur le bureau) ne font jamais rien qu'ils ne devraient pas ;
- une application figée ne fige pas Doigté ;
- pincer sur un onglet (navigateur, Explorateur, Terminal, Bloc-notes) ne ferme que cet onglet ; pincer à côté, sur la barre de titre, ferme la fenêtre ;
- déplacer ou redimensionner une fenêtre au pavé (clic tenu, ou glisser à deux doigts sur la barre de titre en tenant le clic) ne déclenche jamais de geste ; le journal montre `geste ignoré`.

## Test 4 · Plusieurs écrans

1. Branchez un écran externe : l'interne à 150 %, l'externe à 100 %.
2. Ancrez à gauche et à droite, et dans les quatre coins, sur chaque écran.
3. Débranchez l'écran externe **pendant** un geste, puis tournez un écran et passez en projection dupliquée.

**Réussi si :**
- la fenêtre se place sur l'écran où elle était, sans dépasser d'un pixel ;
- au débranchement, le geste en cours est annulé (`écran changé pendant le geste` dans le journal) et rien ne plante.

## Test 5 · Aucune perte de données

1. Dans Word, tapez du texte sans enregistrer, puis pincez sur la barre de titre. Word demande s'il faut enregistrer.
2. Pincez encore, puis faites le double pincement (forcer).
3. Essayez le double pincement sur le Gestionnaire des tâches, sur une application administrateur et sur l'Explorateur.
4. Commencez un pincement puis rouvrez les doigts avant de les lever.

**Réussi si :**
- à l'étape 2, la question de Word revient devant et Word n'est jamais fermé de force (`ramener la question en attente` dans le journal) ;
- l'Explorateur n'est jamais forcé ;
- l'écran de contrôle de compte (UAC) et l'écran de verrouillage ne réagissent jamais ;
- rouvrir les doigts annule le geste, à chaque fois.

## Envoyer le rapport

Formulaire [« Rapport de test bêta »](https://github.com/KyllianFF/Doigte/issues/new?template=beta.yml). Joignez `doigte_agent.log`, après l'avoir relu : il contient le nom des programmes, jamais le titre des fenêtres.
