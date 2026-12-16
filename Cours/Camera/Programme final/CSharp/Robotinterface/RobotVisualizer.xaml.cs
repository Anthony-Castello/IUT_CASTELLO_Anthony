using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Navigation;
using System.Windows.Shapes;

namespace Robotinterface // À adapter au nom de votre projet
{
    public partial class RobotVisualizer : UserControl
    {
        // Échelle de la grille : -1 à 1 m par défaut, agrandie automatiquement si un ArUco
        // ou la position estimée sort du cadre.
        private double GridMin = -1.0;
        private double GridMax = 1.0;
        private double GridRange => GridMax - GridMin;

        // Stockage de l'état actuel et de l'historique
        private double currentX = 0;
        private double currentY = 0;
        private double currentAngleRad = 0;

        // Liste stockant les coordonnées mathématiques [x, y]
        private List<Point> pathHistory = new List<Point>();

        // Localisation ArUco (chaînage de quaternions calculé par le robot)
        private bool estimationVisible = false;
        private bool estimationValide = false;
        private double estX = 0, estY = 0, estAngleRad = 0;
        private int arucoVuId = -1;
        private readonly List<Point> estimationHistory = new List<Point>();
        private const int EstimationHistoryMax = 300;
        private readonly Dictionary<int, (double X, double Y, double CapDeg)> arucos = new Dictionary<int, (double X, double Y, double CapDeg)>();

        public RobotVisualizer()
        {
            InitializeComponent();

            // On initialise l'historique avec le point de départ au centre
            pathHistory.Add(new Point(0, 0));
        }

        /// <summary>
        /// Met à jour la position du robot et ajoute le point à la trace.
        /// </summary>
        public void UpdateRobot(double x, double y, double angleRadian)
        {
            // Détection de la commande de Reset
            if (x == 0 && y == 0 && angleRadian == 0)
            {
                // Mise à jour des coordonnées en mémoire
                currentX = 0;
                currentY = 0;
                currentAngleRad = 0;

                // On efface l'historique et on place le nouveau point de départ
                ClearTrail();

                // On replace visuellement le robot au centre
                DrawRobot();

                // On sort de la fonction immédiatement pour empêcher le tracé
                return;
            }

            // Comportement normal si ce n'est pas un reset
            currentX = x;
            currentY = y;
            currentAngleRad = angleRadian;

            // Ajouter la nouvelle position à l'historique
            pathHistory.Add(new Point(x, y));

            DrawRobot();
            UpdateTrailDrawing();
        }

        /// <summary>
        /// Efface l'historique de la trace.
        /// </summary>
        public void ClearTrail()
        {
            pathHistory.Clear();
            // On conserve toujours la position actuelle pour ne pas casser la ligne suivante
            pathHistory.Add(new Point(currentX, currentY));
            RobotTrail.Points.Clear();
        }

        /// <summary>
        /// S'occupe uniquement de placer visuellement la flèche
        /// </summary>
        private void DrawRobot()
        {
            if (GridCanvas.ActualWidth == 0 || GridCanvas.ActualHeight == 0) return;

            // Rotation
            RobotRotation.Angle = -(currentAngleRad * 180.0 / Math.PI);

            // Mise à l'échelle
            double pixelsPerUnitX = GridCanvas.ActualWidth / GridRange;
            double pixelsPerUnitY = GridCanvas.ActualHeight / GridRange;

            // Position sur l'écran
            double screenX = (GridCanvas.ActualWidth / 2.0) + (currentX * pixelsPerUnitX);
            double screenY = (GridCanvas.ActualHeight / 2.0) - (currentY * pixelsPerUnitY);

            Canvas.SetLeft(RobotArrow, screenX - (RobotArrow.Width / 2.0));
            Canvas.SetTop(RobotArrow, screenY - (RobotArrow.Height / 2.0));
        }

        /// <summary>
        /// S'occupe de redessiner la ligne de trace
        /// </summary>
        private void UpdateTrailDrawing()
        {
            if (GridCanvas.ActualWidth == 0 || GridCanvas.ActualHeight == 0) return;

            double pixelsPerUnitX = GridCanvas.ActualWidth / GridRange;
            double pixelsPerUnitY = GridCanvas.ActualHeight / GridRange;

            RobotTrail.Points.Clear();
            foreach (Point p in pathHistory)
            {
                double sx = (GridCanvas.ActualWidth / 2.0) + (p.X * pixelsPerUnitX);
                double sy = (GridCanvas.ActualHeight / 2.0) - (p.Y * pixelsPerUnitY);
                RobotTrail.Points.Add(new Point(sx, sy));
            }
        }

