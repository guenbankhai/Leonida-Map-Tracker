# Leonida-Map-Tracker — documentation technique

**Version `1.26`**, par Dimouch-Mod — édition française de Leonida Interactive Map, version dérivée, **basée sur le projet original LeonidaInteractiveMap 1.0.0** (licence MIT, © LeonidaInteractiveMap Contributors ; voir `LICENSE` et `docs/README-upstream.md`). Ce n'est pas le projet original et il n'est pas maintenu par ses auteurs.

Le numéro de version apparaît dans `ViceHook.log` à la ligne `Initializing LeonidaNativeMap v…`. Jusqu'à la `1.0.0-fr.14`, il reprenait celui de la base suivi de `-fr.N` ; depuis, les versions sont numérotées `1.1`, `1.2`, `1.3`. Le détail de chaque version est dans `CHANGELOG.md`.

## Environnement de test

- **Édition NativeOverlay** (`LeonidaNativeMap.asi`) : les marqueurs sont projetés directement sur la carte du jeu. L'édition Standalone du projet d'origine (`LeonidaMap.asi`, carte dans une fenêtre à part) a été retirée du dépôt le 18 décembre 2026 : elle n'avait jamais été modifiée ni testée, et elle reste dans l'historique Git.
- **VODKA** avec **ViceHook 0.10.0** (officiel) ou **0.3.3** (copie fournie avec Kerosene 0.11), build du jeu `1794606036` (Xbox Series 1.0.2.1). Les décalages mémoire de la caméra de carte et la synchronisation avec le jeu ne valent que pour ce build.
- Écran ultralarge : sortie 3440 × 1440, viewport de l'interface 5160 × 2160, projection de la carte en 3840 × 2160 selon le réglage de VODKA, DPI 144 (150 %).
- **Autres ports** : le mod ne parle qu'à ViceHook, jamais au port lui-même. Il devrait donc fonctionner partout où ViceHook tourne avec ce build du jeu ; pas testé. À regarder en premier : la ligne `verified=1` de `NativeMapCam` dans `ViceHook.log`, l'affichage par-dessus le jeu et le calage des icônes.

## Modifications par rapport à la 1.0.0

### Langues (fichiers par langue depuis la 1.5)

