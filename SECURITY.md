# Sécurité

## Versions suivies

Seule la dernière version publiée reçoit des correctifs de sécurité.

| Version | Suivie |
|---|---|
| 0.1.x | Oui |

## Signaler une faille

**N'ouvrez pas de ticket public.** Utilisez le signalement privé de GitHub : onglet **Security › Report a vulnerability** du dépôt ([lien direct](https://github.com/KyllianFF/Doigte/security/advisories/new)).

Indiquez la version touchée, les étapes pour reproduire et l'effet obtenu. Vous recevrez une réponse sous 7 jours. Une fois le correctif publié, la faille est décrite dans un avis de sécurité, avec votre nom si vous le souhaitez.

## Ce qui compte comme faille

Par exemple :

- faire ouvrir par Doigté un installeur qui n'est pas signé par l'une des clés du projet ;
- obtenir les droits d'administrateur au moyen de Doigté (mode administrateur, tâches planifiées « Doigte » et « Doigte-MiseAJour », installeur) ;
- faire exécuter une action par une règle ou une macro sans que l'utilisateur l'ait créée ;
- trouver le titre des fenêtres, des mots de passe ou des frappes clavier dans les journaux ou dans les macros enregistrées.

## Le modèle de signature

Le projet n'a pas de certificat Authenticode. Les versions sont signées avec des **clés RSA-3072** propres au projet, toutes deux dans le dépôt et intégrées à chaque Doigté à la compilation :

| Clé publique | Rôle |
|---|---|
| [`cles/doigte-publique.pem`](cles/doigte-publique.pem) | **Principale** : signe chaque version. |
| [`cles/doigte-publique-secours.pem`](cles/doigte-publique-secours.pem) | **Secours** : ne sert que si la principale est perdue ou compromise. |

- **Clés privées :** chiffrées par une phrase de passe, détenues par le seul mainteneur, hors du dépôt. Elles sont rangées séparément, pour qu'un même incident ne touche pas les deux.
- **Chaque release** contient `DoigteInstallation.exe.sig`, sa signature SHA-256. Le manifeste `maj.json` porte l'empreinte et la signature de l'installeur.
- **Le service de mise à jour** n'ouvre un installeur que si son empreinte est la bonne et que sa signature est valable pour l'une des deux clés intégrées. Un Doigté compilé sans clé n'installe aucune mise à jour.

Pour vérifier un téléchargement à la main, suivez le [README](README.md#vérifier-un-téléchargement).

### Si la clé principale est perdue

La version suivante est signée avec la clé de secours. Les Doigté installés l'acceptent, et la mise à jour continue sans intervention. Cette version remplace ensuite la clé principale par une nouvelle paire.

### Si une clé privée est compromise

1. Un avis de sécurité est publié aussitôt sur ce dépôt.
2. Une version signée avec l'**autre** clé est publiée. Elle retire la clé compromise et en ajoute une nouvelle. Les Doigté installés la reçoivent par la mise à jour habituelle.
3. Jusqu'à ce que cette version soit installée, un Doigté fait encore confiance à la clé compromise : installez la mise à jour sans attendre (Général › Mises à jour › Rechercher).

Si les deux clés privées sont perdues ou compromises, la version suivante **doit être installée à la main** depuis les Releases.