        private void Canvas_SizeChanged(object sender, SizeChangedEventArgs e)
        {
            DrawGrid();

            // Le redimensionnement met juste à jour le visuel sans ajouter de points à l'historique
            DrawRobot();
            UpdateTrailDrawing();
            DrawLocalisation();
        }

        // ------------------------------------------------------------------ Localisation ArUco

        /// <summary>
        /// Déclare (ou met à jour) un ArUco de la table du robot : position sur le terrain (m)
        /// et cap de sa face (degrés, 0 = vers +X).
        /// </summary>
        public void SetAruco(int id, double x, double y, double capDeg)
        {
            arucos[id] = (x, y, capDeg);
            AjusterEchelle(x, y);
            DrawLocalisation();
        }

        /// <summary>
        /// Position du robot calculée par chaînage de quaternions. valide = false : dessinée en orange
        /// (état incohérent). visible = false : pas de position calculée (flèche cachée).
        /// </summary>
        public void UpdateEstimation(bool visible, double x, double y, double angleRadian, bool valide, int arucoId)
        {
            estimationVisible = visible;
            arucoVuId = arucoId;
            if (visible)
            {
                estX = x;
                estY = y;
                estAngleRad = angleRadian;
                estimationValide = valide;
                if (valide)
                {
                    estimationHistory.Add(new Point(x, y));
                    if (estimationHistory.Count > EstimationHistoryMax) estimationHistory.RemoveAt(0);
                }
                AjusterEchelle(x, y);
            }
            DrawLocalisation();
        }

        /// <summary>Efface la trace des positions estimées.</summary>
        public void ClearEstimationTrail()
        {
            estimationHistory.Clear();
            DrawLocalisation();
        }

        private Point VersEcran(double x, double y)
        {
            double pixelsPerUnitX = GridCanvas.ActualWidth / GridRange;
            double pixelsPerUnitY = GridCanvas.ActualHeight / GridRange;
            return new Point((GridCanvas.ActualWidth / 2.0) + (x * pixelsPerUnitX),
                             (GridCanvas.ActualHeight / 2.0) - (y * pixelsPerUnitY));
        }

        // Agrandit la grille (symétrique autour de 0) pour que le point reste visible.
        private void AjusterEchelle(double x, double y)
        {
            double besoin = Math.Max(Math.Abs(x), Math.Abs(y)) + 0.3;
            if (besoin <= GridMax) return;
            GridMax = Math.Ceiling(besoin);
            GridMin = -GridMax;
            DrawGrid();
            DrawRobot();
            UpdateTrailDrawing();
        }

        private void DrawLocalisation()
        {
            if (GridCanvas.ActualWidth == 0 || GridCanvas.ActualHeight == 0) return;

            // Marqueurs : plaque (trait épais), direction de la face (trait fin) et numéro.
            ArucoLayer.Children.Clear();
            SolidColorBrush arucoBrush = new SolidColorBrush(Color.FromRgb(255, 225, 77));
            foreach (var a in arucos)
            {
                double cap = a.Value.CapDeg * Math.PI / 180.0;
                double demiPlaque = 0.06, normale = 0.12; // m
                Point p1 = VersEcran(a.Value.X - Math.Sin(cap) * demiPlaque, a.Value.Y + Math.Cos(cap) * demiPlaque);
                Point p2 = VersEcran(a.Value.X + Math.Sin(cap) * demiPlaque, a.Value.Y - Math.Cos(cap) * demiPlaque);
                Point c = VersEcran(a.Value.X, a.Value.Y);
                Point n = VersEcran(a.Value.X + Math.Cos(cap) * normale, a.Value.Y + Math.Sin(cap) * normale);
                bool vu = estimationVisible && a.Key == arucoVuId;
                ArucoLayer.Children.Add(new Line { X1 = p1.X, Y1 = p1.Y, X2 = p2.X, Y2 = p2.Y, Stroke = arucoBrush, StrokeThickness = vu ? 6 : 4 });
                ArucoLayer.Children.Add(new Line { X1 = c.X, Y1 = c.Y, X2 = n.X, Y2 = n.Y, Stroke = arucoBrush, StrokeThickness = 1 });
                TextBlock label = new TextBlock { Text = "ArUco " + a.Key, Foreground = arucoBrush, FontSize = 10 };
                Canvas.SetLeft(label, c.X + 6);
                Canvas.SetTop(label, c.Y + 4);
                ArucoLayer.Children.Add(label);
            }

            // Trace des positions estimées
            EstimationTrail.Points.Clear();
            foreach (Point p in estimationHistory)
                EstimationTrail.Points.Add(VersEcran(p.X, p.Y));

            if (!estimationVisible)
            {
                EstimationArrow.Visibility = Visibility.Collapsed;
                VisionRay.Visibility = Visibility.Collapsed;
                return;
            }

            // Flèche du robot estimé (verte si valide, orange si incohérent)
            Point e = VersEcran(estX, estY);
            EstimationArrow.Fill = estimationValide ? new SolidColorBrush(Color.FromRgb(76, 217, 100))
                                                    : new SolidColorBrush(Color.FromRgb(255, 149, 0));
            EstimationRotation.Angle = -(estAngleRad * 180.0 / Math.PI);
            Canvas.SetLeft(EstimationArrow, e.X - (EstimationArrow.Width / 2.0));
            Canvas.SetTop(EstimationArrow, e.Y - (EstimationArrow.Height / 2.0));
            EstimationArrow.Visibility = Visibility.Visible;

            // Rayon de vision : robot estimé -> ArUco vu
            if (arucos.TryGetValue(arucoVuId, out var vu2))
            {
                Point m = VersEcran(vu2.X, vu2.Y);
                VisionRay.X1 = e.X; VisionRay.Y1 = e.Y; VisionRay.X2 = m.X; VisionRay.Y2 = m.Y;
                VisionRay.Visibility = Visibility.Visible;
            }
            else VisionRay.Visibility = Visibility.Collapsed;
        }

