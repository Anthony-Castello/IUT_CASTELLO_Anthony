# Caméra JeVois-Pro v2 : axes ArUco, distance, vecteur directeur de la caméra

Seul le module caméra (`JauneRougeArUcoCpp`) change. Le code du robot n'est pas modifié :
il continue de recevoir les trames 0x0090 / 0x0091 et ignore les nouvelles.

## Installation

Copier `JauneRougeArUcoCpp.C`, `TrameRobot.H` et `script.cfg` dans
`/jevoispro/modules/Testing/JauneRougeArUcoCpp/`, puis lancer `rebuild.sh`.

Pour la distance, les axes et le vecteur caméra, il faut un fichier de **calibration en 1280x720**.
Sans calibration, l'écran et le terminal affichent `SANS_CALIBRATION`.

## Repères

| Repère | x | y | z |
|---|---|---|---|
| Caméra | droite de l'image | bas de l'image | devant (axe optique) |
| Marqueur ArUco | droite du marqueur | haut du marqueur | sort du marqueur, vers l'observateur |

## À l'écran

- Axes du marqueur : **x rouge, y vert, z bleu** (longueur = côté du marqueur, `LONGUEUR_AXES`).
  Ils passent en **orange** quand l'orientation est ambiguë.
- Sous chaque marqueur : `id N : distance cm`.
- En haut (magenta) : la caméra vue depuis le marqueur suivi, avec sa position, son vecteur directeur,
  son azimut, son élévation et son incidence. Le point où l'axe de la caméra traverse le plan du marqueur
  est aussi dessiné, relié à l'origine du marqueur.

## Dans le terminal

Messages `LINFO` toutes les 500 ms (`PERIODE_TERMINAL`), visibles dans la console de JeVois-Pro et
dans la sortie de `jevoispro-daemon`, avec une paire de lignes par marqueur visible :

```
ARUCO 5 | DISTANCE 43.5 cm | POSITION X=15.0 Y=8.0 Z=40.0 cm | ANGLE 20.6 deg | AXE_X (0.87 -0.00 0.50) AXE_Y (-0.00 -1.00 -0.00) AXE_Z (0.50 0.00 -0.87) | IMAGE U=0.7927 V=0.7780 | ETAT OK
CAMERA/ARUCO 5 | POSITION X=-33.0 Y=8.1 Z=27.2 cm | DIRECTION (0.499 -0.002 -0.867) | DISTANCE 43.5 cm | AZIMUT 29.9 ELEVATION -0.1 INCIDENCE 29.9 deg | VISE X=-17.3 Y=8.0 cm
```

`| ORIENTATION AMBIGUE` est ajouté en fin de ligne quand c'est le cas. Pour envoyer aussi ces lignes
sur l'UART (terminal série), passer `MODE_UART` à `Les2` : le robot ignore le texte.

## UART (toutes les 100 ms, format du protocole robot)

Les trames 0x0090 (ArUco) et 0x0091 (couleurs) n'ont pas changé. Deux nouvelles trames s'y ajoutent.
Les flottants sont en IEEE 754, little-endian.

Octets 0 à 3, communs aux deux trames :

| Octet | Contenu |
|---|---|
| 0 | état : 0 OK, 1 sans calibration, 2 pose invalide, 3 aucun marqueur |
| 1 | drapeaux : bit0 = point visé valide (0x0093), bit1 = orientation ambiguë |
| 2-3 | ID du marqueur (u16, 0xFFFF si aucun) |

### 0x0092 CAMERA_ARUCO_AXES (56 octets) : le marqueur dans le repère caméra

| Octets | Contenu |
|---|---|
| 4 | distance caméra → marqueur (cm) |
| 8 / 12 / 16 | origine du marqueur X, Y, Z (cm) |
| 20 / 24 / 28 | axe x du marqueur (vecteur unitaire) |
| 32 / 36 / 40 | axe y du marqueur |
| 44 / 48 / 52 | axe z du marqueur |