- **Interface** : `data/lang/<code>.txt` (sources dans `assets/data/lang/`), une ligne `clé = texte` par texte, en UTF-8. `@name` est le nom affiché dans le menu, `@locale` la locale Windows utilisée pour chercher sans tenir compte des accents. `\n` est un retour à la ligne ; un texte entre guillemets garde ses espaces de début et de fin.
- **Anglais intégré** : la table `kUiStrings` (`native-overlay/src/ui_strings_table.inc`) contient le texte anglais de chaque clé ; `en.txt` en est la copie servant de modèle aux traducteurs (un test vérifie qu'ils sont identiques). Une clé absente d'un fichier, ou dont les `%d`/`%s`… diffèrent de l'anglais, s'affiche en anglais : une traduction abîmée ne peut pas faire planter le jeu.
- **Choix de la langue** : `ui_language=<code>` dans le `.ini` (les anciennes valeurs `english`, `french`, `chinese`, `cn` restent comprises). Au premier lancement, la langue de Windows si un fichier existe (`pt-BR`, puis `pt`), sinon l'anglais. Le bouton de langue parcourt les fichiers présents, dans l'ordre des codes. Si le fichier de la langue choisie manque (par exemple après une mise à jour), le réglage est conservé, l'interface s'affiche en anglais, le menu montre `[code]` et le bouton le code en capitales. La comparaison des codes ignore les majuscules (`pt-BR` = `pt-br.txt`). Un fichier qui n'est pas en UTF-8 est signalé par les deux contrôles. Le chinois garde Gamersky comme source par défaut et ses étiquettes de recherche rapide.
- **Marqueurs** : `data/markers.<code>.json` donne les noms de groupes et de catégories (clé : nom anglais) et le titre et la description de chaque marqueur MapGenie (clé : son identifiant, celui de la clé de progression `mg:<id>`). Le français (1 597 titres, 3 155 descriptions, 122 noms) est dans `markers.fr.json` ; `mapgenie.json` ne contient plus que les textes d'origine. Coordonnées, identifiants et clés de progression sont inchangés. Le changement de langue s'applique sans redémarrer, recherche comprise.
- **Scripts** : `scripts/localize_mapgenie_fr.py` produit `markers.fr.json` (modèle Argos EN→FR, plus un glossaire manuel ; outils non versionnés) ; `scripts/make_marker_template.py <code>` prépare le fichier d'une nouvelle langue en gardant ses traductions existantes (chaque marqueur garde son texte anglais sous `source` : un texte encore égal à sa source suit le nouvel anglais après une mise à jour des données) ; `scripts/check_translations.py` contrôle les fichiers (mêmes règles que le mod), lancé aussi par GitHub sur chaque pull request (`.github/workflows/translations.yml`) ; `scripts/snapshot_ui_texts.py` a relevé les textes de la 1.4 qui servent de référence de non-régression (`native-overlay/tests/data/`).
- Guide pour les contributeurs : [TRADUIRE.md](TRADUIRE.md).

### Alignement des icônes en ultralarge

- Avec VODKA, le viewport que rapporte la caméra de carte (5160 × 2160) n'est pas forcément celui qu'utilise sa transformation écran (3840 × 2160 ou la résolution de sortie).
- `NativeMapSnapshot::resolveProjectionExtent` déduit les bonnes dimensions à partir de la projection du centre de la caméra ; `MapProjectionExtent` mémorise le résultat tant que la carte reste ouverte, pour qu'il ne soit pas redétecté pendant un déplacement.
- Le journal contient une ligne `NativeMapCam: projection … camera viewport … output client …` par ouverture de carte.

### Clignotement des icônes

- Si la caméra manque une mise à jour pendant un déplacement, la dernière capture valide est conservée jusqu'à 100 ms (`CameraSyncBuffer::holdLast`), en restant sur la ligne de temps retardée par `sync_delay_ms`, pour éviter un saut de toute la couche d'icônes.
- Le survol entre marqueurs proches a une hystérésis (`InputController::pickProjectedPinNear`) : le marqueur déjà survolé reste sélectionné tant qu'un autre n'est pas nettement plus proche.

### Préréglages de filtres (depuis la 1.11)

- Onglet Filtres, sous Essentiels / Tous / Aucun : `+ Enregistrer ces filtres` (ou `+ Préréglage`) ouvre un champ de nom (20 caractères au plus) ; Entrée ou `✓` enregistre, Échap ou `✕` annule. Un clic sur un préréglage l'applique ; il est en violet quand les filtres affichés lui correspondent exactement.
- Enregistrer sous un nom existant, quelle que soit sa casse, le remplace. Suppression : `✕` au survol, puis un second clic sur « Supprimer ? » ; tout autre clic y renonce. 8 préréglages au maximum.
- Un préréglage contient les catégories affichées des deux sources (MapGenie et Gamersky), pas le choix de la source. L'appliquer masque toutes les autres catégories, et met aussi à jour `filters.txt`.
- Fichier `LeonidaMap\presets.txt`, en UTF-8 : une ligne `preset\t<nom>`, puis une ligne `<source>\t<groupe>\t<catégorie>` par catégorie affichée. Une catégorie inconnue de la version installée est conservée dans le fichier.
- Pendant la saisie d'un texte dans le menu (nom ou recherche), les raccourcis du mod reçus par ViceHook sont ignorés : taper un « n » ne ferme pas le menu.

### Molette de la souris sur la carte (depuis la 1.10)

- Windows envoie la molette à la fenêtre placée sous le curseur. La fenêtre du mod, posée sur celle du jeu, avait `WS_EX_TRANSPARENT` sans `WS_EX_LAYERED` : elle ne laissait pas passer la souris vers une fenêtre d'un autre fil d'exécution, et gardait les crans de molette destinés au zoom de la carte.
- Les styles sont définis dans `native-overlay/src/overlay_style.h`. `WS_EX_LAYERED` est permanent ; `WS_EX_TRANSPARENT` n'est retiré que pendant que le menu est ouvert, pour que la molette fasse défiler sa liste.
- Un test crée deux petites fenêtres réelles et vérifie laquelle reçoit la souris, menu fermé puis ouvert.

### Suivi de collecte

- Panneau « SUIVI DE COLLECTE » sur la carte (menu fermé), en haut à droite par défaut, sous l'affichage de l'argent, pour ne recouvrir ni celui-ci ni la légende du jeu à gauche : total restant, puis une ligne par groupe (« Cartes à collectionner », « Exploration »…) qui additionne ses catégories cochées dans Filtres (« reste N · collectés/total ») avec une barre de progression.
- Ordre : groupes commencés, puis non entamés, puis terminés. 12 lignes au maximum.
- La fiche d'un marqueur affiche aussi le compte de sa catégorie.
- Le panneau se déplace à la souris : ouvrir le menu (N), puis glisser le panneau ; la position est enregistrée (`tracker_x` / `tracker_y`, en DIP ; valeur négative = coin par défaut). Choisir un coin dans les Réglages annule la position libre.
- La fiche du marqueur survolé se place à gauche du panneau quand ils partagent le même coin.
- Réglages (onglet Réglages, enregistrés dans `LeonidaNativeMap.ini`) : « Suivi de collecte sur la carte » (`show_tracker`, activé par défaut) et « Position du suivi de collecte » (`tracker_corner` : `top-left`, `top-right`, `bottom-left`, `bottom-right`).

### Filtres gardés d'une partie à l'autre (depuis la 1.9)

- Les catégories affichées (onglet Filtres) sont enregistrées dans `LeonidaMap\filters.txt` à chaque changement : case d'une catégorie ou d'un groupe, boutons Essentiels / Tous / Aucun, et catégorie activée en épinglant un résultat de recherche. Elles sont relues au chargement des données.
- Une ligne par catégorie, en UTF-8 : `<source>\t<1 affichée, 0 masquée>\t<groupe>\t<catégorie>`, avec les noms d'origine des données (anglais pour MapGenie, chinois pour Gamersky), qui ne dépendent pas de la langue de l'interface. Un test vérifie que chaque couple groupe + catégorie est unique.
- Une catégorie absente du fichier (ajoutée par une mise à jour des données) garde le préréglage Essentiels ; les lignes inconnues ou abîmées sont ignorées. Sans fichier, rien ne change par rapport aux versions précédentes.
- Écriture dans `filters.txt.tmp` puis remplacement, pour ne pas laisser de fichier à moitié écrit. Ni `progress.json` ni le `.ini` ne sont touchés.

### Dessin de la grande carte (1.14 à 1.21)

Les mesures et une grande partie du travail viennent de [Mathieux83](https://github.com/Mathieux83).

- `map_data` (1.14) : les marqueurs sont rangés dans une grille de 512 m ; seules les cases visibles sont parcourues.
- `redraw_gate.h` (1.18) : rien n'est redessiné tant que rien ne change à l'écran, sauf un filet de sécurité toutes les cinq secondes (1.19). Tout ce qui change l'image doit figurer dans `Picture`. Menu ouvert, message ou point épinglé : toujours dessiné.
- `pin_sprites.h` (1.19) : chaque icône (catégorie, cochée ou non, taille par pas de 0,5) est dessinée une fois dans une petite image, puis recopiée en un seul appel. Depuis la 1.21, quelques-unes sont préparées par image (6 au moins, puis 1,5 ms au plus ; 6 ms pour celles qui n'ont encore aucune image), et la dernière image connue est étirée en attendant.
- `CameraSyncBuffer::push` (1.19) : après un arrêt de plus de 0,15 s, le départ est étalé sur une image du jeu. Sur une image longue en plein mouvement, non : la carte elle-même saute, et les icônes partiraient avant elle.
- Repères mesurés hors du jeu sur une machine (3440 × 1440) : environ 1,2 ms par image pour 2 560 icônes en déplacement, 3 ms au pire en zoomant, une image de 20 ms environ à l'ouverture de la carte.

### Guide de configuration et avis de nouvelle version (depuis la 1.17)

- `setup_guide.h` : pages du guide, ouvert tout seul à la première carte d'une nouvelle installation (`setup_done=0`), puis depuis les réglages. Une installation d'avant la 1.17 n'a que la question des mises à jour.
- `update_check.*` : la version du mod est dans `kVersion`, nulle part ailleurs dans le code. Si le joueur a dit oui (`update_check=1`), une requête `HEAD` vers `releases/latest` sur GitHub, une fois par lancement ; seule l'adresse de redirection est lue. Rien n'est téléchargé.

### Linux, taille de l'interface et icônes des déchets (1.26)

- **Copie d'image** (`overlay_window.cpp`) : si `CreateSwapChainForComposition` ou DirectComposition échoue (Wine), `initGraphics` recrée la fenêtre sans `WS_EX_NOREDIRECTIONBITMAP` et dessine dans une texture D3D11 ; `presentCopy` la relit (texture `STAGING`) et la donne à la fenêtre par `UpdateLayeredWindow`. Menu ouvert, le fond est un noir d'alpha 1/255 pour que la fenêtre prenne la souris partout. `overlay_copy=1` force ce mode. Tests : `test_no_graphics.cpp` (pas de carte graphique, puis pas de DirectComposition) et la souris en mode copie dans `test_verify.cpp`.
- **Taille de l'interface** (`ui_scale`, 0,8 à 1,5) : l'image est dessinée au DPI de la fenêtre multiplié par cette taille (`uiDpi()`), et la souris lue de même ; `renderNativeMapPins` divise le rayon des icônes par la taille pour qu'elles n'en dépendent pas.
- **Icônes des déchets** : 11 dessins (`armchair` à `rim`) dans `scripts/data/arcade_icons.txt` (Arcade), avec leurs versions Néon et Stickers dans les planches `assets/icons`.
- **CI** : `.github/workflows/build.yml` compile le mod et lance les deux tests sous Windows.

### Coffres jaunes (1.25)

- MapGenie n'a pas les coffres jaunes (contenu aléatoire). `scripts/add_yellow_boxes.py` copie ceux de Gamersky (catégorie 10296, mêmes numéros) dans le groupe Exploration de `mapgenie.json`, avec les notes de `scripts/data/yellow_boxes.txt` (anglais et français, traduites à la main), et nomme la catégorie dans `markers.fr.json` et `markers.ru.json`. `sync_map_data.py` l'appelle après chaque synchro.

### Icônes, thèmes et touches (1.24)

- **Icônes du mod** : `scripts/data/arcade_icons.txt` fait foi (dessins, palette, catégorie vers icône) ; `scripts/build_arcade_icons.py` en fait `assets/icons/{neon,arcade,stickers}_atlas.png` et `assets/data/arcade_icons.txt`, et `--png <dossier>` une image par icône, plus `collected.png` (pour un futur rendu par ViceHook, qui ne garde que 64 images). `IconAtlasManager::art` prend l'icône du mod quand la catégorie en a une, celle de sa source sinon.
- **Thèmes du menu** : `ui_theme.h` dit ce que devient chaque couleur de l'interface dans chaque thème ; `UiRenderer::rgba` l'applique, `raw` garde la couleur telle quelle (icônes, familles). Formes dans `drawPanel`, `drawPillButton`, `drawValue`, `drawSection` ; écriture Consolas pour Arcade. Le test vérifie un contraste d'au moins 4,5 pour les textes.
- **Touches réglables** : `KeyAction`, `Config::setKey`, capture dans `InputController::captureKey` ; `keyQuietUntil` empêche la même pression, reçue aussi par ViceHook, d'agir. Le contrôle à la manette a été essayé puis abandonné : ViceHook ne cache au jeu que la croix, A et B.
- **Réglages en sections** (`settingsOpen`) et onglet Filtres rangé sous trois titres.

### Affichage impossible et fiche épinglée (1.23)

- **Fenêtre cachée sans ses graphismes** : sous Proton, DirectComposition manque et la fenêtre vide couvrait le jeu de blanc. `syncToGameWindow` ne la montre que si `graphicsReady()`, et `setMenuMode` refuse d'ouvrir un menu invisible, qui garderait le clavier. Nouvelles tentatives après 2 s, 4 s… jusqu'à 60 s.
- **Repères de la mini-carte** : dessinés par le jeu, ils ne dépendent plus de `overlay_enabled`.
- **Fiche affichée** (`activeDetailMarker`) : menu ouvert, l'icône épinglée d'abord ; menu fermé, l'icône survolée d'abord.
- **`leonida_no_graphics_verify.exe <dossier assets>`** (`tests/test_no_graphics.cpp`) lance la vraie fenêtre hors de l'écran, avec DirectComposition refusé puis rendu.

### Souris sur la carte et TrueKeys (1.22)

- **Curseur du jeu** : `native_map_cam.cpp` lit aussi le curseur propre à la carte (`vpCtx + 0x19A58`, en pixels de la projection), au centre avec une manette. `steeredMapCursor` ne le suit que si le curseur de Windows est caché ou bloqué (`windowsCursorUsable`) et que celui du jeu n'est pas au centre ; sinon rien ne change. Adresse vérifiée en jeu sous VODKA ; le suivi lui-même n'y a jamais eu à servir.
- **Journal** : `Map cursor: the game has it at …` à chaque ouverture de la carte (10 fois au plus), pour les signalements.
- **`key_conflicts.h`** : TrueKeys est reconnu à son `truekeys.ini`, cherché près du programme, dans le dossier courant et près des fichiers de la ligne de commande. Les touches communes (d'après ses réglages par défaut) sont nommées une fois à l'écran (`truekeys_told`).

### Fiabilité (depuis la 1.20)

- `safe_file.h` : `progress.json`, le `.ini`, `filters.txt` et `presets.txt` sont écrits dans un fichier `.tmp`, poussés sur le disque, puis échangés. La progression remplacée devient `progress.json.bak`. Un fichier tenu par un autre programme n'est jamais pris pour un fichier absent : rien n'est écrit par-dessus, et sa lecture est retentée toutes les cinq secondes pour la progression.
- Progression abîmée : copie gardée sous `progress.json.damaged-<date>`, puis clés encore lisibles et copie de secours réunies. Un marqueur décoché juste avant peut revenir.
- `single_instance.h` : une seule copie du mod par jeu (mutex et événement nommés d'après le processus). La plus récente demande à l'autre de s'arrêter et démarre ensuite. Avec ViceHook 0.10.0 et plus, `unloadHandlerRegister` retire aussi les repères de la mini-carte ; avec une version plus ancienne, des repères en double peuvent rester jusqu'au prochain chargement. Une copie d'avant la 1.20 ne sait pas céder la place : le joueur est prévenu.
- Autre sauvegarde chargée (`SaveWatch`, `PassFinds` dans `game_sync.h`) : joueur absent un instant, total du 100 % qui baisse ou bondit, ou plus de quatre trouvailles d'un coup. Ce que le jeu déclare alors est relu comme au premier chargement, sans cochage par position.
- `game_build.h` : sur un autre build que celui connu, la carte et la téléportation sont coupées et le joueur est prévenu.

### Progression vers les 100 % (depuis la 1.19)

- Le mod lit la statistique `totalprogressmade` (`0xD3526971`, propriétaire `story000`, nombre décimal) avec `STAT_ID_GET_FLOAT` : sans qualificatif, le total ; avec celui d'une ligne, la part faite en pour cent. Les 35 lignes, objectifs, poids et codes sont dans `game_progress.h`, d'après [SumoNoir Achievements](https://github.com/Sumo1433/SumoNoir-Achievements) (MIT).
- Lecture toutes les cinq secondes environ pendant la partie (les scripts du jeu s'arrêtent quand sa carte est ouverte). Vérifié en jeu : 35 réponses sur 35, et la somme des lignes pondérées redonne le total. Pas vérifié : si chaque ligne change dès l'action faite ou seulement à la sauvegarde.
- Rien n'est coché à partir de ces chiffres : le jeu donne un nombre par ligne, pas lesquels. Le nombre de marqueurs cochés n'est affiché que pour les lignes où un marqueur vaut une unité du jeu.
- Un clic sur une ligne met de côté les filtres du joueur, en mémoire seulement : `filters.txt` n'est pas touché, et ils reviennent au second clic, en ouvrant l'onglet Filtres ou au prochain lancement.

### Repères sur la mini-carte (depuis la 1.1)

Le mod demande au jeu de poser ses propres repères sur les objets non collectés les plus proches du joueur ; le jeu les dessine lui-même sur la mini-carte. Ils apparaissent aussi sur la grande carte, à côté des icônes du mod (le jeu ne permet pas de les y masquer : vérifié en jeu).

- Réglage « Repères sur la mini-carte » dans le menu : désactivé (par défaut), 5, 10 ou 20. Clé `minimap_blips` du fichier `LeonidaNativeMap.ini`.
- Seules les catégories activées de la source affichée comptent, dans un rayon de `minimap_blip_range` mètres (300 par défaut). La liste est recalculée chaque seconde : un objet coché ou ramassé perd son repère, le suivant le plus proche en reçoit un.
- Icône par famille (depuis la 1.2) : `data/minimap_icons.txt`, une règle par ligne `<style> <icône ou -> <catégorie ou groupe MapGenie>` ; la règle d'une catégorie l'emporte sur celle de son groupe, le reste garde le style par défaut (`minimap_blip_style`, `blip_style_pickup_object`). Icônes dont l'existence est vérifiée : pistolet pour les variantes d'armes ; billets pour les braquages, doublons et trésors de Kenton ; bateau pour les épaves ; voiture pour les véhicules, cascades et courses ; tête de mort pour les opérations illégales. Pour les familles sans icône connue (cartes, exploration, art urbain, WAiNK, style, sports, activités), seul le style change. Si le jeu refuse un style, le style par défaut est utilisé. Sans le fichier, seule la règle des armes s'applique.
- Fiche du jeu (depuis la 1.3) : sur la grande carte, le sélecteur du jeu ouvre une fiche sur nos repères ; sans texte, elle s'affichait en carré noir. Le mod lui donne un texte du jeu avec `_SET_BLIP_LABEL_KEY(repère, clé de texte)` : pour les variantes d'armes, l'identifiant du kit, qui est la clé du nom de l'arme dans le texte du jeu (affiché dans la langue du jeu, par exemple « 1922 L'argenté ») ; pour le reste, la clé `0x33E2E9FD` (« Pick-up »). Vérifié en jeu : les identifiants des autres familles (opération, carte, flamant, boîte à livres, livre, panier) ne sont pas des clés de texte. Réglable par les lignes `label <type> item|0x…` de `data/minimap_icons.txt`. Les repères s'affichent aussi sur la grande carte, quel que soit le réglage de l'icône.
- Sélecteur de la manette (depuis la 1.3) : à la manette, le jeu fait défiler la carte sous un sélecteur fixe, qui se trouve sur le point visé par la carte (gestionnaire de carte `+0x430`, vérifié en jeu avec `cursor_probe=1`, qui dessine ce point et le centre de la carte). Dès que la carte défile alors que la souris est immobile, la fiche du mod suit ce point au lieu de la souris ; elle revient à la souris dès qu'elle bouge.
- Catalogue de recherche : avec `minimap_blip_catalog=1` dans le `.ini`, le mod pose une fois par session, autour du joueur, les noms de `data/minimap_catalog.txt` (12 par cercle, à 40, 80, 120 et 160 m, dans le sens des aiguilles d'une montre à partir du nord), pendant cinq minutes, et note dans `ViceHook.log` l'emplacement de chacun. Le jeu ne permettant pas de relire l'icône d'un repère, c'est le seul moyen de savoir si un nom d'icône existe.
- Fonctions du jeu utilisées, sur la version 1794606036 uniquement : `BLIP_ADD_FOR_COORDS(style, position)`, `DOES_BLIP_EXIST(repère)`, `REMOVE_BLIP(adresse du repère)`. La dernière lit le repère à l'adresse fournie puis le met à zéro (vérifié dans le code du jeu), il faut donc lui passer une adresse et non la valeur.
- Si le jeu refuse un repère, la fonction s'arrête pour la session et l'écrit dans `ViceHook.log`.

## Reprendre ce qui a été collecté avant le mod

Le jeu ne connaît les objets que par un code interne, sans position. `data/game_items.txt` relie ces codes aux marqueurs MapGenie, avec des règles vérifiées chacune en jeu sur des points déjà cochés à la main :

- cartes à collectionner : même nom de personne, couleur comparée sur son dernier mot ;
- variantes d'armes uniques : le titre du marqueur commence par le nom du jeu ;
- flamants : « Cocaine Flamingo N » est le N-ième code de flamant, dans l'ordre des noms ;
- boîtes à livres : « Book Swap N » est `collectiblelibrarybook00N` ;
- opérations illégales : même nom que le marqueur ;
- doublons et une partie des paniers de basket : position exacte connue, marqueur le plus proche.

### Synchronisation automatique (depuis la 1.0.0-fr.6)

Le mod coche lui-même les objets que le jeu déclare trouvés, en ajout seul (il ne décoche jamais) :

- `data/game_items.txt` (généré par `scripts/build_game_item_map.py`) associe le code du jeu à la clé de progression du marqueur ;
- cartes, flamants et boîtes à livres : le fil de script interroge le jeu avec `_COLLECTABLE_GET_NUM_FOUND`, quelques objets par tick, puis recommence régulièrement, ce qui prend aussi en compte les ramassages en cours de partie (uniquement sur le build `1794606036`) ;
- opérations illégales : le fil de script lit la statistique `ganglocationcleared` de chaque lieu (`STAT_ID_GET_BOOL`) ; variantes d'armes : il regarde si le kit est dans l'inventaire d'un des personnages (`_INVENTORY_GET_INVENTORY_ITEM_COUNT_WITH_ITEMID`). Seul l'inventaire du personnage joué est lisible ; celui de l'autre s'ajoute quand on change de personnage. Ce que le jeu a répondu est écrit dans `sync_state.txt`. Vérifié en jeu : 14 lieux sur 14, et un compte d'armes cohérent avec le compteur « Variantes » du jeu. Le mod n'écoute plus aucun plugin de suivi (port UDP 8766 retiré en 1.4) ;
- trésors de Kenton : le jeu les numérote de 1 à 30 sans nom ; quand les 30 sont trouvés, le mod coche d'un bloc les 30 trésors listés par les cinq épaves espagnoles et ces cinq épaves ;
- familles sans nom commun avec la carte (art urbain AHOL, montres, paniers de basket, tatouages et coiffures de magazine, doublons, météorites, lieux WAiNK et découvertes sous-marines, lectures et autres objets que le jeu ne nomme pas) : quand le jeu commence à déclarer l'objet trouvé en cours de partie, le mod coche le marqueur non collecté le plus proche du joueur dans la famille, à 60 m au plus (vérifié en jeu : art urbain à 3–13 m ; montres, lieux WAiNK, découvertes sous-marines et météorites à 0–2 m, en 1.6). Voir plus bas pour ce qui a été ramassé avant la session ;
- compteurs de catégorie (depuis la 1.1) : le jeu range chaque objet à collectionner dans une catégorie et compte les trouvailles par catégorie (`_COLLECTABLE_GET_CATEGORY`, `_COLLECTABLE_CATEGORY_GET_NUM_FOUND`). Pour les familles dont tous les codes ne sont pas connus — magazines, livres et BD (45 objets dans le jeu, 16 codes connus), quatre séries de cartes, météorites — une ligne de type `n` associe la catégorie à une famille de marqueurs. Quand le compteur monte de plus que ce qu'expliquent les codes connus de la catégorie, et que l'écart se confirme au passage suivant, le mod coche le marqueur non collecté le plus proche du joueur dans la famille (60 m au plus). Les magazines ont un code par numéro et non par titre : les noms `collectiblemagazine<thème>` existent dans le jeu mais répondent toujours 0. Les catégories répondues par le jeu sont dans `scripts/data/collectable_categories.txt` (option `--categories` du générateur) ; elles ont été relevées avec la sonde de recherche, qui écrit maintenant pour chaque ligne de `probe_names.txt` (nom, ou code écrit `0x…`) le nombre trouvé, le nombre remis, la catégorie et les totaux de la catégorie ;
- réglage « Synchronisation avec le jeu » (`game_sync` dans le `.ini`, activé par défaut) ; le journal contient des lignes `Game sync: …`. Depuis la 1.16, un son signale un point coché pendant le jeu (`collect_sound`) et le nombre s'affiche à l'ouverture de la carte : un message en jeu afficherait la fenêtre du mod par-dessus le jeu et ferait baisser la fluidité.

### Cascades et points de méditation (depuis la 1.7)

Le jeu les enregistre comme des statistiques du propriétaire `story000` (tables de Save Garage, vérifiées en jeu avec `stat_probe=1`) :

- identifiant d'une statistique pour `STAT_ID_GET_INT` / `STAT_ID_GET_BOOL` : champs de 32 bits `{base, qualificatif, propriétaire}` (`lmap::makeStatId`). Pour un lieu de gang, le lieu est le **propriétaire**, sans qualificatif, d'où le `{ganglocationcleared, lieu}` des opérations ;
- cascade : `completionstate.<code>` (0 pas faite, 1 faite, 3 faite avec son défi). La sonde a lu 6 sauts faits, autant que le compteur du jeu `uniquestuntscompleted.stuntjumps`, et les 5 cochés à la main en faisaient partie ;
- point de méditation : `0xA74BEE3D.<code>` (oui/non) ; 2 faits, autant que `uniquemeditations`.

Dans `data/game_items.txt` (générateur `scripts/build_game_item_map.py`) :

- type `t` : 372 cascades reliées à leur marqueur exact (130 sauts, 202 passages sous un pont, 40 vols sur la tranche) par le nom du lieu dans `ui/map/places.json` de Save Garage, puis par position pour les rares noms ambigus ; cochées au chargement, y compris celles faites avant le mod ;
- type `j` : 25 base jumps, sans lien connu, famille `base_jump` ; le jeu déclare le saut fait à l'atterrissage, loin du marqueur (le départ) : le mod cherche le marqueur le plus proche le long des positions du joueur des deux dernières minutes ;
- type `m` : 18 points de méditation (11 marqueurs sur la carte), famille `meditation`, marqueur le plus proche dans un rayon de 60 m.

Les deux derniers types profitent des correspondances apprises et de la règle « famille entière » (base jumps : 25 codes pour 25 marqueurs). Les véhicules remarquables ne sont pas des statistiques.

### Lieux de braquage (depuis la 1.8)

Le jeu compte les braquages de chaque lieu dans la statistique `robbed.<lieu>` du propriétaire `story000` (sonde : 16 lieux non nuls pour 19 lieux braqués au compteur général, qui compte aussi deux commerces du passage scénarisé de l'histoire et un kiosque). Ce compteur dit « braqué au moins une fois » ; l'état « entièrement braqué » (caisse, coffre, chambre forte) est dans une autre partie de la sauvegarde, que le mod ne peut pas lire. Règle choisie par l'utilisateur : un lieu braqué une fois est coché.

La liste des 175 lieux (code, type, nom) vient de `engine/robberies.py` de Save Garage. Le générateur les relie aux marqueurs du groupe « Robberies » par le nom ; la carte écrit les banques et prêts « <lieu> <marque> [Big] Bank » là où le jeu écrit « <marque> - <lieu> », et la taille indiquée par Save Garage ne correspond pas toujours au classement de la carte : le nom de la bonne taille est essayé d'abord, les autres formes ensuite parmi les marqueurs libres. Résultat : 160 lieux reliés exactement (type `r`), 4 noms présents deux fois sur la carte (deux grandes Lombank d'Ocean Beach, trois paires de supérettes) en familles de deux départagées par position (type `q`), 7 lieux sans marqueur ignorés. Distributeurs, coffres-forts, labos et contacts ne sont pas dans cette liste.

### Drones, défis de course et stands de tir (depuis la 1.12)

Statistiques lues avec `STAT_ID_GET_INT`, vérifiées en jeu le 15 décembre 2026 avec la sonde (`lmap::gameStatOf` donne la statistique et le seuil de chaque type) :

- type `d`, parcours de drone : `completionstate.<routea|routeb|routec>`, propriétaire = le lieu (`draperisland`…) ; 1 terminé, 3 sous le temps à battre. Coché dès 1. La description du marqueur donne le lieu (« Type ») et le numéro du parcours ;
- type `h`, défi de course : `highestmedal.<défi>`, propriétaire `story000` ; 1 terminé sans médaille, 2 bronze, 3 argent, 4 or. Coché dès 2 ;
- type `a`, niveau d'un stand de tir : `highestmedal.<beginner|intermediate|advanced|master>`, propriétaire = le stand (`rodgersundeadrange`…), même échelle. Les niveaux d'un stand forment un lot : son marqueur est coché quand tous ont au moins le bronze.

Les lignes `d` et `a` de `data/game_items.txt` portent en plus le propriétaire et le qualificatif ; leur premier champ est le code de « propriétaire.qualificatif ». Les noms viennent de Save Garage ; cinq défis qu'il ne connaît que par leur code ont été retrouvés par calcul (`scripts/make_stat_probe.py`). Vérifiés en jeu par une activité : le parcours « Draper Island Terminal », le défi « Dirt Track Trial » et le stand Zombie (Novice). « Speedway Trial » de Boone (`hamletambienttimetrial`) est relié par élimination.

Courses : le jeu les compte par code (`raceswon.<code>`, victoires seulement), sans nom connu, et plusieurs partent du même endroit ; elles ne sont pas reliées une à une (voir les circuits, 1.13). Seule « Mud Club - Oval - Skid Loop » est identifiée (`e9bf7da0`).

### Coffres-forts, circuits, distributeurs et labos (depuis la 1.13)

- Coffres-forts : chaque ligne `+ <opération> <coffre>` de `data/game_items.txt` coche le coffre avec son opération illégale (`ganglocationcleared`). 39 des 40 marqueurs se disent « Key Valuable » d'une opération, le dernier (entrepôt de Brooks Boatworks) est sur le même site ; chacun est relié à l'opération la plus proche (105 m au plus). Selon les guides cités par Save Garage, un lieu n'est nettoyé qu'une fois tous ses objets de valeur pris.
- Opérations ajoutées : « Nova Auto Junkyard » s'appelle « M7 Compound » dans Save Garage (`compoundm7junkyard`) ; « Illegal Goods Store » (`compoundpttyillegalgoodsstore`) a la même statistique mais ne compte pas dans les 39 du 100 %.
- Type `v`, circuit : `uniqueraceswon.<groupe>`, propriétaire `story000`, nombre de courses différentes gagnées. Ses courses forment un lot, coché quand ce nombre atteint celui des marqueurs du circuit (dernier champ de la ligne).
- Type `x`, distributeurs remorquables : `robbed.atmrobberylocations`, propriétaire `story000`, monte de un quand un distributeur est arraché (vérifié en jeu le 15 décembre 2026 sur deux d'entre eux ; l'argent arrive plus tard, dans `robbedcashvalue.atmrobberylocations`). À chaque hausse de un, le mod coche le marqueur « ATM (Towable) » le plus proche du trajet de la dernière minute (30 m au plus du trajet, 150 m au plus du joueur). Les marqueurs déjà cochés comptent dans la recherche : arracher deux fois le même n'en coche pas un voisin.
- Type `y`, labos : `sidetaskscompleted`, propriétaire `story000`, compte toutes les tâches facultatives. Vu en jeu le 15 décembre 2026 : 69 → 70 à la fin de « North Crosstown Lockup Lab », le joueur à 7 m du marqueur. À chaque hausse de un, le mod coche le labo situé à 45 m au plus du trajet des dix dernières secondes (25 m au premier essai : « Central Crosstown Lockup Lab » manqué, le joueur à 25,7 m ; deux labos sont à 66 m l'un de l'autre au moins). Une autre tâche facultative terminée au même endroit cocherait le labo à tort. `numcompleted.syntheticslabmissions` existe mais n'a pas bougé. `ao_deal_t_synth` est la mission « Take Out Kitty Litter ».

### Rattrapage au chargement des familles par position (depuis la 1.4)

Aucune fonction du jeu ne donne la position d'un objet à collectionner (vérifié dans la table des natives du build `1794606036` : seules existent les fonctions de comptage et de catégorie). Au chargement, le mod sait donc qu'un objet d'une famille par position est trouvé, sans savoir lequel des marqueurs c'est. Trois cas sont rattrapés :

- **correspondance apprise** : quand un objet de type `p` est coché par proximité à 25 m au plus, le couple code → marqueur est ajouté à `LeonidaMap\learned_items.txt` (à côté de `progress.json`, conservé lors des mises à jour). Aux chargements suivants, si le jeu déclare ce code trouvé, ce marqueur est coché directement ; en cours de partie aussi, sans recherche du plus proche. Un marqueur appris qui n'appartient pas à la famille du code est ignoré. Une ligne fausse peut être supprimée à la main, jeu fermé ;
- **famille entière** : pour les familles qui ont autant de codes que de marqueurs (art urbain AHOL 112, montres 34, tatouages 17, styles de Lucia 15), quand le jeu déclare tous les codes trouvés, tous les marqueurs sont cochés ;
- **catégorie entière** : pour un compteur de catégorie (type `n`) dont le total du jeu (`_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES`) égale le nombre de marqueurs de la famille (les quatre séries de cartes `cat_*` : 24, 24, 36 et 18), quand le compteur atteint ce total, tous les marqueurs sont cochés. Les magazines (45 objets pour 60 emplacements) ne sont jamais concernés.

Ce qui a été ramassé avant le mod reste donc à cocher à la main tant que la famille n'est pas terminée. Les couples appris pourront être intégrés à `data/game_items.txt` (type `c`) dans une version suivante, pour en faire profiter tout le monde.

### Import depuis la sauvegarde du jeu

Pour ce que le jeu ne permet pas d'interroger en direct (braquages, cascades, magazines), `scripts/import_save_progress.py` lit le résultat de l'analyse d'une **copie** de la sauvegarde et ajoute les points correspondants à `progress.json` (ajout seul, sauvegarde `.before-save-import.bak`). Il ne lit ni ne modifie jamais la sauvegarde elle-même.

L'analyse est faite par des outils tiers, volontairement hors de ce dépôt :

- [Save Garage](https://github.com/NotHGM/save-garage) (GPL-3) : moteur de lecture et `ui/map/places.json` ;
- [LootGoblinTracker](https://github.com/Matotoru/LootGoblinTracker) : `server/save_parser_bridge.py`, qui produit le JSON attendu par notre script (il cherche Save Garage dans son dossier `vendor/save-garage`) ;
- les sauvegardes sont chiffrées : les quatre valeurs nécessaires viennent de l'outil de déchiffrement référencé par Save Garage (`KEYS_SOURCE_URL` et son empreinte SHA-256 dans `engine/xboxsave.py`), lu comme du texte ; paquet Python `cryptography` requis. Ces valeurs ne doivent pas être versionnées.

Les sauvegardes sont dans `<jeu>\data\7952987A\saves\…\SARC00xx~…\v…\0` (`SARC0015` est la sauvegarde automatique). Procédure, jeu fermé : copier le fichier `0` le plus récent, lancer `save_parser_bridge.py <copie> --keys <keys.json>` et rediriger sa sortie vers un fichier, puis lancer notre script sans `--apply` pour voir, avec `--apply` pour écrire.

Règles, vérifiées sur des points déjà cochés à la main :

- magazines : le jeu n'a qu'une entrée par titre (11 titres), trouvable à plusieurs endroits ; tous les emplacements d'un titre trouvé sont cochés. 11:59 et Foiled ne sont pas encore départagés entre « conspiracy » et « prepper » ;
- braquages : même nom que le marqueur ;
- cascades : le code de la sauvegarde a une position exacte dans `places.json` ; marqueur du même type le plus proche (5 sauts sur 5 retrouvés, à 7–62 m) ;
- épave del Ocio : quatre trouvailles sans nom, cochées d'un bloc avec l'épave quand les quatre sont trouvées (règle aussi appliquée par le mod).

Restent non reliables faute de position ou de nom : lieux WAiNK et découvertes sous-marines déjà faits, art urbain et montres ramassés avant le mod (sauf famille terminée ou correspondance apprise, voir plus haut), véhicules remarquables, points de méditation.

### Origine des codes

Les codes du jeu et leurs noms viennent de [Save Garage](https://github.com/NotHGM/save-garage) (NotHGM, GPL-3) : son moteur liste les objets à collectionner, les cartes, les kits d'armes et les lieux des gangs. Les 99 doublons et 46 paniers de basket sont reliés à leur marqueur exact grâce aux positions de son `ui/map/places.json`, elles-mêmes issues de [la carte interactive de jeanropke](https://jeanropke.github.io/GTAVIMap/), dont les conditions autorisent la réutilisation des données. Le générateur prend un checkout de Save Garage en argument (`--save-garage`) ; rien n'en est copié ici, sauf les codes qui se retrouvent dans la table générée, distribuée pour cette raison sous GPL-3 (`assets/data/game_items.LICENSE.md`). Le lien entre chaque code et un marqueur de la carte est fait par `scripts/game_item_rules.py`.

L'idée de s'appuyer sur ces codes vient de [LootGoblinTracker](https://github.com/Matotoru/LootGoblinTracker) (Matotoru), un tracker externe dont le plugin annonce les objets trouvés sur le port local. Aucune partie de son code n'est reprise ; seuls les identifiants des objets que personne n'a encore nommés (son `server/unnamed_collectibles.json`, option `--unnamed-ids`) sont ajoutés au lot « divers » de la table, avec mention de la source.

### Recherche de codes inconnus

Pour les familles dont on ne connaît pas les codes (magazines, livres, BD…) : placer dans `Vodka\mods\LeonidaMap\` un fichier `probe_names.txt` (un nom candidat par ligne, `#` pour un commentaire). Une fois la partie chargée, le mod interroge le jeu pour chaque nom et écrit `probe_results.txt` (`<réponse> <nom>`). Sans ce fichier, rien n'est fait.

### Import ponctuel

Procédure : capturer le flux UDP d'un plugin de suivi pendant le chargement d'une partie (un objet JSON par ligne), fermer le jeu, puis lancer `scripts/import_game_progress.py` sans `--apply` pour voir ce qui serait ajouté, et avec `--apply` pour écrire. Le jeu doit être fermé : le mod garde la progression en mémoire et réécrirait le fichier.

## Compiler et tester

Prérequis : Visual Studio Build Tools 2022 (MSVC x64).

```powershell
.\build-fr\compile-local.cmd
```

```powershell
.\build-fr\leonida_native_verify.exe <dossier LeonidaMap installé>
```

Lancé depuis la racine du dépôt, il compare aussi les textes aux relevés de la 1.4 (`native-overlay/tests/data/`). Les scripts Python ont leurs propres tests : `python -m unittest discover -s scripts/tests`.

Le programme de vérification (`native-overlay/tests/test_verify.cpp`) contrôle la configuration, la projection (dont les cas ultralarges), la synchronisation caméra, les données françaises, le suivi de collecte, les fichiers de langue (lecture, repli sur l'anglais, contrôles des contributions, textes de la 1.4 inchangés en anglais, français et chinois, textes des marqueurs par langue), la table des objets du jeu (familles, ensembles, compteurs de catégorie), le rattrapage au chargement (correspondances apprises, familles et catégories entières), le choix des objets proches pour la mini-carte, les règles d'icônes et d'étiquettes, et un rendu Direct2D hors écran. Il ne modifie ni `progress.json` ni le `.ini`.

## Installer

1. Fermer le jeu (le `.asi` est verrouillé tant qu'il tourne).
2. Sauvegarder le `.asi` installé **hors de** `mods` (un `.asi` laissé dans `mods` serait chargé).
3. Copier `build-fr\LeonidaNativeMap.asi` dans `Vodka\mods\`.
4. Copier `assets\data\game_items.txt`, `minimap_icons.txt` et `minimap_catalog.txt` dans `Vodka\mods\LeonidaMap\data\` (synchronisation avec le jeu, icônes de la mini-carte, catalogue de recherche).
5. Les données et réglages restent dans `Vodka\mods\LeonidaMap\` (`data\`, `icons\`, `LeonidaNativeMap.ini`, `progress.json`).

Ne pas toucher aux réglages graphiques du jeu ni aux autres mods pour corriger un problème propre à NativeOverlay.

## Raccourcis (édition NativeOverlay)

| Touche | Action |
|---|---|
| N | Ouvrir ou fermer le menu |
| O | Afficher ou masquer les marqueurs |
| C | Marquer le point survolé comme collecté |
| G | Se téléporter au point survolé |
| Tab | Changer de source (MapGenie, Gamersky, les deux) ; toutes ces touches se changent dans le menu, onglet Réglages |
| [ / ] | Ajuster le délai de synchronisation (±5 ms) ; coupe le délai automatique (`auto_sync` dans le `.ini`) |

## Outils de recherche

Désactivés par défaut, à activer dans `LeonidaNativeMap.ini` le temps d'une session :

| Clé | Effet |
|---|---|
| `minimap_blip_catalog=1` | pose une fois les noms de `data/minimap_catalog.txt` autour du joueur, pendant cinq minutes, pour savoir quelles icônes existent |
| `cursor_probe=1` | dessine sur la grande carte le centre de la carte (cyan) et le point visé (magenta), qui est sous le sélecteur de la manette |
| `cursor_probe=2` | en plus, relève dans `cursor_probe.txt` ce qui change dans les objets de la carte |
| `blip_probe=1` | lit, sans rien modifier, les repères du jeu lui-même (style, icône, catégorie, position) dans sa table de repères, 30 s après l'arrivée du joueur puis après chaque pause (carte), 5 fois au plus, et écrit `blip_probe.txt` avec la catégorie MapGenie la plus proche (60 m au plus) et un résumé par style, icône et catégorie |
| `stat_probe=1` | lit une fois les statistiques du jeu listées dans `data/stat_probe.txt` (cascades, points de méditation, compteurs ; fichier produit par `scripts/make_stat_probe.py --save-garage <checkout>`) et écrit les réponses dans `stat_probe_results.txt`, avec un résumé par famille dans `ViceHook.log`. Relit ensuite toutes les cinq secondes les activités (lignes `act.` : courses, défis, drones, stands de tir, distributeurs, labos) et ajoute chaque changement à `stat_watch.txt`, avec la position et le trajet du joueur. Rien n'est coché |
| fichier `probe_names.txt` | interroge le jeu sur chaque nom ou code (`0x…`) et écrit ses réponses dans `probe_results.txt` |

## Contributeurs

- [Mathieux83](https://github.com/Mathieux83) (Star_Lore) : affichage plus rapide de la grande carte ([pull request 4](https://github.com/dimouch-design/Leonida-Map-Tracker/pull/4), [pull request 6](https://github.com/dimouch-design/Leonida-Map-Tracker/pull/6)), départ de la carte plus doux et zoom sans à-coups ([signalement 5](https://github.com/dimouch-design/Leonida-Map-Tracker/issues/5)) et installation avec VISE ([signalement 2](https://github.com/dimouch-design/Leonida-Map-Tracker/issues/2)).

## Non versionné

- Binaires compilés (`*.asi`, `*.exe`, `*.obj`) et outils de traduction (`build-fr/translation-tools`).
- Réglages et progression personnels (`*.ini`, `progress.json`).
