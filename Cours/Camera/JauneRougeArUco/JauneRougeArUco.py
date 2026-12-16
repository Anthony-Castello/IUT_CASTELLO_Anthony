"""Détection des couleurs avec distance au sol et lecture des marqueurs ArUco."""

import pyjevois

if pyjevois.pro:
    import libjevoispro as jevois
else:
    import libjevois as jevois

import cv2
import numpy as np


# Réglages ArUco. La pose 3D exige une calibration JeVois pour le mode vidéo utilisé.
DICTIONNAIRE_ARUCO = "DICT_4X4_50"
POSE_ARUCO = False
COTE_MARQUEUR_MM = 100.0
CUBE_ARUCO = False

# A remplir apres avoir releve les coordonnees affichees.
# Ordre : A, B, C, D.
POINTS_IMAGE = [(0.0388, 0.7572), (0.4573, 0.9583), (0.4747, 0.6756), (0.2624, 0.6339)]

# Positions des quatre reperes au sol, en metres.
# Chaque couple correspond a : (gauche/droite, devant).
POINTS_SOL = np.float32([
    [-0.25, 0.50],  # A : gauche, proche
    [ 0.25, 0.50],  # B : droite, proche
    [ 0.25, 1.50],  # C : droite, loin
    [-0.25, 1.50],  # D : gauche, loin
])


