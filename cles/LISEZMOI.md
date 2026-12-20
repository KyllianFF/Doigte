# Clés

`doigte-publique.pem` est la clé publique du projet. Elle sert à deux choses :

- `build.ps1` l'intègre à chaque Doigté, et le service de mise à jour ne fait confiance qu'à elle ;
- chacun peut vérifier un téléchargement avec elle (voir le [README](../README.md#vérifier-un-téléchargement)).

La clé privée correspondante n'est **jamais** dans ce dépôt. Pour la procédure, voir [SECURITY.md](../SECURITY.md).
