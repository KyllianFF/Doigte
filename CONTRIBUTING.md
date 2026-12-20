# Contribuer à Doigté

Merci de votre aide. Ce guide dit quoi envoyer et comment, pour que chaque contribution puisse être reprise vite.

## Signaler un bogue

Ouvrez un [ticket « Bogue »](https://github.com/KyllianFF/Doigte/issues/new?template=bogue.yml) avec :

- la version de Doigté (Général › Mises à jour) et de Windows (`winver`) ;
- le modèle du PC ou du pavé tactile ;
- le geste fait, l'endroit (barre de titre, barre des tâches…), ce qui était attendu, ce qui s'est passé ;
- si possible, `doigte_agent.log` et `journal_gestes_v4.csv` (menu de l'icône › Dossier des journaux).

Ces journaux ne contiennent jamais le titre de vos fenêtres, mais ils contiennent le nom des programmes. Relisez-les avant de les joindre.

Une faille de sécurité ne doit pas faire l'objet d'un ticket public : voir [SECURITY.md](SECURITY.md).

## Proposer une idée

Ouvrez un [ticket « Idée »](https://github.com/KyllianFF/Doigte/issues/new?template=idee.yml). Décrivez le besoin (« je veux fermer un onglet sans viser la croix ») avant la solution : un autre geste existant peut déjà y répondre.

## Proposer une modification

1. Pour un changement important, ouvrez d'abord un ticket et attendez qu'on s'accorde sur l'approche.
2. Créez une branche depuis `main` : `correctif/…` ou `ajout/…`.
3. Compilez avec `.\build.ps1` (voir le [guide de développement](docs/DEVELOPPEMENT.md#installer-le-compilateur-une-seule-fois)).
4. Lancez les auto-tests. Tous doivent afficher « RÉUSSI » :

   ```powershell
   foreach ($t in '--test-regles','--test-toucher','--test-ancrages','--test-bloquants','--test-macro','--test-sans-echec','--test-bouclier') { .\bin\DoigteProto.exe $t }
   ```

5. Pour un changement visible, essayez-le sur un vrai pavé tactile et dites sur quel modèle dans la demande de fusion.
6. Ouvrez une demande de fusion (pull request) vers `main`, en remplissant le modèle.

## Règles du code

- **Français** pour les noms, les commentaires et les textes de l'interface, comme dans le reste du code.
- **C++20, API Windows**, sans bibliothèque externe. Le seul tiers est le SDK WebView2 (`tiers/webview2`).
- **Commentaires** : ils expliquent pourquoi, en particulier quand Windows impose un détour. Ni nom, ni modèle de PC personnel, ni date d'essai.
- **Pas de télémétrie** et aucun envoi réseau, en dehors de la vérification des mises à jour.
- **Textes de l'interface** : phrases courtes, verbes d'action, sans jargon.
- **Une modification par demande de fusion.** Mettez à jour `CHANGELOG.md`, section « Non publié ».

## Messages de commit

Une première ligne courte au présent, qui dit ce qui change : « Ajoute le toucher long à 3 doigts », « Corrige la fermeture depuis la barre des tâches ». Si besoin, une ligne vide puis le pourquoi.

## Versions

Le mainteneur publie les versions et les signe avec la clé du projet ([SECURITY.md](SECURITY.md#le-modèle-de-signature)). Ne joignez jamais de clé, de phrase de passe ni d'exécutable compilé à une contribution.
