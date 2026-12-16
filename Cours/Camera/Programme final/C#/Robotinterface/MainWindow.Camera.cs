using System.Windows.Media;

namespace Robotinterface
{
    /// <summary>
    /// Partie de MainWindow consacrée à la caméra JeVois-Pro et à la localisation par chaînage
    /// de quaternions (trames 0x0090, 0x0094 et 0x00A0). Appelée par ProcessDecodedMessage.
    /// </summary>
    public partial class MainWindow
    {
        private void TraiterTrameCameraLocalisation(int msgFunction, byte[] msgPayload)
        {
            switch (msgFunction)
            {
                case CameraLocalisation.CameraAruco:
                    var aruco = CameraArucoData.Lire(msgPayload);
                    if (aruco == null) return;
                    robot.cameraAruco = aruco;
                    TextCameraAruco.Text = aruco.ToString();
                    break;

                case CameraLocalisation.CameraChaine:
                    var chaine = CameraChaineData.Lire(msgPayload);
                    if (chaine == null) return;
                    robot.cameraChaine = chaine;
                    TextChaineArC.Text = chaine.TexteArC();
                    TextChaineCAr.Text = chaine.TexteCAr();
                    break;

                case CameraLocalisation.LocalisationAruco:
                    var loc = LocalisationData.Lire(msgPayload);
                    if (loc == null) return;
                    robot.localisation = loc;
                    TextRobotAruco.Text = loc.TexteRobot();
                    TextRobotAruco.Foreground = loc.Etat == 0 ? Brushes.ForestGreen : Brushes.DarkOrange;
                    TextRobotRelatif.Text = loc.TexteRelatif();
                    TextRobotRelatif.Foreground = loc.RelEtat == 0 ? Brushes.ForestGreen : Brushes.DarkOrange;
                    TextControleAruco.Text = loc.TexteControle();
                    TextArucoRobot.Text = loc.TexteArucoRobot();
                    TextEcartOdometrie.Text = loc.TexteEcartOdometrie();

                    // Carte : ArUco de la table du robot, position estimée et rayon de vision.
                    if (loc.PositionCalculee)
                        GhostVisualizer.SetAruco(loc.Id, loc.ArucoX, loc.ArucoY, loc.ArucoCapDeg);
                    GhostVisualizer.UpdateEstimation(loc.PositionCalculee, loc.X, loc.Y, loc.Theta, loc.Etat == 0, loc.Id);
                    break;
            }
        }
    }
}