        private void DrawGrid()
        {
            GridCanvas.Children.Clear();
            double width = GridCanvas.ActualWidth;
            double height = GridCanvas.ActualHeight;

            if (width == 0 || height == 0) return;

            double pixelsPerUnitX = width / GridRange;
            double pixelsPerUnitY = height / GridRange;

            SolidColorBrush gridBrush = new SolidColorBrush(Color.FromArgb(50, 255, 255, 255));
            SolidColorBrush axisBrush = new SolidColorBrush(Color.FromArgb(100, 255, 255, 255));
            SolidColorBrush textBrush = new SolidColorBrush(Color.FromArgb(150, 255, 255, 255));

            for (int i = (int)GridMin; i <= (int)GridMax; i++)
            {
                // Lignes verticales
                double screenX = (width / 2.0) + (i * pixelsPerUnitX);
                Line vLine = new Line { X1 = screenX, Y1 = 0, X2 = screenX, Y2 = height, Stroke = i == 0 ? axisBrush : gridBrush, StrokeThickness = i == 0 ? 2 : 1 };
                GridCanvas.Children.Add(vLine);

                // Lignes horizontales
                double screenY = (height / 2.0) - (i * pixelsPerUnitY);
                Line hLine = new Line { X1 = 0, Y1 = screenY, X2 = width, Y2 = screenY, Stroke = i == 0 ? axisBrush : gridBrush, StrokeThickness = i == 0 ? 2 : 1 };
                GridCanvas.Children.Add(hLine);

                // Ajout des valeurs numériques (on évite de les superposer sur le 0 central)
                if (i != 0)
                {
                    // Légende Axe X
                    TextBlock textX = new TextBlock { Text = i.ToString(), Foreground = textBrush, FontSize = 10 };
                    Canvas.SetLeft(textX, screenX + 3);
                    Canvas.SetTop(textX, (height / 2.0) + 3);
                    GridCanvas.Children.Add(textX);

                    // Légende Axe Y
                    TextBlock textY = new TextBlock { Text = i.ToString(), Foreground = textBrush, FontSize = 10 };
                    Canvas.SetLeft(textY, (width / 2.0) + 5);
                    Canvas.SetTop(textY, screenY - 15);
                    GridCanvas.Children.Add(textY);
                }
            }

            // Le repère "0" central
            TextBlock textZero = new TextBlock { Text = "0", Foreground = textBrush, FontSize = 10 };
            Canvas.SetLeft(textZero, (width / 2.0) + 3);
            Canvas.SetTop(textZero, (height / 2.0) + 3);
            GridCanvas.Children.Add(textZero);

            // Identifiants des axes (X à droite, Y en haut)
            TextBlock labelX = new TextBlock { Text = "X", Foreground = Brushes.White, FontWeight = FontWeights.Bold };
            Canvas.SetLeft(labelX, width - 15);
            Canvas.SetTop(labelX, (height / 2.0) - 20);
            GridCanvas.Children.Add(labelX);

            TextBlock labelY = new TextBlock { Text = "Y", Foreground = Brushes.White, FontWeight = FontWeights.Bold };
            Canvas.SetLeft(labelY, (width / 2.0) + 10);
            Canvas.SetTop(labelY, 5);
            GridCanvas.Children.Add(labelY);
        }
    }
}