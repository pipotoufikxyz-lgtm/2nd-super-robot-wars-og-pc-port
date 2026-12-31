// OG2 Launcher: pick your game copy, wait, play. The window is Main.xaml; the work is done by port/setup/setup.py.
// Needs only the .NET Framework that comes with Windows 10 and 11. Build with build.py.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Interop;
using System.Windows.Markup;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

[assembly: AssemblyTitle("OG2 Launcher")]
[assembly: AssemblyProduct("2nd Super Robot Wars OG, PC version")]
[assembly: AssemblyVersion("1.0.0.0")]

/// <summary>Line drawing of the disc. Its tracks fill from the hub outward, the way a disc is read.</summary>
class Disc : FrameworkElement
{
    public static readonly DependencyProperty ValueProperty = DependencyProperty.Register("Value", typeof(double), typeof(Disc),
        new FrameworkPropertyMetadata(0.0, FrameworkPropertyMetadataOptions.AffectsRender));
    public double Value { get { return (double)GetValue(ValueProperty); } set { SetValue(ValueProperty, value); } }
    public string Label = "";
    public bool Hot, Stopped;
    const double C = 220, Hub = 74, Rim = 192;

    static Pen P(string c, double w) { var p = new Pen(new SolidColorBrush((Color)ColorConverter.ConvertFromString(c)), w); p.Freeze(); return p; }
    static readonly Pen Ink = P("#17181A", 1.5), Thin = P("#17181A", 1), Faint = P("#2E17181A", 1), Red = P("#C4161C", 2), Done = P("#17181A", 1.6);

    protected override void OnRender(DrawingContext d)
    {
        var c = new Point(C, C);
        double head = Hub + (Rim - Hub) * Math.Max(0, Math.Min(1, Value));
        for (double r = Hub; r <= Rim + .1; r += (Rim - Hub) / 29) d.DrawEllipse(null, Value > 0 && r <= head ? Done : Faint, c, r, r);
        d.DrawEllipse(null, Hot ? Red : Ink, c, 200, 200);
        d.DrawEllipse(null, Thin, c, 64, 64);
        d.DrawEllipse(null, Faint, c, 46, 46);
        d.DrawEllipse(Brushes.Transparent, Ink, c, 25, 25);
        // centre lines, as on a technical drawing
        var dash = new Pen(Thin.Brush, 1) { DashStyle = new DashStyle(new double[] { 12, 4, 2, 4 }, 0) };
        d.DrawLine(dash, new Point(C - 14, C), new Point(C + 14, C)); d.DrawLine(dash, new Point(C, C - 14), new Point(C, C + 14));
        // the reading head on its rail, with the figure at the end of its leader line
        if (Label != "")
        {
            double a = -Math.PI / 4, x = C + head * Math.Cos(a), y = C + head * Math.Sin(a);
            if (Value > 0)
            {
                d.DrawEllipse(null, Red, c, head, head);
                var paper = new SolidColorBrush(Color.FromRgb(0xF4, 0xF3, 0xEE));
                d.DrawEllipse(paper, Red, new Point(x, y), 6, 6);
            }
            else { x = C + 200 * Math.Cos(a); y = C + 200 * Math.Sin(a); d.DrawEllipse(Ink.Brush, null, new Point(x, y), 3, 3); }
            var t = new FormattedText(Label, CultureInfo.InvariantCulture, FlowDirection.LeftToRight,
                new Typeface(new FontFamily("Bahnschrift, Segoe UI"), FontStyles.Normal, FontWeights.Normal, FontStretches.Normal), Value > 0 ? 26 : 14, Ink.Brush, 1.0);
            double end = 436 - t.Width, up = 30;
            d.DrawLine(Thin, new Point(x + 5, y - 5), new Point(Math.Min(x + 5 + Math.Max(0, y - 5 - up), 436), up));
            d.DrawLine(Thin, new Point(Math.Min(x + 5 + Math.Max(0, y - 5 - up), end), up), new Point(436, up));
            d.DrawText(t, new Point(end, up - t.Height - 2));
        }
    }
}

