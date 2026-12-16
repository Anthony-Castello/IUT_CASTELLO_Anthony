using System;
using System.Globalization;

namespace Robotinterface
{
    /// <summary>
    /// Décodage des trames de la caméra JeVois-Pro (relayées par le robot) et de la localisation
    /// par chaînage de quaternions calculée par le robot. Aucune dépendance WPF : testable seul.
    /// </summary>
    public static class CameraLocalisation
    {
        public const int CameraAruco = 0x0090;        // 32 octets
        public const int CameraCouleurs = 0x0091;     // 28 octets
        public const int CameraChaine = 0x0094;       // 60 octets
        public const int LocalisationAruco = 0x00A0;  // 84 octets (60 ou 76 pour les anciennes versions du robot)

        internal static readonly CultureInfo Fr = CultureInfo.GetCultureInfo("fr-FR");

        internal static string F(double v, string format = "N3") => v.ToString(format, Fr);
    }

    /// <summary>Trame 0x0090 : marqueur suivi par la caméra.</summary>
    public class CameraArucoData
    {
        public int Etat;            // 0 OK, 1 sans calibration, 2 pose invalide, 3 aucun marqueur
        public int NbMarqueurs;
        public int Id;              // 0xFFFF si aucun
        public float DistanceCm, XCm, YCm, ZCm, AngleDeg, U, V;

        public static CameraArucoData? Lire(byte[] p)
        {
            if (p.Length != 32) return null;
            return new CameraArucoData
            {
                Etat = p[0], NbMarqueurs = p[1], Id = BitConverter.ToUInt16(p, 2),
                DistanceCm = BitConverter.ToSingle(p, 4), XCm = BitConverter.ToSingle(p, 8),
                YCm = BitConverter.ToSingle(p, 12), ZCm = BitConverter.ToSingle(p, 16),
                AngleDeg = BitConverter.ToSingle(p, 20), U = BitConverter.ToSingle(p, 24), V = BitConverter.ToSingle(p, 28)
            };
        }

        public static string NomEtat(int etat) => etat switch
        {
            0 => "OK",
            1 => "sans calibration",
            2 => "pose invalide",
            3 => "aucun marqueur",
            _ => "état " + etat
        };

        public override string ToString()
        {
            if (Etat == 3) return "Caméra : aucun ArUco visible";
            string s = $"Caméra : ArUco {Id} ({NbMarqueurs} visible(s)) — {NomEtat(Etat)}";
            if (Etat == 0)
                s += $" — distance {CameraLocalisation.F(DistanceCm, "N1")} cm, angle {CameraLocalisation.F(AngleDeg, "N1")}°";
            return s;
        }
    }

    /// <summary>Trame 0x0094 : liens caméra ↔ ArUco pour le chaînage (m, quaternions w x y z).</summary>
    public class CameraChaineData
    {
        public int Etat, Drapeaux, Id;
        public double[] ArC_t = new double[3], ArC_q = new double[4];   // ArUco vu depuis la caméra
        public double[] CAr_t = new double[3], CAr_q = new double[4];   // caméra vue depuis l'ArUco
        public bool Ambigue => (Drapeaux & 0x02) != 0;

        public static CameraChaineData? Lire(byte[] p)
        {
            if (p.Length != 60) return null;
            var d = new CameraChaineData { Etat = p[0], Drapeaux = p[1], Id = BitConverter.ToUInt16(p, 2) };
            for (int i = 0; i < 3; i++) d.ArC_t[i] = BitConverter.ToSingle(p, 4 + 4 * i);
            for (int i = 0; i < 4; i++) d.ArC_q[i] = BitConverter.ToSingle(p, 16 + 4 * i);
            for (int i = 0; i < 3; i++) d.CAr_t[i] = BitConverter.ToSingle(p, 32 + 4 * i);
            for (int i = 0; i < 4; i++) d.CAr_q[i] = BitConverter.ToSingle(p, 44 + 4 * i);
            return d;
        }

        static string V(double[] v, string format) =>
            "(" + string.Join("  ", Array.ConvertAll(v, x => CameraLocalisation.F(x, format))) + ")";

        public string TexteArC() => Etat != 0 ? "Ar/C : —" : $"Ar/C : t = {V(ArC_t, "N3")} m   q = {V(ArC_q, "N4")}";
        public string TexteCAr() => Etat != 0 ? "C/Ar : —" :
            $"C/Ar : t = {V(CAr_t, "N3")} m   q = {V(CAr_q, "N4")}" + (Ambigue ? "   (orientation ambiguë)" : "");
    }

    /// <summary>
    /// Trame 0x00A0 : position du robot calculée par le robot (chaînage de quaternions).
    /// Deux estimations : "table Eurobot" (ArUco présent dans la table du robot) et "repère ArUco"
    /// (toujours calculée : robot par rapport au marqueur vu).
    /// </summary>
    public class LocalisationData
    {
        public int Etat, Id;
        public float X, Y, Theta, Z, InclinaisonDeg;
        public float ArucoRobotX, ArucoRobotY, ArucoRobotZ;  // ArUco vu depuis le centre du robot
        public float ArucoX, ArucoY, ArucoCapDeg;            // ArUco utilisé (table du robot)
        public float OdoX, OdoY, OdoTheta;                   // odométrie au même instant
        public int RelEtat = -1;                             // -1 : non envoyée (ancienne version du robot)
        public float RelX, RelY, RelTheta;                   // robot dans le repère au sol de l'ArUco vu
        public bool AvecHauteurCamera;
        public float CameraZ;                                // hauteur de la caméra au-dessus du sol (table)
        public float RelCameraZ;                             // hauteur de la caméra au-dessus du centre de l'ArUco

