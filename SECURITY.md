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

- faire ouvrir par Doigté un installeur qui n'est pas signé par la clé du projet ;
- obtenir les droits d'administrateur au moyen de Doigté (mode administrateur, tâche planifiée, installeur) ;
- faire exécuter une action par une règle ou une macro sans que l'utilisateur l'ait créée ;
- trouver le titre des fenêtres, des mots de passe ou des frappes clavier dans les journaux ou dans les macros enregistrées.

## Le modèle de signature

Le projet n'a pas de certificat Authenticode. Les versions sont signées avec une **clé RSA-3072** propre au projet :

- **Clé publique :** [`cles/doigte-publique.pem`](cles/doigte-publique.pem), dans le dépôt. Elle est aussi intégrée à chaque Doigté à la compilation.
- **Clé privée :** chiffrée par une phrase de passe. Seul le mainteneur la détient, hors du dépôt.
- **Chaque release** contient `DoigteInstallation.exe.sig`, sa signature SHA-256. Le manifeste `maj.json` porte l'empreinte et la signature de l'installeur.
- **Le service de mise à jour** n'ouvre un installeur que si son empreinte et sa signature sont valables pour la clé intégrée. Un Doigté compilé sans clé n'installe aucune mise à jour.

Pour vérifier un téléchargement à la main, suivez le [README](README.md#vérifier-un-téléchargement).

### Si la clé privée est compromise

1. Un avis de sécurité est publié aussitôt sur ce dépôt.
2. Une nouvelle paire de clés est créée, et `cles/doigte-publique.pem` est remplacée.
3. Une nouvelle version, signée avec la nouvelle clé, est publiée. Comme les versions déjà installées ne font confiance qu'à l'ancienne clé, cette version **doit être installée à la main** depuis les Releases.