### 0x0093 CAMERA_VECTEUR (80 octets) : la caméra dans le repère du marqueur

| Octets | Contenu |
|---|---|
| 4 / 8 / 12 | position de la caméra x, y, z (cm) |
| 16 / 20 / 24 | vecteur directeur de l'axe optique (unitaire) |
| 28 | distance (cm) |
| 32 | azimut (deg), > 0 si la caméra regarde vers la droite du marqueur |
| 36 | élévation (deg), > 0 si la caméra regarde vers le haut du marqueur |
| 40 | incidence (deg) : angle avec la normale du marqueur, 0 = de face |
| 44 / 48 | point visé x, y sur le plan du marqueur (cm) |
| 52 / 56 / 60 | roll, pitch, yaw de la caméra (deg, angles d'Euler) |
| 64 / 68 / 72 / 76 | quaternion d'orientation w, x, y, z (unitaire, w ≥ 0) |

## Roll, pitch, yaw de la caméra

Le calcul passe par les **quaternions** :
1. le quaternion de la pose est construit directement depuis le vecteur de rotation renvoyé par solvePnP ;
2. le changement de repère vers la caméra « de face » est un produit de quaternions,
   `q = conj(q_face) * conj(q_pose)`, avec `q_face = (0, 1, 0, 0)` (demi-tour autour de x) ;
3. les angles d'Euler sont extraits de ce quaternion.

La moyenne sur 1 s est elle aussi calculée sur les quaternions, puis convertie en angles d'Euler.
Le quaternion est également envoyé en UART et écrit dans le terminal.

Les trois angles valent 0 quand la caméra regarde le marqueur **parfaitement de face et bien droite** :
axe optique perpendiculaire au marqueur, bord haut de l'image parallèle à l'axe x du marqueur.
Les rotations s'appliquent dans l'ordre yaw, puis pitch, puis roll, autour des axes de la caméra :

| Angle | Axe de rotation | Signe positif |
|---|---|---|
| Yaw | axe vertical de la caméra | la caméra tourne vers la droite (= azimut) |
| Pitch | axe horizontal de la caméra | la caméra lève le nez (= élévation) |
| Roll | axe optique | la caméra penche à droite (son côté droit descend) |

À l'écran, la ligne « Orientation camera (Euler) : Roll = … Pitch = … Yaw = … » donne les valeurs
instantanées, juste sous le vecteur directeur. Dans le terminal, une ligne dédiée
`ORIENTATION/ARUCO N | ROLL … | PITCH … | YAW … | QUATERNION (w x y z)` suit la ligne `CAMERA/ARUCO`.

Pour placer la caméra, la ligne « Moyenne 1 s » à l'écran donne la moyenne sur 1 seconde. Elle passe **au vert avec « ALIGNE »** quand les trois moyennes sont sous 1°
(`SEUIL_ALIGNEMENT_DEG`). Les images où l'orientation est ambiguë sont exclues de la moyenne.

## Fiabilité de l'orientation

Pour un marqueur plan, deux orientations peuvent expliquer presque aussi bien les 4 coins.
Le module compare les deux et signale le cas ambigu ; il garde alors l'orientation la plus proche
de l'image précédente. **La distance et la position ne sont pas concernées.**

Résultats en simulation, avec un marqueur de 3 cm :

| Situation | Distance | Orientation |
|---|---|---|
| 30 à 55 cm, de face ou tourné de 30°, image bruitée | ±0,2 cm | ±0,5° |
| 1,5 m (20 px dans l'image) | à environ 5 % près | inutilisable, signalée ambiguë |

Pour des axes et un vecteur caméra fiables au-delà d'environ 60 cm, il faut un marqueur plus grand :
modifier alors `COTE_MARQUEUR_MM` (côté du carré noir, en mm).

## Tests

Le dossier `tests/` contient le banc de simulation (`harness2.C` + `stubs/`, OpenCV sur PC) avec un
marqueur incliné de pose connue, ainsi que `decode.py`, un décodeur Python indépendant des trames UART.

## Chaînage de quaternions : lien caméra ↔ ArUco (trame 0x0094)

La caméra ne calcule que le lien entre elle et l'ArUco. Le robot enchaînera ensuite les transformations,
puis projettera le résultat en (x, y, θ) **au dernier moment** :

```
T(terrain ← robot) = T(terrain ← ArUco) · T(ArUco ← caméra) · T(robot ← caméra)⁻¹
                      fixe (Ar/T)         0x0094 « C/Ar »     fixe (C/R)
```

Une transformation T(A ← B) = (q, t) donne `P_A = q · P_B · q* + t` : q est l'orientation du repère B
dans le repère A, et t l'origine de B dans A, en mètres. Composition : `(q1, t1)·(q2, t2) = (q1 q2, q1 t2 q1* + t1)`.
Inverse : `(q*, −q* t q)`.

**Repères :**

| Repère | x | y | z |
|---|---|---|---|
| Caméra (repère « robotique » Cr, utilisé pour le chaînage) | devant (axe optique) | gauche | haut |
| ArUco | droite du marqueur | haut du marqueur | sort du marqueur |

Avec ce repère caméra, le lien C/R est simplement la position de montage de la caméra sur le robot.
Par exemple : 10 cm devant le centre, 25 cm de haut, légèrement inclinée vers le bas.

### 0x0094 CAMERA_CHAINE (60 octets)

| Octets | Contenu |
|---|---|
| 0 | état (0 = OK ; sinon, ne pas utiliser) |
| 1 | drapeaux : bit1 = orientation ambiguë (ne pas chaîner) |
| 2-3 | ID du marqueur |
| 4 / 8 / 12 | **Ar/C** : t = origine de l'ArUco dans le repère caméra (m) |
| 16 / 20 / 24 / 28 | **Ar/C** : q = orientation de l'ArUco dans le repère caméra (w, x, y, z) |
| 32 / 36 / 40 | **C/Ar** : t = position de la caméra dans le repère ArUco (m) |
| 44 / 48 / 52 / 56 | **C/Ar** : q = orientation de la caméra dans le repère ArUco (w, x, y, z) |

C/Ar est exactement l'inverse de Ar/C. Il est envoyé tout calculé, car c'est lui qui entre dans la chaîne.

À ne pas confondre avec le quaternion de la trame 0x0093 : celui-là est mesuré par rapport à la position
« caméra de face » et sert à l'alignement (roll / pitch / yaw), pas au chaînage.

**À l'écran :** lignes cyan « Chainage Ar/C » et « Chainage C/Ar ».
**Dans le terminal :** ligne `CHAINE/ARUCO N | Ar/C t=(…) m q=(…) | C/Ar t=(…) m q=(…)`.

### Validation (simulation)

`tests/test_chaine.py` place un robot, une caméra montée sur le robot et un ArUco sur un mur, à des positions
connues. Il fait le rendu de ce que voit la caméra, décode la trame 0x0094, enchaîne les transformations et
retrouve la position du robot sur le terrain :

| Scénario | Erreur max |
|---|---|
| Robot en (1,60 ; 0,55) à −5°, image bruitée | 2 mm, 0,3° |
| Robot en (1,55 ; 0,35) à 25°, caméra tournée de −12° / −10° / 3°, image bruitée | 2,6 mm, 0,2° |

Les fonctions quaternion de ce script (produit, conjugué, rotation d'un vecteur, composition, inverse,
projection) serviront de référence pour le code du robot.

**À prévoir côté robot :** la trame 0x0093 fait maintenant 80 octets ; `CAMERA_PAYLOAD_MAX` (64 dans `Camera.c`)
devra passer à au moins 80. En attendant, le robot ignore simplement cette trame, sans perdre les autres.
