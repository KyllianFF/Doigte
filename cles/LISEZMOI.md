# Clés

Les deux clés publiques du projet (RSA-3072) :

| Fichier | Rôle |
|---|---|
| `doigte-publique.pem` | Principale : signe chaque version. |
| `doigte-publique-secours.pem` | Secours : ne sert que si la principale est perdue ou compromise. |

Elles servent à deux choses :

- `build.ps1` les intègre à chaque Doigté, et le service de mise à jour n'accepte qu'un installeur signé par l'une d'elles ;
- chacun peut vérifier un téléchargement avec elles (voir le [README](../README.md#vérifier-un-téléchargement)).

Les clés privées ne sont **jamais** dans ce dépôt. Voir [SECURITY.md](../SECURITY.md#le-modèle-de-signature) pour ce qui se passe si une clé est perdue.