class JauneRougeArUco:
    def __init__(self):
        # Seuils HSV du module JauneRouge.
        self.jaune_min = np.uint8([20, 100, 80])
        self.jaune_max = np.uint8([35, 255, 255])

        self.rouge1_min = np.uint8([0, 180, 120])
        self.rouge1_max = np.uint8([6, 255, 255])
        self.rouge2_min = np.uint8([174, 180, 120])
        self.rouge2_max = np.uint8([179, 255, 255])

        self.surface_min = 300
        self.noyau = np.ones((3, 3), np.uint8)

        self.couleurs_precedentes = set()

        aruco = cv2.aruco
        dictionnaire = aruco.getPredefinedDictionary(getattr(aruco, DICTIONNAIRE_ARUCO))
        # Les versions d'OpenCV de JeVois n'exposent pas toutes la même API.
        if hasattr(aruco, "ArucoDetector"):
            self.detecter_marqueurs = aruco.ArucoDetector(dictionnaire).detectMarkers
        else:
            parametres = aruco.DetectorParameters_create()
            self.detecter_marqueurs = lambda gris: aruco.detectMarkers(
                gris, dictionnaire, parameters=parametres
            )

        self.calibration_aruco = None
        demi_cote = COTE_MARQUEUR_MM / 2.0
        self.coins_marqueur = np.float32([
            [-demi_cote, demi_cote, 0],
            [demi_cote, demi_cote, 0],
            [demi_cote, -demi_cote, 0],
            [-demi_cote, -demi_cote, 0],
        ])

        self.homographie = None
        self.zone_image = None

        if all(p is not None for p in POINTS_IMAGE):
            points = np.asarray(POINTS_IMAGE, dtype=np.float32)

            if points.shape != (4, 2) or not np.isfinite(points).all():
                raise ValueError(
                    "Il faut quatre couples (u, v) valides."
                )

            if np.any(points < 0) or np.any(points > 1):
                raise ValueError(
                    "u et v doivent etre entre 0 et 1."
                )

            self.zone_image = cv2.convexHull(points)

            if (
                len(self.zone_image) != 4
                or cv2.contourArea(self.zone_image) < 0.001
                or not cv2.isContourConvex(
                    points.reshape(-1, 1, 2)
                )
            ):
                raise ValueError(
                    "Verifier les reperes et leur ordre A, B, C, D."
                )

            self.homographie = cv2.getPerspectiveTransform(
                points, POINTS_SOL
            )

            if (
                not np.isfinite(self.homographie).all()
                or np.linalg.matrix_rank(self.homographie) < 3
            ):
                raise ValueError("Calibration invalide.")

    def distance_sol(self, u, v):
        if self.homographie is None:
            return None

        matrice = self.homographie

        # Projection du point de contact sur le plan du sol.
        point = matrice.dot(
            np.array([u, v, 1.0])
        )

        if not np.isfinite(point).all():
            return None

        # Reference situee dans la zone calibree.
        reference = np.mean(
            np.asarray(POINTS_IMAGE, dtype=np.float64),
            axis=0
        )

        denom_reference = matrice[2].dot(
            np.array([reference[0], reference[1], 1.0])
        )

        # Refuse les points de l'autre cote de l'horizon.
        if point[2] * denom_reference <= 0:
            return None

        # Refuse une petite bande proche de l'horizon :
        # les distances y deviennent tres instables.
        norme = np.hypot(
            matrice[2, 0], matrice[2, 1]
        )

        if abs(point[2]) < max(1e-9, 0.02 * norme):
            return None

        x, z = point[:2] / point[2]

        if not np.isfinite([x, z]).all() or z < 0:
            return None

        return float(np.hypot(x, z))

    def ajouter_pose_aruco(self, resultat, coins):
        if self.calibration_aruco is None:
            self.calibration_aruco = jevois.loadCameraCalibration("calibration", True)

        matrice, distorsion = self.calibration_aruco
        for marqueur in coins:
            ok, rotation, translation = cv2.solvePnP(
                self.coins_marqueur, marqueur.reshape(4, 2), matrice, distorsion,
                flags=cv2.SOLVEPNP_IPPE_SQUARE
            )
            if not ok:
                continue

            if CUBE_ARUCO:
                sommet = self.coins_marqueur + np.float32([0, 0, COTE_MARQUEUR_MM])
                cube = np.concatenate((self.coins_marqueur, sommet))
                projection, _ = cv2.projectPoints(
                    cube, rotation, translation, matrice, distorsion
                )
                points = np.rint(projection.reshape(-1, 2)).astype(np.int32)
                cv2.polylines(resultat, [points[4:]], True, (255, 180, 0), 2)
                for base, haut in zip(points[:4], points[4:]):
                    cv2.line(resultat, tuple(base), tuple(haut), (255, 180, 0), 2)
            else:
                cv2.drawFrameAxes(
                    resultat, matrice, distorsion, rotation, translation,
                    COTE_MARQUEUR_MM / 2.0
                )

    def detecter_couleurs(self, image, resultat):
        hauteur, largeur = image.shape[:2]
        hsv = cv2.cvtColor(image, cv2.COLOR_BGR2HSV)

        jaune = cv2.inRange(
            hsv, self.jaune_min, self.jaune_max
        )

        rouge = cv2.bitwise_or(
            cv2.inRange(
                hsv, self.rouge1_min, self.rouge1_max
            ),
            cv2.inRange(
                hsv, self.rouge2_min, self.rouge2_max
            )
        )

        couleurs = set()
        if resultat is not None and self.zone_image is not None:
            zone = (
                self.zone_image
                * np.float32([largeur - 1, hauteur - 1])
            ).astype(np.int32)

            cv2.polylines(
                resultat, [zone], True, (255, 200, 0), 1
            )

        for nom, masque, couleur in (
            ("JAUNE", jaune, (0, 255, 255)),
            ("ROUGE", rouge, (0, 0, 255)),
        ):
            masque = cv2.morphologyEx(
                masque, cv2.MORPH_OPEN, self.noyau
            )
            masque = cv2.morphologyEx(
                masque, cv2.MORPH_CLOSE, self.noyau
            )

            contours = cv2.findContours(
                masque,
                cv2.RETR_EXTERNAL,
                cv2.CHAIN_APPROX_SIMPLE
            )[-2]

            for contour in contours:
                if cv2.contourArea(contour) < self.surface_min:
                    continue

                couleurs.add(nom)
                if resultat is None:
                    break

                x, y, w, h = cv2.boundingRect(contour)

                # Le milieu du bas du rectangle est suppose
                # correspondre au contact de l'objet avec le sol.
                pied_x = x + (w - 1) / 2.0
                pied_y = y + h - 1

                # Coordonnees normalisees entre 0 et 1.
                u = pied_x / (largeur - 1)
                v = pied_y / (hauteur - 1)

                distance = self.distance_sol(u, v)

                if (
                    x == 0
                    or x + w == largeur
                    or y + h == hauteur
                ):
                    mesure = "objet coupe"
                elif self.homographie is None:
                    mesure = "a calibrer"
                elif distance is None:
                    mesure = "distance indeterminee"
                else:
                    mesure = "~ {:.2f} m".format(distance)

                cv2.rectangle(
                    resultat,
                    (x, y),
                    (x + w - 1, pied_y),
                    couleur,
                    2
                )

                cv2.circle(
                    resultat,
                    (int(round(pied_x)), pied_y),
                    4,
                    couleur,
                    -1
                )

                ty = max(40, y - 24)

                textes = (
                    (nom + " " + mesure, ty),
                    (
                        "u={:.4f} v={:.4f}".format(u, v),
                        ty + 18
                    )
                )

                for texte, yy in textes:
                    cv2.putText(
                        resultat, texte, (x, yy),
                        cv2.FONT_HERSHEY_SIMPLEX,
                        0.5, (0, 0, 0), 3
                    )
                    cv2.putText(
                        resultat, texte, (x, yy),
                        cv2.FONT_HERSHEY_SIMPLEX,
                        0.5, couleur, 1
                    )

        if resultat is None:
            return couleurs

        if self.homographie is None:
            statut = "A CALIBRER : renseigner POINTS_IMAGE"
        else:
            statut = "Distance au sol estimee"

        cv2.putText(
            resultat, statut, (5, 20),
            cv2.FONT_HERSHEY_SIMPLEX,
            0.5, (255, 255, 255), 1
        )

        return couleurs

    def traiter(self, image, afficher=True):
        # Les deux détecteurs lisent la trame originale, sans annotations.
        gris = cv2.cvtColor(image, cv2.COLOR_BGR2GRAY)
        coins, ids, _ = self.detecter_marqueurs(gris)
        resultat = image.copy() if afficher else None
        couleurs = self.detecter_couleurs(image, resultat)

        for nom in ("ROUGE", "JAUNE"):
            if nom in couleurs and nom not in self.couleurs_precedentes:
                jevois.sendSerial("Couleur détécté : " + nom)
        self.couleurs_precedentes = couleurs

        if resultat is not None and ids is not None:
            cv2.aruco.drawDetectedMarkers(resultat, coins, ids)
            if POSE_ARUCO:
                self.ajouter_pose_aruco(resultat, coins)

        return resultat

    def processGUI(self, inframe, helper):
        helper.startFrame()

        image = inframe.getCvBGRp()
        resultat = self.traiter(image)

        affichage = cv2.cvtColor(
            resultat, cv2.COLOR_BGR2RGBA
        )

        helper.drawImage(
            "detections", affichage, True, False, False
        )

        helper.endFrame()

    def process(self, inframe, outframe):
        image = inframe.getCvBGR()
        outframe.sendCv(self.traiter(image))

    def processNoUSB(self, inframe):
        self.traiter(inframe.getCvBGR(), afficher=False)