        public static LocalisationData? Lire(byte[] p)
        {
            if (p.Length != 60 && p.Length != 76 && p.Length != 84) return null;
            float f(int i) => BitConverter.ToSingle(p, i);
            var d = new LocalisationData
            {
                Etat = p[0], Id = BitConverter.ToUInt16(p, 2),
                X = f(4), Y = f(8), Theta = f(12), Z = f(16), InclinaisonDeg = f(20),
                ArucoRobotX = f(24), ArucoRobotY = f(28), ArucoRobotZ = f(32),
                ArucoX = f(36), ArucoY = f(40), ArucoCapDeg = f(44),
                OdoX = f(48), OdoY = f(52), OdoTheta = f(56)
            };
            if (p.Length >= 76)
            {
                d.RelEtat = p[60];
                d.RelX = f(64); d.RelY = f(68); d.RelTheta = f(72);
            }
            if (p.Length >= 84)
            {
                d.AvecHauteurCamera = true;
                d.CameraZ = f(76); d.RelCameraZ = f(80);
            }
            return d;
        }

        /// <summary>Position calculée (état OK, ou INCOHERENT pour le diagnostic).</summary>
        public bool PositionCalculee => Etat == 0 || Etat == 4;

        public static string NomEtat(int etat) => etat switch
        {
            0 => "OK",
            1 => "ArUco absent de la table du robot",
            2 => "orientation ambiguë (non utilisée)",
            3 => "pas de marqueur",
            4 => "INCOHÉRENT (vérifier montage caméra / table ArUco)",
            _ => "état " + etat
        };

        public string TexteRobot()
        {
            if (!PositionCalculee) return $"Estimation position robot (table Eurobot) : {NomEtat(Etat)}";
            return $"Estimation position robot (table Eurobot, ArUco {Id}) : x = {CameraLocalisation.F(X)} m   y = {CameraLocalisation.F(Y)} m   " +
                   $"θ = {CameraLocalisation.F(Theta * 180 / Math.PI, "N1")}°" +
                   (AvecHauteurCamera ? $"   — caméra : z = {CameraLocalisation.F(CameraZ)} m (sol)" : "") +
                   $"   — {NomEtat(Etat)}";
        }

        /// <summary>Position calculée dans le repère ArUco (OK, ou ambiguë pour information).</summary>
        public bool PositionRelativeCalculee => RelEtat == 0 || RelEtat == 2;

        public string TexteRelatif()
        {
            if (RelEtat < 0) return "Estimation position robot (repère ArUco) : non envoyée (mettre à jour le programme du robot)";
            if (!PositionRelativeCalculee) return $"Estimation position robot (repère ArUco) : {NomEtat(RelEtat)}";
            return $"Estimation position robot (repère ArUco {Id}) : x = {CameraLocalisation.F(RelX)} m   y = {CameraLocalisation.F(RelY)} m   " +
                   $"θ = {CameraLocalisation.F(RelTheta * 180 / Math.PI, "N1")}°" +
                   (AvecHauteurCamera ? $"   — caméra : z = {CameraLocalisation.F(RelCameraZ)} m (centre ArUco)" : "") +
                   (RelEtat == 2 ? "   — orientation ambiguë" : "");
        }

        public string TexteControle() => !PositionCalculee ? "" :
            $"Contrôle : z = {CameraLocalisation.F(Z * 1000, "N0")} mm   inclinaison = {CameraLocalisation.F(InclinaisonDeg, "N1")}°   (≈ 0 si les réglages sont bons)";

        public string TexteArucoRobot() => Etat == 3 ? "" :
            $"ArUco {Id} vu depuis le centre du robot : x = {CameraLocalisation.F(ArucoRobotX)}  y = {CameraLocalisation.F(ArucoRobotY)}  z = {CameraLocalisation.F(ArucoRobotZ)} m";

        public string TexteEcartOdometrie()
        {
            if (!PositionCalculee) return $"Odométrie : x = {CameraLocalisation.F(OdoX)} m   y = {CameraLocalisation.F(OdoY)} m   θ = {CameraLocalisation.F(OdoTheta * 180 / Math.PI, "N1")}°";
            double d = Math.Sqrt((X - OdoX) * (X - OdoX) + (Y - OdoY) * (Y - OdoY)) * 1000;
            double dTheta = (Theta - OdoTheta) * 180 / Math.PI;
            while (dTheta > 180) dTheta -= 360;
            while (dTheta < -180) dTheta += 360;
            return $"Odométrie : x = {CameraLocalisation.F(OdoX)} m   y = {CameraLocalisation.F(OdoY)} m   θ = {CameraLocalisation.F(OdoTheta * 180 / Math.PI, "N1")}°" +
                   $"   — écart ArUco/odométrie : {CameraLocalisation.F(d, "N0")} mm, {CameraLocalisation.F(dTheta, "N1")}°";
        }
    }
}