class App
{
    const string PyUrl = "https://api.nuget.org/v3-flatcontainer/python/3.14.11/python.3.14.11.nupkg";
    const string PySha = "8a4fa1ea5416120d30b6488ac4757cd0ccca3f132e3b7da22d696ccad30090ae";
    static readonly string Me = Assembly.GetExecutingAssembly().Location;
    static readonly string StateFile = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "OG2 Launcher", "state.txt");
    // step, title, what happens, share of the whole time
    static readonly string[][] StepInfo = {
        new[] { "tools", "Getting the tools", "Downloading the compiler, RPCS3 and the English translation.", "@tools@" },
        new[] { "copy", "Reading your game copy", "Your copy stays as it is.", "@copy@" },
        new[] { "decrypt", "Opening the game program", "RPCS3 does this in the background.", "@decrypt@" },
        new[] { "translate", "Putting in the English text", "Story, battles, menus and map names.", "@translate@" },
        new[] { "generate", "Turning PS3 code into PC code", "The game program becomes C++ source code.", "@generate@" },
        new[] { "build", "Building the PC program", "This is the long one. Your PC will be busy, but you can keep using it.", "@build@" },
        new[] { "finish", "Cleaning up", "Removing the tools and temporary files.", "@finish@" } };

    Window win; Grid root; Disc disc; string game = "", baseDir = ""; bool ownBase;
    Process proc; IntPtr job; StreamWriter log; int step = -1; double stepPct; DateTime stepStart; string fail; bool pausing, finished;
    readonly List<Grid> rows = new List<Grid>(); DispatcherTimer tick;

    T F<T>(string n) where T : class { return (T)root.FindName(n); }

    [STAThread]
    static void Main(string[] a)
    {
        ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12 | (SecurityProtocolType)12288;
        RenderOptions.ProcessRenderMode = RenderMode.SoftwareOnly; // a still page needs no graphics card
        var app = new App();
        if (a.Length > 2 && a[0] == "--picture") { app.Picture(a[1], a[2], a.Length > 3 ? a[3] : ""); return; }
        bool first; using (new Mutex(true, "Local\\OG2Launcher", out first))
        {
            if (!first) return;
            app.Build(); app.Load();
            // --game <copy> [--base <install folder>]: start setup without choosing
            int g = Array.IndexOf(a, "--game"), b = Array.IndexOf(a, "--base");
            if (g >= 0 && g + 1 < a.Length) app.win.Loaded += delegate { if (b >= 0 && b + 1 < a.Length) { app.ownBase = true; app.SetBase(a[b + 1]); } app.Chosen(a[g + 1]); };
            new Application { ShutdownMode = ShutdownMode.OnMainWindowClose }.Run(app.win);
        }
    }

    static Stream Res(string n) { return Assembly.GetExecutingAssembly().GetManifestResourceStream(n); }

    void Build()
    {
        using (var s = Res("Main.xaml")) root = (Grid)XamlReader.Load(s);
        win = new Window { Title = "2nd Super Robot Wars OG", Content = root, SizeToContent = SizeToContent.WidthAndHeight, ResizeMode = ResizeMode.CanMinimize,
            WindowStartupLocation = WindowStartupLocation.CenterScreen };
        root.Width = 980; root.Height = 620;
        using (var s = Res("icon.ico")) if (s != null) win.Icon = BitmapFrame.Create(s, BitmapCreateOptions.None, BitmapCacheOption.OnLoad);
        disc = new Disc { Width = 440, Height = 440 }; F<Canvas>("DiscHost").Children.Add(disc);

        F<Button>("PickFolder").Click += delegate { var p = Dialog(true, null); if (p != null) Chosen(p); };
        F<Button>("PickIso").Click += delegate { var p = Dialog(false, "PS3 disc image|*.iso;*.zip"); if (p != null) Chosen(p); };
        F<Button>("ChangeBase").Click += delegate { var p = Dialog(true, null); if (p != null) { ownBase = true; SetBase(Path.GetFileName(p) == "OG2-PC" ? p : Path.Combine(p, "OG2-PC")); } };
        F<Hyperlink>("Licence").Click += delegate { Open("https://visualstudio.microsoft.com/license-terms/vs2022-ga-diagnosticbuildtools/"); };
        F<Button>("Pause").Click += delegate { Pause(); };
        F<Button>("Resume").Click += delegate
        {
            if ((string)F<Button>("Resume").Content == "Choose PS3UPDAT.PUP")
            {
                var p = Dialog(false, "PS3 system software|*.PUP"); if (p == null) return;
                try { File.Copy(p, Path.Combine(baseDir, "PS3UPDAT.PUP"), true); } catch (Exception e) { Failed(e.Message); return; }
            }
            Start();
        };
        F<Button>("Restart").Click += delegate { Show("Choose"); };
        F<Button>("OpenLog").Click += delegate { Open(Path.Combine(baseDir, "setup.log")); };
        F<Button>("Play").Click += delegate { Play(); };
        F<Button>("OpenSaves").Click += delegate { var d = Path.Combine(baseDir, "play", "data", "dev_hdd0", "home", "00000001", "savedata"); Directory.CreateDirectory(d); Open(d); };
        F<Button>("Shortcut").Click += delegate { MakeShortcut(); };
        F<Button>("ShowControls").Click += delegate
        {
            var g = F<Grid>("Controls"); bool on = g.Visibility != Visibility.Visible;
            g.Visibility = on ? Visibility.Visible : Visibility.Collapsed; F<Button>("ShowControls").Content = on ? "Close controls" : "Controls";
        };
        RoutedEventHandler full = delegate { WritePrivateProfileString("video", "fullscreen", F<CheckBox>("Full").IsChecked == true ? "1" : "0", Ini); };
        F<CheckBox>("Full").Checked += full; F<CheckBox>("Full").Unchecked += full;
        root.DragEnter += (o, e) => { disc.Hot = Dropped(e) != null; disc.InvalidateVisual(); };
        root.DragLeave += (o, e) => { disc.Hot = false; disc.InvalidateVisual(); };
        root.DragOver += (o, e) => { e.Effects = Dropped(e) != null ? DragDropEffects.Copy : DragDropEffects.None; e.Handled = true; };
        root.Drop += (o, e) => { disc.Hot = false; disc.InvalidateVisual(); var p = Dropped(e); if (p != null) Chosen(p); };
        win.Closing += (o, e) =>
        {
            if (proc != null && MessageBox.Show(win, "Close and pause setup? It continues from the same step next time.", "2nd Super Robot Wars OG", MessageBoxButton.OKCancel) != MessageBoxResult.OK) { e.Cancel = true; return; }
            Pause();
        };
        BuildSteps(); BuildKeys();
        tick = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) }; tick.Tick += delegate { Progress(); };
    }

    string Dropped(DragEventArgs e)
    {
        if (F<Grid>("Choose").Visibility != Visibility.Visible) return null;
        var f = e.Data.GetData(DataFormats.FileDrop) as string[]; return f != null && f.Length == 1 ? f[0] : null;
    }

    void BuildSteps()
    {
        for (int i = 0; i < StepInfo.Length; i++)
        {
            var g = new Grid { Height = 36 };
            g.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(32) }); g.ColumnDefinitions.Add(new ColumnDefinition());
            g.Children.Add(new TextBlock { Text = (i + 1).ToString(), VerticalAlignment = VerticalAlignment.Center });
            var t = new TextBlock { Text = StepInfo[i][1], VerticalAlignment = VerticalAlignment.Center }; Grid.SetColumn(t, 1); g.Children.Add(t);
            var s = new TextBlock { VerticalAlignment = VerticalAlignment.Center, HorizontalAlignment = HorizontalAlignment.Right, FontSize = 14 }; Grid.SetColumn(s, 1); g.Children.Add(s);
            var l = new System.Windows.Shapes.Rectangle { Height = 1, VerticalAlignment = VerticalAlignment.Bottom, Fill = (Brush)root.Resources["Line"] }; Grid.SetColumnSpan(l, 2); g.Children.Add(l);
            rows.Add(g); F<StackPanel>("Steps").Children.Add(g);
        }
    }

    void BuildKeys()
    {
        var g = F<Grid>("KeyGrid");
        var k = new[] { "Move", "\u2190 \u2191 \u2193 \u2192", "Confirm (Circle)", "X", "Back (Cross)", "Z", "Square", "A", "Triangle", "S",
                        "L1 / R1", "Q W", "L2 / R2", "1 2", "Start", "Enter", "Select", "Tab", "Fullscreen", "F11" };
        for (int c = 0; c < 4; c++) g.ColumnDefinitions.Add(new ColumnDefinition { Width = c % 2 == 0 ? new GridLength(184) : new GridLength(1, GridUnitType.Star) });
        for (int r = 0; r < 5; r++) g.RowDefinitions.Add(new RowDefinition { Height = new GridLength(44) });
        for (int i = 0; i < k.Length; i += 2)
        {
            int r = i / 2 % 5, c = i / 2 / 5 * 2;
            var t = new TextBlock { Text = k[i], VerticalAlignment = VerticalAlignment.Center }; Grid.SetRow(t, r); Grid.SetColumn(t, c); g.Children.Add(t);
            var p = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center }; Grid.SetRow(p, r); Grid.SetColumn(p, c + 1); g.Children.Add(p);
            foreach (var s in k[i + 1].Split(' '))
                p.Children.Add(new Border { Style = (Style)root.Resources["Key"], Margin = new Thickness(0, 0, 4, 0),
                    Child = new TextBlock { Text = s, FontSize = 14, VerticalAlignment = VerticalAlignment.Center, HorizontalAlignment = HorizontalAlignment.Center } });
        }
    }

    // ------------------------------------------------------------ pages

    void Show(string page)
    {
        foreach (var n in new[] { "Choose", "Setup", "PlayPage" }) F<Grid>(n).Visibility = n == page ? Visibility.Visible : Visibility.Collapsed;
        bool play = page == "PlayPage";
        F<Grid>("Head").Visibility = play ? Visibility.Collapsed : Visibility.Visible; F<Canvas>("DiscHost").Visibility = play ? Visibility.Collapsed : Visibility.Visible;
        if (page == "Choose") { disc.Value = 0; disc.Label = "Disc BLJS10133"; disc.InvalidateVisual(); if (!ownBase) SetBase(DefaultBase("")); else SetBase(baseDir); }
        if (play)
        {
            var art = Path.Combine(baseDir, "art.png");
            if (File.Exists(art))
            {
                var b = new BitmapImage(); b.BeginInit(); b.CacheOption = BitmapCacheOption.OnLoad; b.UriSource = new Uri(art); b.EndInit();
                F<Border>("Art").Background = new ImageBrush(b) { Stretch = Stretch.UniformToFill };
            }
            var s = new StringBuilder(8); GetPrivateProfileString("video", "fullscreen", "0", s, 8, Ini); F<CheckBox>("Full").IsChecked = s.ToString() == "1";
            bool installed = Directory.Exists(Path.Combine(baseDir, "play", "data", "dev_hdd0", "game", "BLJS10133"));
            F<TextBlock>("PlayNote").Text = installed ? "F11 switches while playing" : "The first start installs game data and needs 7.4 GB";
            F<Button>("Play").Focus();
        }
    }

    void Load()
    {
        try
        {
            if (File.Exists(StateFile)) { var l = File.ReadAllLines(StateFile); if (l.Length > 1) { baseDir = l[0]; game = l[1]; ownBase = true; } }
        }
        catch (IOException) { }
        var here = Path.GetDirectoryName(Me); // the copy inside the install folder
        if (Ready(here)) { baseDir = here; ownBase = true; }
        if (Ready(baseDir)) { Show("PlayPage"); return; }
        if (game != "" && baseDir != "" && Directory.Exists(Path.Combine(baseDir, "state")))
        {
            Show("Setup"); Paused(); return;
        }
        ownBase = false; Show("Choose");
    }

    static bool Ready(string d) { return d != "" && File.Exists(Path.Combine(d, "state", "finish")) && File.Exists(Path.Combine(d, "play", "Play.exe")); }
    string Ini { get { return Path.Combine(baseDir, "play", "game.ini"); } }

    void Remember() { Directory.CreateDirectory(Path.GetDirectoryName(StateFile)); File.WriteAllLines(StateFile, new[] { baseDir, game }); }

    static string DefaultBase(string game)
    {
        const long need = 20L << 30; DriveInfo best = null;
        foreach (var d in DriveInfo.GetDrives())
        {
            try
            {
                if (d.DriveType != DriveType.Fixed || !d.IsReady || d.DriveFormat != "NTFS") continue;
                bool sameAsGame = game != "" && game.StartsWith(d.Name, StringComparison.OrdinalIgnoreCase);
                if (sameAsGame && d.AvailableFreeSpace > need) return Path.Combine(d.Name, "Games", "OG2-PC");
                if (best == null || d.AvailableFreeSpace > best.AvailableFreeSpace) best = d;
            }
            catch (IOException) { }
        }
        return Path.Combine(best == null ? "C:\\" : best.Name, "Games", "OG2-PC");
    }

    void SetBase(string p)
    {
        baseDir = p; F<TextBlock>("BaseText").Text = "Installs to " + p;
        try { F<TextBlock>("SpaceText").Text = string.Format("Needs 20 GB, {0:0} GB free", new DriveInfo(Path.GetPathRoot(p)).AvailableFreeSpace / 1073741824.0); }
        catch (Exception) { F<TextBlock>("SpaceText").Text = "Needs 20 GB"; }
    }

    void ChooseError(string t) { var e = F<TextBlock>("ChooseError"); e.Text = t; e.Visibility = t == "" ? Visibility.Collapsed : Visibility.Visible; }

    void Chosen(string p)
    {
        // a quick look here, so a wrong folder is answered at once; setup.py checks everything again
        string found = File.Exists(p) && (p.EndsWith(".iso", StringComparison.OrdinalIgnoreCase) || p.EndsWith(".zip", StringComparison.OrdinalIgnoreCase)) ? p : null;
        if (found == null && Directory.Exists(p))
        {
            var up = Path.GetDirectoryName(p); var tries = new List<string> { p, up, up == null ? null : Path.GetDirectoryName(up) };
            try { tries.AddRange(Directory.GetDirectories(p)); } catch (Exception) { }
            foreach (var t in tries) if (t != null && File.Exists(Path.Combine(t, "PS3_GAME", "USRDIR", "EBOOT.BIN"))) { found = t; break; }
        }
        if (found == null) { ChooseError("No PS3 game was found there. Choose the folder that contains PS3_GAME, or an .iso or .zip file."); return; }
        if (!ownBase) SetBase(DefaultBase(found));
        if (baseDir.Length > 70 || baseDir.Any(c => c > 126)) { ChooseError("The install folder needs a short path with plain letters only, like D:\\Games\\OG2-PC. Use Change to pick another."); return; }
        ChooseError(""); game = found;
        try { Directory.CreateDirectory(baseDir); File.WriteAllText(Path.Combine(baseDir, "write.test"), ""); File.Delete(Path.Combine(baseDir, "write.test")); }
        catch (Exception) { ChooseError("Windows does not allow writing to " + baseDir + ". Use Change to pick another folder."); return; }
        Remember(); Show("Setup"); Start();
    }

    // ------------------------------------------------------------ setup

    void Buttons(bool running, bool failed)
    {
        F<Button>("Pause").Visibility = running ? Visibility.Visible : Visibility.Collapsed;
        F<Button>("Resume").Visibility = running ? Visibility.Collapsed : Visibility.Visible; F<Button>("Resume").Content = "Continue";
        F<Button>("Restart").Visibility = running ? Visibility.Collapsed : Visibility.Visible;
        SetThreadExecutionState(running ? 0x80000001u : 0x80000000u); // the PC does not go to sleep during setup
    }

    void Paused()
    {
        step = Array.FindIndex(StepInfo, s => !File.Exists(Path.Combine(baseDir, "state", s[0]))); if (step < 0) step = StepInfo.Length - 1;
        stepPct = 0; Progress(); F<TextBlock>("SetupTitle").Text = "Setup is paused"; F<TextBlock>("SetupText").Text = "It continues with step " + (step + 1) + ", " + Lower(StepInfo[step][1]) + ".";
        Buttons(false, false);
    }

    static string Lower(string s) { return s.StartsWith("PS3") || s.StartsWith("PC") ? s : char.ToLower(s[0]) + s.Substring(1); }

    void Failed(string t)
    {
        bool pup = t.StartsWith("NEEDPUP "); if (pup) t = t.Substring(8);
        tick.Stop(); F<TextBlock>("SetupTitle").Text = "Setup has stopped"; F<TextBlock>("SetupText").Text = t; Buttons(false, true);
        if (pup) F<Button>("Resume").Content = "Choose PS3UPDAT.PUP";
        disc.Stopped = true; disc.InvalidateVisual();
    }

    void Pause()
    {
        pausing = true; var had = proc != null;
        if (job != IntPtr.Zero) { CloseHandle(job); job = IntPtr.Zero; } // ends setup.py and everything it started
        proc = null; tick.Stop(); if (had) Paused();
    }

    void Start()
    {
        pausing = false; finished = false; fail = null; step = 0; stepPct = 0; stepStart = DateTime.UtcNow; Buttons(true, false); Progress(); tick.Start();
        string b = baseDir, g = game;
        ThreadPool.QueueUserWorkItem(delegate
        {
            try
            {
                var py = Path.Combine(b, "tools", "python", "tools", "python.exe");
                if (!File.Exists(py))
                {
                    Directory.CreateDirectory(Path.Combine(b, "tools")); var z = Path.Combine(b, "tools", "python.zip");
                    using (var w = new WebClient()) w.DownloadFile(PyUrl, z);
                    using (var s = File.OpenRead(z)) using (var h = SHA256.Create())
                        if (BitConverter.ToString(h.ComputeHash(s)).Replace("-", "").ToLower() != PySha) throw new Exception("The Python download was damaged. Continue to try again.");
                    var tmp = Path.Combine(b, "tools", "python-new"); if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
                    ZipFile.ExtractToDirectory(z, tmp); File.Delete(z); Directory.Move(tmp, Path.Combine(b, "tools", "python"));
                }
                if (!pausing) Unpack(b);
                if (!pausing) win.Dispatcher.Invoke(new Action(() => Run(py, b, g)));
            }
            catch (WebException) { win.Dispatcher.Invoke(new Action(() => Failed("The download did not start. Check the internet connection, then continue."))); }
            catch (Exception e) { win.Dispatcher.Invoke(new Action(() => Failed(e.Message))); }
        });
    }

    static void Unpack(string b)
    {
        using (var z = new ZipArchive(Res("source.zip")))
            foreach (var e in z.Entries)
            {
                if (!e.FullName.StartsWith("port/") || e.FullName.EndsWith("/")) continue;
                var p = Path.Combine(b, e.FullName.Replace('/', '\\')); Directory.CreateDirectory(Path.GetDirectoryName(p));
                if (File.Exists(p) && new FileInfo(p).Length == e.Length && File.GetLastWriteTimeUtc(p) == e.LastWriteTime.UtcDateTime) continue; // unchanged: no rebuild
                e.ExtractToFile(p, true); File.SetLastWriteTimeUtc(p, e.LastWriteTime.UtcDateTime);
            }
    }

    void Run(string py, string b, string g)
    {
        var si = new ProcessStartInfo(py, string.Format("-u \"{0}\" --game \"{1}\" --base \"{2}\"", Path.Combine(b, "port", "setup", "setup.py"), g.TrimEnd('\\'), b))
            { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8, WorkingDirectory = b };
        si.EnvironmentVariables["PYTHONUTF8"] = "1"; si.EnvironmentVariables.Remove("PYTHONPATH"); si.EnvironmentVariables.Remove("PYTHONHOME");
        if (log != null) log.Dispose();
        log = new StreamWriter(new FileStream(Path.Combine(b, "setup.log"), FileMode.Append, FileAccess.Write, FileShare.ReadWrite)) { AutoFlush = true };
        log.WriteLine("== " + DateTime.Now); var mine = log;
        var p = new Process { StartInfo = si, EnableRaisingEvents = true };
        DataReceivedEventHandler h = (o, e) =>
        {
            if (e.Data == null) return;
            if (!e.Data.StartsWith("##pct")) lock (mine) { try { mine.WriteLine(e.Data); } catch (ObjectDisposedException) { } }
            if (e.Data.StartsWith("##")) win.Dispatcher.BeginInvoke(new Action(() => { if (proc == p) Line(e.Data.Substring(2)); }));
        };
        p.OutputDataReceived += h; p.ErrorDataReceived += h;
        p.Exited += delegate { p.WaitForExit(); win.Dispatcher.BeginInvoke(new Action(() => { if (proc == p) Ended(p.ExitCode); })); };
        job = CreateJobObject(IntPtr.Zero, null); var info = new JobInfo(); info.Flags = 0x2000; // ends with the launcher
        SetInformationJobObject(job, 9, ref info, Marshal.SizeOf(typeof(JobInfo)));
        proc = p; p.Start(); AssignProcessToJobObject(job, p.Handle);
        try { p.PriorityClass = ProcessPriorityClass.BelowNormal; } catch (InvalidOperationException) { }
        p.BeginOutputReadLine(); p.BeginErrorReadLine();
    }

    void Line(string s)
    {
        if (s.StartsWith("step ")) { step = Array.FindIndex(StepInfo, x => x[0] == s.Substring(5)); stepPct = 0; stepStart = DateTime.UtcNow; }
        else if (s.StartsWith("pct ")) stepPct = double.Parse(s.Substring(4), CultureInfo.InvariantCulture);
        else if (s.StartsWith("fail ")) fail = s.Substring(5);
        else if (s == "done") finished = true;
        Progress();
    }

    void Ended(int code)
    {
        proc = null; tick.Stop(); if (job != IntPtr.Zero) { CloseHandle(job); job = IntPtr.Zero; }
        if (code != 0 || !finished) { Failed(fail ?? "Setup ended without a reason. The log may say more."); return; }
        Buttons(true, false); SetThreadExecutionState(0x80000000u);
        var b = baseDir; ThreadPool.QueueUserWorkItem(delegate { try { Directory.Delete(Path.Combine(b, "tools"), true); } catch (Exception) { } });
        try { var own = Path.Combine(baseDir, "OG2 Launcher.exe"); if (!string.Equals(own, Me, StringComparison.OrdinalIgnoreCase)) File.Copy(Me, own, true); } catch (IOException) { }
        Remember(); Show("PlayPage");
    }

    void Progress()
    {
        if (step < 0) return;
        double all = StepInfo.Sum(s => D(s[3])), at = StepInfo.Take(step).Sum(s => D(s[3])) + D(StepInfo[step][3]) * stepPct, v = at / all;
        F<TextBlock>("SetupTitle").Text = StepInfo[step][1]; var text = StepInfo[step][2];
        double e = (DateTime.UtcNow - stepStart).TotalMinutes;
        if (StepInfo[step][0] == "build" && stepPct > .04 && e > 1)
        {
            double left = e / stepPct * (1 - stepPct); text += left < 1.5 ? " About a minute left." : string.Format(" About {0:0} minutes left.", left < 10 ? Math.Ceiling(left) : Math.Ceiling(left / 5) * 5);
        }
        F<TextBlock>("SetupText").Text = text; disc.Stopped = false; disc.Label = string.Format("{0:0}%", Math.Floor(v * 100));
        disc.BeginAnimation(Disc.ValueProperty, new DoubleAnimation(Math.Max(v, .004), TimeSpan.FromMilliseconds(400)) { EasingFunction = new CubicEase { EasingMode = EasingMode.EaseOut } });
        for (int i = 0; i < rows.Count; i++)
        {
            var n = (TextBlock)rows[i].Children[0]; var t = (TextBlock)rows[i].Children[1]; var s = (TextBlock)rows[i].Children[2];
            n.Foreground = (Brush)root.Resources[i == step ? "Red" : i < step ? "Ink" : "Muted"]; t.Foreground = (Brush)root.Resources[i <= step ? "Ink" : "Muted"];
            t.FontWeight = i == step ? FontWeights.SemiBold : FontWeights.Normal;
            s.Text = i < step ? "Done" : i == step ? string.Format("{0:0}%", Math.Floor(stepPct * 100)) : ""; s.Foreground = (Brush)root.Resources[i < step ? "Second" : "Ink"];
        }
    }

    static double D(string s) { return double.Parse(s, CultureInfo.InvariantCulture); }

    // ------------------------------------------------------------ play

    void Play()
    {
        try { Process.Start(new ProcessStartInfo(Path.Combine(baseDir, "play", "Play.exe")) { WorkingDirectory = Path.Combine(baseDir, "play"), UseShellExecute = false }); win.Close(); }
        catch (Exception e) { F<TextBlock>("PlayNote").Text = "The game did not start: " + e.Message; }
    }

    void MakeShortcut()
    {
        try
        {
            var t = Type.GetTypeFromProgID("WScript.Shell"); object sh = Activator.CreateInstance(t);
            var file = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "2nd Super Robot Wars OG.lnk");
            object s = t.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, sh, new object[] { file });
            s.GetType().InvokeMember("TargetPath", BindingFlags.SetProperty, null, s, new object[] { Path.Combine(baseDir, "OG2 Launcher.exe") });
            s.GetType().InvokeMember("WorkingDirectory", BindingFlags.SetProperty, null, s, new object[] { baseDir });
            s.GetType().InvokeMember("Save", BindingFlags.InvokeMethod, null, s, null); F<Button>("Shortcut").Content = "Shortcut added";
        }
        catch (Exception) { F<Button>("Shortcut").Content = "Shortcut failed"; }
    }

    static void Open(string p) { try { Process.Start(new ProcessStartInfo(p) { UseShellExecute = true }); } catch (Exception) { } }

    // ------------------------------------------------------------ pictures of the pages without a window, for checks and the README

    void Picture(string page, string file, string dir)
    {
        Build(); baseDir = dir != "" ? dir : "D:\\Games\\OG2-PC"; ownBase = true;
        if (page == "choose" || page == "wrong") { Show("Choose"); if (page == "wrong") ChooseError("No PS3 game was found there. Choose the folder that contains PS3_GAME, or an .iso or .zip file."); F<TextBlock>("SpaceText").Text = "Needs 20 GB, 212 GB free"; }
        else if (page == "play" || page == "keys") { Show("PlayPage"); if (page == "keys") F<Grid>("Controls").Visibility = Visibility.Visible; }
        else
        {
            Show("Setup"); step = page == "start" ? 0 : page == "translate" ? 3 : 5; stepPct = page == "start" ? 0 : .46; stepStart = DateTime.UtcNow.AddMinutes(-3.3); Buttons(true, false); Progress();
            if (page == "failed") Failed("A download failed (rpcs3.7z). Check the internet connection, then continue.");
            var v = disc.Value; disc.BeginAnimation(Disc.ValueProperty, null);
            disc.Value = Math.Max(.004, (StepInfo.Take(step).Sum(s => D(s[3])) + D(StepInfo[step][3]) * stepPct) / StepInfo.Sum(s => D(s[3])));
        }
        win.Content = null; root.Measure(new Size(980, 620)); root.Arrange(new Rect(0, 0, 980, 620)); root.UpdateLayout();
        root.Dispatcher.Invoke(DispatcherPriority.Loaded, new Action(() => { }));
        var bmp = new RenderTargetBitmap(1960, 1240, 192, 192, PixelFormats.Pbgra32); bmp.Render(root);
        var enc = new PngBitmapEncoder(); enc.Frames.Add(BitmapFrame.Create(bmp)); using (var s = File.Create(file)) enc.Save(s);
        SetThreadExecutionState(0x80000000u);
    }

    // ------------------------------------------------------------ Windows

    string Dialog(bool folder, string filter)
    {
        if (!folder) { var o = new Microsoft.Win32.OpenFileDialog { Filter = filter }; return o.ShowDialog(win) == true ? o.FileName : null; }
        var d = (IFileOpenDialog)new FileOpenDialogRCW(); uint f; d.GetOptions(out f); d.SetOptions(f | 0x20 | 0x40);
        if (d.Show(new WindowInteropHelper(win).Handle) != 0) return null;
        IShellItem i; d.GetResult(out i); string p; i.GetDisplayName(0x80058000, out p); return p;
    }

    [ComImport, Guid("DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7")] class FileOpenDialogRCW { }
    [ComImport, Guid("42f85136-db7e-439c-85f1-e4075d135fc8"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IFileOpenDialog
    {
        [PreserveSig] int Show(IntPtr owner); void SetFileTypes(); void SetFileTypeIndex(); void GetFileTypeIndex(); void Advise(); void Unadvise();
        void SetOptions(uint f); void GetOptions(out uint f); void SetDefaultFolder(); void SetFolder(); void GetFolder(); void GetCurrentSelection();
        void SetFileName(); void GetFileName(); void SetTitle(); void SetOkButtonLabel(); void SetFileNameLabel(); void GetResult(out IShellItem i);
    }
    [ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IShellItem { void BindToHandler(); void GetParent(); void GetDisplayName(uint t, [MarshalAs(UnmanagedType.LPWStr)] out string n); }

    [StructLayout(LayoutKind.Sequential)]
    struct JobInfo { public long A, B; public uint Flags; public UIntPtr C, D; public uint E; public UIntPtr F; public uint G, H; public ulong I, J, K, L, M, N; public UIntPtr O, P, Q, R; }
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr CreateJobObject(IntPtr a, string n);
    [DllImport("kernel32")] static extern bool SetInformationJobObject(IntPtr j, int c, ref JobInfo i, int n);
    [DllImport("kernel32")] static extern bool AssignProcessToJobObject(IntPtr j, IntPtr p);
    [DllImport("kernel32")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32")] static extern uint SetThreadExecutionState(uint f);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern bool WritePrivateProfileString(string s, string k, string v, string f);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern int GetPrivateProfileString(string s, string k, string d, StringBuilder v, int n, string f);
}
