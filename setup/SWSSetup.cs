// SWS-Setup.exe - one-window setup for the Shaun White Snowboarding PC recompilation.
//
// The project source travels inside this exe (resource "source.zip"), so nothing is fetched from this project's
// GitHub repository. It is unpacked into <install folder>\src and the project's own installer
// (launcher\Install-SWS.ps1) does the rest: build tools, the ReXGlue SDK, reading the disc, generating and compiling.
// Its "progress <0-1> <text>" lines drive the progress bar.
//
// Run with --play to start an installed game without showing the window (the desktop shortcut does this).
// Targets .NET Framework 4.x, which every Windows 10 and 11 PC has. Build: setup/build.sh (Mono) or csc on Windows.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;

[assembly: AssemblyTitle("Shaun White Snowboarding PC Setup")]
[assembly: AssemblyProduct("SW Snowboarding Recomp - Shaun White Snowboarding recompilation")]
[assembly: AssemblyVersion("1.0.0.0")]

static class Program
{
    [DllImport("user32.dll")] static extern bool SetProcessDPIAware();

    [STAThread]
    static int Main(string[] args)
    {
        try { SetProcessDPIAware(); } catch { }
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        var form = new SetupForm();
        if (args.Any(a => a.Equals("--play", StringComparison.OrdinalIgnoreCase)))
        {
            string err = form.PlayDirect();
            if (err == null) return 0;
            MessageBox.Show(err, SetupForm.AppTitle, MessageBoxButtons.OK, MessageBoxIcon.Warning);
        }
        Application.Run(form);
        return 0;
    }
}

class SetupForm : Form
{
    public const string AppTitle = "Shaun White Snowboarding - PC Setup";
    const string VsLicenseUrl = "https://visualstudio.microsoft.com/license-terms/";
    const string ExeName = "SWS-Setup.exe";

    readonly TextBox isoBox = new TextBox();
    readonly TextBox dirBox = new TextBox();
    readonly CheckBox toolsCheck = new CheckBox();
    readonly CheckBox shortcutCheck = new CheckBox();
    readonly CheckBox mnkCheck = new CheckBox();
    readonly CheckBox unlockCheck = new CheckBox();
    string aaSetting = "fxaa";   // edge smoothing; set from the in-game recomp menu (VIDEO tab), kept here
    string upscaleSetting = "bilinear";   // final picture filter: bilinear / cas / fsr (in-game menu, VIDEO)
    string tearingSetting = "0";          // 1: allow tearing, for variable refresh rate screens (in-game menu, VIDEO)
    string anisoSetting = "5";            // texture filtering 0..5 (in-game menu, VIDEO)
    readonly Label toolsState = new Label();
    LinkLabel licLink;
    // null until the check has run; then empty when Visual Studio Build Tools and clang 20+ are both found.
    volatile string[] missingTools;
    readonly FlatButton savesBtn = new FlatButton();
    readonly FlatButton logsBtn = new FlatButton();
    readonly ComboBox pictureBox = new ComboBox();
    readonly SnowProgress bar = new SnowProgress();
    readonly Label status = new Label();
    readonly CheckBox detailsCheck = new CheckBox();
    readonly TextBox log = new TextBox();
    readonly FlatButton installBtn = new FlatButton();
    readonly FlatButton playBtn = new FlatButton();
    readonly FlatButton folderBtn = new FlatButton();

    Process proc;
    bool cancelled;
    string lastError;
    readonly string settingsFile = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "SWSBR", "setup.ini");


    public SetupForm()
    {
        Text = AppTitle;
        Font = new Font("Segoe UI", 9.5f);
        AutoScaleMode = AutoScaleMode.None;   // sizes below are scaled by S() from the screen's DPI
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = Theme.Paper;
        ForeColor = Theme.Ink;
        MinimumSize = new Size(S(720), S(680));
        Size = new Size(S(780), S(720));
        DoubleBuffered = true;
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

        // Dock order: the last control added docks first, so the body (Fill) goes in first.
        var body = new BufferedTable { Dock = DockStyle.Fill, Padding = new Padding(S(36), S(10), S(36), S(8)), ColumnCount = 3, BackColor = Theme.Paper };
        body.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        body.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        body.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        Controls.Add(body);
        var footer = new Panel { Dock = DockStyle.Bottom, Height = S(88), BackColor = Theme.Paper, Padding = new Padding(S(30), S(14), S(30), S(16)) };
        Controls.Add(footer);
        Controls.Add(new Banner { Dock = DockStyle.Top, Height = S(150) });

        int row = 0;
        Caption(body, row++, "DISC IMAGE");
        PathRow(body, row++, isoBox, BrowseIso);
        Caption(body, row++, "INSTALL FOLDER");
        PathRow(body, row++, dirBox, BrowseDir);

        Caption(body, row++, "PICTURE");
        pictureBox.DropDownStyle = ComboBoxStyle.DropDownList;
        pictureBox.FlatStyle = FlatStyle.Flat;
        pictureBox.BackColor = Color.White; pictureBox.ForeColor = Theme.Ink; pictureBox.Font = new Font("Segoe UI", 10f);
        // Suggested cards. Seen: 1440p on an RTX 4070 (about 60 fps) and 4K on an RTX 5070 (50 to 80 fps); the rest are estimates.
        pictureBox.Items.AddRange(new object[] {
            "Sharp - 1440p  (RTX 2060 / RX 6600 or better)", "Fast - 720p  (GTX 1060 / RX 580 or better)",
            "Ultra - 4K  (RTX 4070 / RX 7800 XT or better)", "Extreme - 5K  (RTX 5070 Ti / RX 9070 XT or better)" });
        pictureBox.SelectedIndex = 0;
        pictureBox.Width = S(380); pictureBox.DropDownWidth = S(480); pictureBox.Margin = new Padding(S(0), S(2), S(20), S(2));
        Style(mnkCheck, "Keyboard + mouse as the controller");
        mnkCheck.Margin = new Padding(S(0), S(4), S(0), S(0));
        var pictureRow = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Dock = DockStyle.Fill, Margin = new Padding(S(0)), BackColor = Theme.Paper };
        pictureRow.Controls.Add(pictureBox); pictureRow.Controls.Add(mnkCheck);
        body.Controls.Add(pictureRow, 0, row); body.SetColumnSpan(pictureRow, 3);
        row++;
        Style(unlockCheck, "Base game +  (all boards and gear in the shops, money, focus powers and the Target mountain)");
        unlockCheck.Margin = new Padding(0, S(8), 0, 0);
        body.Controls.Add(unlockCheck, 0, row); body.SetColumnSpan(unlockCheck, 3);
        row++;

        Style(toolsCheck, "Install the build tools this PC is missing (one administrator prompt)");
        toolsCheck.Margin = new Padding(S(0), S(16), S(0), S(0));
        body.Controls.Add(toolsCheck, 0, row); body.SetColumnSpan(toolsCheck, 3); row++;
        toolsState.AutoSize = true; toolsState.BackColor = Theme.Paper; toolsState.ForeColor = Theme.Smoke;
        toolsState.Margin = new Padding(S(20), S(2), 0, 0); toolsState.Text = "Checking which build tools this PC has...";
        body.Controls.Add(toolsState, 0, row); body.SetColumnSpan(toolsState, 3); row++;
        var lic = licLink = new LinkLabel { Text = "Ticking this accepts the Visual Studio licence terms.", AutoSize = true, Margin = new Padding(S(20), S(0), S(0), S(2)),
            ForeColor = Theme.Smoke, LinkColor = Theme.PadX, ActiveLinkColor = Theme.Ink, VisitedLinkColor = Theme.PadX, BackColor = Theme.Paper };
        lic.LinkArea = new LinkArea(lic.Text.IndexOf("Visual"), "Visual Studio licence terms".Length);
        lic.LinkClicked += (s, e) => OpenUrl(VsLicenseUrl);
        body.Controls.Add(lic, 0, row); body.SetColumnSpan(lic, 3); row++;
        Style(shortcutCheck, "Create a desktop shortcut");
        shortcutCheck.Checked = true;
        body.Controls.Add(shortcutCheck, 0, row); body.SetColumnSpan(shortcutCheck, 3); row++;

        bar.Dock = DockStyle.Fill; bar.Height = S(62); bar.Margin = new Padding(S(0), S(0), S(0), S(6));
        body.Controls.Add(bar, 0, row); body.SetColumnSpan(bar, 3); row++;
        status.AutoSize = true; status.ForeColor = Theme.Ink; status.BackColor = Theme.Paper; status.Font = new Font(Theme.Display, 15f);
        status.Text = "Pick your disc image, then press Install.";
        status.MaximumSize = new Size(S(680), S(0));
        body.Controls.Add(status, 0, row); body.SetColumnSpan(status, 3); row++;

        Style(detailsCheck, "Show details");
        detailsCheck.ForeColor = Theme.Smoke;
        detailsCheck.CheckedChanged += (s, e) => { log.Visible = detailsCheck.Checked; if (log.Visible && Height < S(820)) Height = S(820); };
        body.Controls.Add(detailsCheck, 0, row); body.SetColumnSpan(detailsCheck, 3); row++;

        log.Multiline = true; log.ReadOnly = true; log.ScrollBars = ScrollBars.Both; log.WordWrap = false;
        log.Font = new Font("Consolas", 8.5f); log.Dock = DockStyle.Fill; log.Visible = false; log.MinimumSize = new Size(S(0), S(120));
        log.BackColor = Color.FromArgb(28, 28, 28); log.ForeColor = Color.FromArgb(220, 220, 220); log.BorderStyle = BorderStyle.None;
        body.RowStyles.Clear();
        for (int i = 0; i < row; i++) body.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        body.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        body.Controls.Add(log, 0, row); body.SetColumnSpan(log, 3);

        // Footer: small ghost buttons on the left, the main actions on the right.
        var left = new FlowLayoutPanel { Dock = DockStyle.Left, AutoSize = true, WrapContents = false, BackColor = Theme.Paper };
        var right = new FlowLayoutPanel { Dock = DockStyle.Right, AutoSize = true, WrapContents = false, FlowDirection = FlowDirection.RightToLeft, BackColor = Theme.Paper };
        foreach (var b in new[] { savesBtn, logsBtn, folderBtn }) { b.Kind = FlatButton.Style.Ghost; b.Size = new Size(S(92), S(44)); b.Margin = new Padding(S(0), S(4), S(4), S(0)); left.Controls.Add(b); }
        savesBtn.Text = "SAVES"; savesBtn.Click += (s, e) => { using (var d = new SavesDialog(InstallDir)) d.ShowDialog(this); };
        logsBtn.Text = "LOGS"; logsBtn.Click += (s, e) => OpenSub(Path.Combine("src", "logs"));
        folderBtn.Text = "FOLDER"; folderBtn.Click += (s, e) => { if (Directory.Exists(dirBox.Text)) Process.Start("explorer.exe", Quote(dirBox.Text)); };
        playBtn.Kind = FlatButton.Style.Accent; playBtn.Badge = "A"; playBtn.Size = new Size(S(180), S(52)); playBtn.Margin = new Padding(S(14), S(0), S(0), S(0));
        playBtn.Text = "PLAY"; playBtn.Click += (s, e) => Play();
        installBtn.Kind = FlatButton.Style.Primary; installBtn.Badge = "X"; installBtn.Size = new Size(S(200), S(52));
        installBtn.Text = "INSTALL"; installBtn.Click += (s, e) => { if (proc != null) Cancel(); else Install(); };
        right.Controls.Add(playBtn); right.Controls.Add(installBtn);
        footer.Controls.Add(left); footer.Controls.Add(right);

        LoadSettings();
        // The in-game recomp menu writes picture, edge smoothing, keyboard and Base game + to the same file: pick its
        // changes up when this window comes back, so closing it doesn't write old values over them.
        Activated += (s, e) => { if (proc == null) ReloadPlaySettings(); };
        Shown += (s, e) => new Thread(() => { var m = DetectMissingTools(); BeginInvoke((Action)(() => ShowTools(m))); }) { IsBackground = true }.Start();
        Shown += (s, e) => { isoBox.SelectionStart = isoBox.TextLength; isoBox.SelectionLength = 0; (IsBuilt(InstallDir) ? playBtn : installBtn).Focus(); };
        dirBox.TextChanged += (s, e) => RefreshState();
        RefreshState();
        FormClosing += OnClosing;
    }

    // Screen scaling (1.0 at 100%, 1.5 at 150%): fonts in points grow by themselves, pixel sizes go through S().
    static readonly float K = ScreenScale();
    static float ScreenScale() { try { using (var g = Graphics.FromHwnd(IntPtr.Zero)) return Math.Max(1f, g.DpiX / 96f); } catch { return 1f; } }
    static int S(int px) { return (int)Math.Round(px * K); }

    static void Caption(TableLayoutPanel t, int row, string text)
    {
        var l = new Label { Text = text, AutoSize = true, ForeColor = Theme.Ink, BackColor = Theme.Paper, Font = new Font(Theme.Display, 13f), Margin = new Padding(S(0), S(8), S(0), S(2)) };
        t.Controls.Add(l, 0, row); t.SetColumnSpan(l, 3);
    }

    static void PathRow(TableLayoutPanel t, int row, TextBox box, Action onBrowse)
    {
        box.Dock = DockStyle.Fill; box.Margin = new Padding(S(0), S(0), S(8), S(0));
        box.BackColor = Color.White; box.ForeColor = Theme.Ink; box.BorderStyle = BorderStyle.FixedSingle;
        box.Font = new Font("Segoe UI", 10.5f);
        t.Controls.Add(box, 0, row); t.SetColumnSpan(box, 2);
        var b = new FlatButton { Text = "BROWSE", Kind = FlatButton.Style.Ghost, Size = new Size(S(104), S(32)), Margin = new Padding(S(0)) };
        b.Click += (s, e) => onBrowse();
        t.Controls.Add(b, 2, row);
    }

    static void Style(CheckBox c, string text)
    {
        c.Text = text; c.AutoSize = true; c.ForeColor = Theme.Ink; c.FlatStyle = FlatStyle.Flat;
        c.FlatAppearance.BorderColor = Theme.Ink; c.FlatAppearance.CheckedBackColor = Color.White;
        c.BackColor = Theme.Paper;
    }

    // ---------- settings and defaults ----------
    string ExeDir { get { return Path.GetDirectoryName(Application.ExecutablePath); } }

    void LoadSettings()
    {
        var kv = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        try { foreach (var l in File.ReadAllLines(settingsFile)) { int i = l.IndexOf('='); if (i > 0) kv[l.Substring(0, i)] = l.Substring(i + 1); } } catch { }
        string v;
        // Started from an install folder (the copy setup leaves there): that folder.
        if (File.Exists(Path.Combine(ExeDir, "src", "sws_bundled.txt")) || File.Exists(Path.Combine(ExeDir, "sws_ready.txt"))) dirBox.Text = ExeDir;
        else if (kv.TryGetValue("dir", out v) && v.Length > 0) dirBox.Text = v;
        else dirBox.Text = ShortEnough(Path.Combine(ExeDir, "SWS Recomp")) ? Path.Combine(ExeDir, "SWS Recomp") : ShortDir(ExeDir);
        if (kv.TryGetValue("iso", out v) && File.Exists(v)) isoBox.Text = v;
        else isoBox.Text = FindIso() ?? "";
        if (kv.TryGetValue("picture", out v) && v == "fast") pictureBox.SelectedIndex = 1;
        if (kv.TryGetValue("picture", out v) && v == "ultra") pictureBox.SelectedIndex = 2;
        if (kv.TryGetValue("picture", out v) && v == "extreme") pictureBox.SelectedIndex = 3;
        if (kv.TryGetValue("tools", out v) && v == "1") toolsCheck.Checked = true;
        if (kv.TryGetValue("mnk", out v) && v == "1") mnkCheck.Checked = true;
        if (kv.TryGetValue("unlock", out v) && v == "1") unlockCheck.Checked = true;
        if (kv.TryGetValue("aa", out v) && (v == "fxaa" || v == "fxaa_extreme" || v == "none")) aaSetting = v;
        if (kv.TryGetValue("upscale", out v) && (v == "bilinear" || v == "cas" || v == "fsr")) upscaleSetting = v;
        if (kv.TryGetValue("aniso", out v) && v.Length == 1 && v[0] >= '0' && v[0] <= '5') anisoSetting = v;
        if (kv.TryGetValue("tearing", out v) && (v == "0" || v == "1")) tearingSetting = v;
    }

    void ReloadPlaySettings()
    {
        var kv = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        try { foreach (var l in File.ReadAllLines(settingsFile)) { int i = l.IndexOf('='); if (i > 0) kv[l.Substring(0, i)] = l.Substring(i + 1); } } catch { return; }
        string v;
        if (kv.TryGetValue("picture", out v)) pictureBox.SelectedIndex = v == "fast" ? 1 : v == "ultra" ? 2 : v == "extreme" ? 3 : 0;
        if (kv.TryGetValue("mnk", out v)) mnkCheck.Checked = v == "1";
        if (kv.TryGetValue("unlock", out v)) unlockCheck.Checked = v == "1";
        if (kv.TryGetValue("aa", out v) && (v == "fxaa" || v == "fxaa_extreme" || v == "none")) aaSetting = v;
        if (kv.TryGetValue("upscale", out v) && (v == "bilinear" || v == "cas" || v == "fsr")) upscaleSetting = v;
        if (kv.TryGetValue("aniso", out v) && v.Length == 1 && v[0] >= '0' && v[0] <= '5') anisoSetting = v;
        if (kv.TryGetValue("tearing", out v) && (v == "0" || v == "1")) tearingSetting = v;
    }

    void SaveSettings()
    {
        try {
            Directory.CreateDirectory(Path.GetDirectoryName(settingsFile));
            File.WriteAllLines(settingsFile, new[] { "dir=" + dirBox.Text.Trim(), "iso=" + isoBox.Text.Trim(),
                "picture=" + Preset, "tools=" + (toolsCheck.Checked ? "1" : "0"), "mnk=" + (mnkCheck.Checked ? "1" : "0"), "unlock=" + (unlockCheck.Checked ? "1" : "0"), "aa=" + aaSetting, "upscale=" + upscaleSetting, "aniso=" + anisoSetting, "tearing=" + tearingSetting });
        } catch { }
    }

    // An .iso beside this exe or one folder up (the exe may sit in a subfolder of the game folder).
    string FindIso()
    {
        foreach (var d in new[] { ExeDir, Path.GetDirectoryName(ExeDir) })
        {
            if (string.IsNullOrEmpty(d)) continue;
            try {
                var isos = Directory.GetFiles(d, "*.iso");
                var pick = isos.FirstOrDefault(f => Path.GetFileName(f).IndexOf("shaun", StringComparison.OrdinalIgnoreCase) >= 0) ?? (isos.Length == 1 ? isos[0] : null);
                if (pick != null) return pick;
            } catch { }
        }
        return null;
    }

    // The SDK build nests about 165 characters of its own folders under the install folder, and CMake and the
    // compilers stop near 250 (see install.log's CMAKE_OBJECT_PATH_MAX warning), so keep the install folder short.
    const int MaxInstallPath = 50;
    static bool ShortEnough(string dir) { return dir.Length <= MaxInstallPath; }
    static string ShortDir(string near)
    {
        string root = "C:\\";
        try { root = Path.GetPathRoot(Path.GetFullPath(near)); } catch { }
        return Path.Combine(root, "SWS Recomp");
    }

    string Preset { get { return pictureBox.SelectedIndex == 1 ? "fast" : pictureBox.SelectedIndex == 2 ? "ultra" : pictureBox.SelectedIndex == 3 ? "extreme" : "sharp"; } }
    string InstallDir { get { return dirBox.Text.Trim().TrimEnd('\\', '/'); } }
    bool IsBuilt(string dir) { return File.Exists(Path.Combine(dir, "sws_ready.txt")) && File.Exists(Path.Combine(dir, "Play.cmd")); }

    static bool PlayedBefore(string dir) { return dir.Length > 0 && Directory.Exists(Path.Combine(dir, "userdata")); }

    void RefreshState()
    {
        bool built = InstallDir.Length > 0 && IsBuilt(InstallDir);
        playBtn.Enabled = built && proc == null;
        unlockCheck.Visible = built || PlayedBefore(InstallDir);   // before the first install the window after it asks
        savesBtn.Enabled = InstallDir.Length > 0 && Directory.Exists(InstallDir);
        logsBtn.Enabled = InstallDir.Length > 0 && Directory.Exists(Path.Combine(InstallDir, "src", "logs"));
        if (proc == null) installBtn.Text = built ? "REBUILD" : "INSTALL";
        if (built && proc == null && bar.Value == 0) { status.Text = "Installed. Press Play."; AcceptButton = playBtn; }
    }

    void BrowseIso()
    {
        using (var d = new OpenFileDialog { Filter = "Xbox 360 disc image (*.iso)|*.iso|All files|*.*", Title = "Your Shaun White Snowboarding disc image" })
        {
            if (File.Exists(isoBox.Text)) d.InitialDirectory = Path.GetDirectoryName(isoBox.Text);
            if (d.ShowDialog(this) == DialogResult.OK) isoBox.Text = d.FileName;
        }
    }

    void BrowseDir()
    {
        using (var d = new FolderBrowserDialog { Description = "Folder to install the game into (about 15 GB)", ShowNewFolderButton = true })
        {
            if (Directory.Exists(dirBox.Text)) d.SelectedPath = dirBox.Text;
            if (d.ShowDialog(this) == DialogResult.OK) dirBox.Text = d.SelectedPath;
        }
    }

    // ---------- install ----------
    void Install()
    {
        string dir = InstallDir, iso = isoBox.Text.Trim().Trim('"');
        bool built = IsBuilt(dir);
        if (dir.Length == 0) { Warn("Pick an install folder."); return; }
        if (dir.IndexOf('"') >= 0 || dir.IndexOf('\'') >= 0) { Warn("The install folder's name must not contain quote marks."); return; }
        if (!built && !File.Exists(iso)) { Warn("Pick your disc image (.iso) first."); return; }
        if (!built && !ShortEnough(dir))
        {
            string shortDir = ShortDir(dir);
            var r = MessageBox.Show(this,
                "The install folder's path is long (" + dir.Length + " characters). The build nests its own folders deep inside it, " +
                "and some build tools stop at about 250 characters in total, so a long path can make the build fail.\n\n" +
                "Install to " + shortDir + " instead?",
                AppTitle, MessageBoxButtons.YesNoCancel, MessageBoxIcon.Warning);
            if (r == DialogResult.Cancel) return;
            if (r == DialogResult.Yes) { dirBox.Text = shortDir; dir = InstallDir; }
        }
        string pcProblem = PcProblem();
        if (pcProblem != null) { MessageBox.Show(this, pcProblem, AppTitle, MessageBoxButtons.OK, MessageBoxIcon.Error); return; }
        if (iso.Length > 0 && !File.Exists(iso)) { Warn("The disc image was not found:\n" + iso); return; }
        try {
            var root = Path.GetPathRoot(Path.GetFullPath(dir));
            var free = new DriveInfo(root).AvailableFreeSpace;
            if (!built && free < 15L << 30 &&
                MessageBox.Show(this, string.Format("Only {0:0.0} GB is free on {1}. The build needs about 15 GB. Continue anyway?", free / 1073741824.0, root),
                    AppTitle, MessageBoxButtons.YesNo, MessageBoxIcon.Warning) != DialogResult.Yes) return;
        } catch { }
        string[] missing = missingTools ?? DetectMissingTools();
        if (missing.Length == 0) toolsCheck.Checked = false;   // nothing to install: don't pass the licence switch
        else if (!toolsCheck.Checked)
        {
            var r = MessageBox.Show(this,
                "This PC needs " + string.Join(" and ", missing) + " to build the game.\n\n" +
                "Install them now? They are free. Windows asks for administrator approval once, and choosing Yes accepts " +
                "the Visual Studio licence terms (" + VsLicenseUrl + ").",
                AppTitle, MessageBoxButtons.YesNo, MessageBoxIcon.Question);
            if (r != DialogResult.Yes) { status.Text = "Setup needs " + string.Join(" and ", missing) + ". Tick the box to install them."; return; }
            toolsCheck.Checked = true;
        }
        SaveSettings();
        cancelled = false; lastError = null;
        log.Clear();
        SetBusy(true);
        SetProgress(0, "Unpacking the project source");
        var t = new Thread(() => Run(dir, iso)) { IsBackground = true };
        t.Start();
    }

    void Run(string dir, string iso)
    {
        try
        {
            Directory.CreateDirectory(dir);
            string src = Path.Combine(dir, "src");
            UnpackSource(src);
            // The project's own launcher scripts sit in the install folder, as the setup package lays them out.
            foreach (var f in new[] { "Play.cmd", "Prepare.cmd", "README.txt" })
                File.Copy(Path.Combine(src, "launcher", f), Path.Combine(dir, f), true);
            // A copy of this program in the install folder, for the shortcut and for updates.
            try {
                string me = Application.ExecutablePath, copy = Path.Combine(dir, ExeName);
                if (!string.Equals(Path.GetFullPath(me), Path.GetFullPath(copy), StringComparison.OrdinalIgnoreCase)) File.Copy(me, copy, true);
            } catch (Exception e) { AppendLog("Could not copy " + ExeName + " into the install folder: " + e.Message); }

            string script = Path.Combine(src, "launcher", "Install-SWS.ps1");
            var args = new StringBuilder();
            args.Append("-NoProfile -ExecutionPolicy Bypass -File ").Append(Quote(script));
            args.Append(" -Launcher -InstallDir ").Append(Quote(dir));
            if (iso.Length > 0) args.Append(" -Iso ").Append(Quote(iso));
            bool tools = false; Invoke((Action)(() => tools = toolsCheck.Checked));
            if (tools) args.Append(" -AcceptVsLicense");
            AppendLog("> powershell " + args);

            var psi = new ProcessStartInfo("powershell.exe", args.ToString()) {
                UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = dir,
                RedirectStandardOutput = true, RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8 };
            proc = new Process { StartInfo = psi };
            proc.OutputDataReceived += (s, e) => { if (e.Data != null) OnLine(e.Data); };
            proc.ErrorDataReceived += (s, e) => { if (e.Data != null) AppendLog(e.Data); };
            proc.Start();
            proc.BeginOutputReadLine(); proc.BeginErrorReadLine();
            proc.WaitForExit();
            int code = proc.ExitCode;
            proc.Dispose(); proc = null;
            BeginInvoke((Action)(() => Finished(code, dir)));
        }
        catch (Exception e)
        {
            proc = null;
            lastError = e.Message;
            BeginInvoke((Action)(() => Finished(-1, dir)));
        }
    }

    // Unpacks the bundled source unless the same version is already there. Build output, the SDK, the extracted
    // game files and saves (app\out, .deps, game, run, logs) are not in the zip and stay untouched.
    void UnpackSource(string src)
    {
        var asm = Assembly.GetExecutingAssembly();
        using (var s = asm.GetManifestResourceStream("source.zip"))
        {
            if (s == null) throw new Exception("This setup program has no project source inside it (resource source.zip is missing).");
            using (var zip = new ZipArchive(s, ZipArchiveMode.Read))
            {
                var stampEntry = zip.GetEntry("sws_bundled.txt");
                string version = "unknown";
                if (stampEntry != null) using (var r = new StreamReader(stampEntry.Open())) version = r.ReadLine() ?? "unknown";
                string have = null;
                try { have = File.ReadAllLines(Path.Combine(src, "sws_bundled.txt")).FirstOrDefault(); } catch { }
                if (have == version && File.Exists(Path.Combine(src, "tools", "Setup-SWSRecomp.ps1"))) { AppendLog("Source " + version + " is already unpacked."); return; }
                AppendLog("Unpacking source " + version + " into " + src);
                string full = Path.GetFullPath(src) + Path.DirectorySeparatorChar;
                foreach (var e in zip.Entries)
                {
                    string target = Path.GetFullPath(Path.Combine(src, e.FullName.Replace('/', Path.DirectorySeparatorChar)));
                    if (!target.StartsWith(full, StringComparison.OrdinalIgnoreCase)) continue;
                    if (e.FullName.EndsWith("/")) { Directory.CreateDirectory(target); continue; }
                    if (e.Name == "sws_bundled.txt") continue;   // written last, so a cut-off unpack is redone
                    Directory.CreateDirectory(Path.GetDirectoryName(target));
                    byte[] data;
                    using (var es = e.Open()) using (var ms = new MemoryStream()) { es.CopyTo(ms); data = ms.ToArray(); }
                    // A file that didn't change keeps its date, so an update rebuilds only what changed (a new
                    // manifest date alone would redo the whole recompilation).
                    if (File.Exists(target) && new FileInfo(target).Length == data.Length && File.ReadAllBytes(target).SequenceEqual(data)) continue;
                    File.WriteAllBytes(target, data);
                    // Zip times have no time zone: one packed on a UTC machine lands hours in the future here, and
                    // ninja then regenerates build.ninja forever ("still dirty after 100 tries"). Date files now.
                    File.SetLastWriteTime(target, DateTime.Now);
                }
                stampEntry.ExtractToFile(Path.Combine(src, "sws_bundled.txt"), true);
            }
        }
    }

    void OnLine(string l)
    {
        if (l.StartsWith("progress "))
        {
            var parts = l.Split(new[] { ' ' }, 3);
            double f;
            if (parts.Length >= 2 && double.TryParse(parts[1], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out f))
                SetProgress(f, parts.Length > 2 ? parts[2] : null);
            return;
        }
        if (l.StartsWith("ERROR: ")) lastError = l.Substring(7);
        else if (l.StartsWith("wrong-input game ")) lastError = l.Substring(17);
        AppendLog(l);
    }

    void Finished(int code, string dir)
    {
        SetBusy(false);
        if (cancelled) { SetProgress(0, "Cancelled. Press Install to continue where it stopped."); return; }
        if (code == 0 && IsBuilt(dir))
        {
            SetProgress(1, "Ready to play.");
            if (shortcutCheck.Checked) CreateShortcut(dir);
            RefreshState();
            AcceptButton = playBtn;
            // Only the first time: once the game has been played, the Base game + tick holds the choice (a rebuild asks nothing).
            if (PlayedBefore(dir)) { playBtn.Focus(); return; }
            using (var pick = new ModeDialog(unlockCheck.Checked))
            {
                var r = pick.ShowDialog(this);
                if (r == DialogResult.Cancel) return;
                unlockCheck.Checked = pick.PlusChosen;
                SaveSettings();
                Play();
            }
            return;
        }
        string why = lastError ?? ("Setup stopped (code " + code + ").");
        status.Text = "Setup failed: " + why;
        detailsCheck.Checked = true;
        MessageBox.Show(this, why + "\n\nThe full log is install.log in the install folder (" + dir + ").", AppTitle, MessageBoxButtons.OK, MessageBoxIcon.Error);
    }

    void Cancel()
    {
        if (proc == null) return;
        if (MessageBox.Show(this, "Stop the setup? Pressing Install later continues from where it stopped.", AppTitle,
                MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
        cancelled = true;
        KillTree();
    }

    void KillTree()
    {
        try {
            var p = proc;
            if (p != null && !p.HasExited)
                Process.Start(new ProcessStartInfo("taskkill", "/PID " + p.Id + " /T /F") { CreateNoWindow = true, UseShellExecute = false }).WaitForExit(10000);
        } catch { }
    }

    void OnClosing(object sender, FormClosingEventArgs e)
    {
        if (proc == null) { SaveSettings(); return; }
        if (MessageBox.Show(this, "Setup is still running. Stop it and close?", AppTitle, MessageBoxButtons.YesNo, MessageBoxIcon.Warning) != DialogResult.Yes) { e.Cancel = true; return; }
        cancelled = true;
        KillTree();
    }

    // ---------- play ----------
    public string PlayDirect()
    {
        string dir = InstallDir;
        if (!IsBuilt(dir)) return "The game is not installed yet. Press Install first.";
        string run = Path.Combine(dir, "src", "tools", "run.ps1");
        if (!File.Exists(run)) return "The game's files are incomplete (src\\tools\\run.ps1 is missing). Press Rebuild.";
        // The same switches Play.cmd passes (picture scale, music diagnostics off, saves beside the install), plus the
        // keyboard option, which Play.cmd has no argument for.
        var args = new StringBuilder("-NoProfile -ExecutionPolicy Bypass -File ").Append(Quote(run));
        args.Append(" -Scale ").Append(Preset == "fast" ? "1" : Preset == "ultra" ? "3" : Preset == "extreme" ? "4" : "2").Append(" -NoXmaDiag");
        args.Append(" -UserData ").Append(Quote(Path.Combine(dir, "userdata")));
        if (mnkCheck.Checked) args.Append(" -Mnk");
        args.Append(" -Aa ").Append(aaSetting);
        args.Append(" -Upscale ").Append(upscaleSetting).Append(" -Aniso ").Append(anisoSetting);
        if (tearingSetting == "1") args.Append(" -Tearing");
        if (unlockCheck.Checked) args.Append(" -Cheat money,respect,unlock,powers,items,mtn,req");   // the cheat menu's 'unlock everything', on every start
        try {
            Process.Start(new ProcessStartInfo("powershell.exe", args.ToString()) {
                UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Path.Combine(dir, "src") });
            return null;
        } catch (Exception e) { return "The game could not be started: " + e.Message; }
    }

    // ---------- build tools: the same checks as launcher\Install-SWS.ps1 (Find-Vs, Find-Clang) ----------
    static string[] DetectMissingTools()
    {
        var missing = new List<string>();
        string vs = FindVs();
        if (vs == null) missing.Add("Visual Studio 2022 Build Tools (C++)");
        var clangs = new List<string>();
        if (vs != null) clangs.Add(Path.Combine(vs, @"VC\Tools\Llvm\x64\bin\clang.exe"));
        clangs.Add(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), @"LLVM\bin\clang.exe"));
        if (!clangs.Any(c => File.Exists(c) && ClangMajor(c) >= 20)) missing.Add("LLVM/clang 20 or newer");
        return missing.ToArray();
    }

    static string FindVs()
    {
        string pf86 = Environment.GetEnvironmentVariable("ProgramFiles(x86)") ?? "";
        string vswhere = Path.Combine(pf86, @"Microsoft Visual Studio\Installer\vswhere.exe");
        if (!File.Exists(vswhere)) return null;
        string first = RunFirstLine(vswhere, "-version [17.0,18.0) -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath");
        return string.IsNullOrEmpty(first) || !Directory.Exists(first) ? null : first;
    }

    static int ClangMajor(string exe)
    {
        var m = System.Text.RegularExpressions.Regex.Match(RunFirstLine(exe, "--version") ?? "", @"version (\d+)\.");
        return m.Success ? int.Parse(m.Groups[1].Value) : 0;
    }

    static string RunFirstLine(string exe, string args)
    {
        try {
            using (var p = Process.Start(new ProcessStartInfo(exe, args) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true }))
            {
                string line = p.StandardOutput.ReadLine();
                p.WaitForExit(15000);
                return line == null ? null : line.Trim();
            }
        } catch { return null; }
    }

    void ShowTools(string[] missing)
    {
        missingTools = missing;
        if (missing.Length == 0)
        {
            toolsCheck.Checked = false; toolsCheck.Visible = false; licLink.Visible = false;
            toolsState.Text = "Build tools: Visual Studio Build Tools and LLVM/clang are already installed.";
            toolsState.ForeColor = Color.FromArgb(40, 120, 40);
            toolsState.Margin = new Padding(0, S(14), 0, 0);
            return;
        }
        toolsCheck.Visible = true;
        toolsState.Text = "Needed: " + string.Join(" and ", missing) + ".";
        licLink.Visible = true;
        toolsState.ForeColor = Theme.PadB;
    }

    // Problems that stop the game from running on this PC at all, found before a long build.
    [DllImport("kernel32.dll")] static extern bool IsProcessorFeaturePresent(int feature);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct OsVersionInfo
    {
        public int Size, Major, Minor, Build, Platform;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string CsdVersion;
    }
    [DllImport("ntdll.dll")] static extern int RtlGetVersion(ref OsVersionInfo info);

    static int RealWindowsMajor()
    {
        try {
            var v = new OsVersionInfo { Size = Marshal.SizeOf(typeof(OsVersionInfo)) };
            if (RtlGetVersion(ref v) == 0) return v.Major;
        } catch { }
        return 10;   // can't tell: let setup try rather than refuse a PC that may be fine
    }
    const int PF_AVX2_INSTRUCTIONS_AVAILABLE = 40;

    static string PcProblem()
    {
        if (!Environment.Is64BitOperatingSystem) return "This game needs 64-bit Windows 10 or 11.";
        // Environment.OSVersion reports Windows 8 (6.2) to programs without a Windows 10 manifest entry, so ask the kernel.
        if (RealWindowsMajor() < 10) return "This game needs Windows 10 or 11.";
        bool avx2 = true;
        try { avx2 = IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE); } catch { }   // older Windows 10 builds don't know the flag: let setup try
        if (!avx2) return "This PC's processor doesn't support AVX2, which the game needs (most Intel and AMD processors from 2013-2015 onward have it).";
        return null;
    }

    void OpenSub(string sub)
    {
        string d = Path.Combine(InstallDir, sub);
        if (Directory.Exists(d)) Process.Start("explorer.exe", Quote(d));
    }

    void Play()
    {
        SaveSettings();
        string err = PlayDirect();
        if (err != null) Warn(err); else status.Text = "Starting the game... (it opens in its own window)";
        RefreshState();
    }

    void CreateShortcut(string dir)
    {
        try {
            string exe = Path.Combine(dir, ExeName);
            if (!File.Exists(exe)) exe = Application.ExecutablePath;
            string lnk = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "Shaun White Snowboarding.lnk");
            var shellType = Type.GetTypeFromProgID("WScript.Shell");
            object shell = Activator.CreateInstance(shellType);
            object sc = shellType.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, shell, new object[] { lnk });
            var t = sc.GetType();
            t.InvokeMember("TargetPath", BindingFlags.SetProperty, null, sc, new object[] { exe });
            t.InvokeMember("Arguments", BindingFlags.SetProperty, null, sc, new object[] { "--play" });
            t.InvokeMember("WorkingDirectory", BindingFlags.SetProperty, null, sc, new object[] { dir });
            t.InvokeMember("IconLocation", BindingFlags.SetProperty, null, sc, new object[] { exe + ",0" });
            t.InvokeMember("Description", BindingFlags.SetProperty, null, sc, new object[] { "Play Shaun White Snowboarding (PC recompilation)" });
            t.InvokeMember("Save", BindingFlags.InvokeMethod, null, sc, null);
            AppendLog("Desktop shortcut: " + lnk);
        } catch (Exception e) { AppendLog("Could not create the desktop shortcut: " + e.Message); }
    }

    // ---------- helpers ----------
    void SetBusy(bool busy)
    {
        installBtn.Text = busy ? "CANCEL" : (IsBuilt(InstallDir) ? "REBUILD" : "INSTALL");
        installBtn.Badge = busy ? "B" : "X"; installBtn.Invalidate();
        playBtn.Enabled = !busy && IsBuilt(InstallDir);
        foreach (Control c in new Control[] { isoBox, dirBox, toolsCheck, pictureBox, mnkCheck, unlockCheck }) c.Enabled = !busy;
        bar.Riding = busy;
        UseWaitCursor = false;
    }

    void SetProgress(double f, string text)
    {
        if (InvokeRequired) { BeginInvoke((Action)(() => SetProgress(f, text))); return; }
        bar.Value = Math.Max(0, Math.Min(1000, (int)(f * 1000)));
        if (!string.IsNullOrEmpty(text)) status.Text = text;
    }

    void AppendLog(string l)
    {
        if (InvokeRequired) { BeginInvoke((Action)(() => AppendLog(l))); return; }
        if (log.TextLength > 2000000) log.Text = log.Text.Substring(log.TextLength - 1000000);
        log.AppendText(l + Environment.NewLine);
    }

    void Warn(string m) { MessageBox.Show(this, m, AppTitle, MessageBoxButtons.OK, MessageBoxIcon.Warning); }
    static string Quote(string s) { return "\"" + s + "\""; }
    static void OpenUrl(string u) { try { Process.Start(u); } catch { } }
}


// ---------- look: the game's menus (white snowy wash, black brush strokes, ink splatter, stencil capitals, pad badges) ----------
static class Theme
{
    public static readonly Color Paper = Color.FromArgb(238, 238, 236);
    public static readonly Color Ink   = Color.FromArgb(16, 16, 16);
    public static readonly Color Smoke = Color.FromArgb(105, 105, 105);
    public static readonly Color PadA  = Color.FromArgb(76, 175, 60);
    public static readonly Color PadB  = Color.FromArgb(214, 44, 40);
    public static readonly Color PadX  = Color.FromArgb(40, 112, 214);
    public static readonly Color PadY  = Color.FromArgb(244, 176, 40);
    // Tall condensed capitals: Impact is on every Windows PC.
    public static readonly string Display = "Impact";

    public static Color Pad(string b)
    {
        switch (b) { case "A": return PadA; case "B": return PadB; case "X": return PadX; case "Y": return PadY; }
        return Smoke;
    }

    // A ragged brush stroke filling r: rough top and bottom edges, a tapered dry-brush tail on the right.
    public static GraphicsPath Brush(RectangleF r, int seed)
    {
        var rnd = new Random(seed);
        var pts = new List<PointF>();
        int n = Math.Max(8, (int)(r.Width / 9));
        for (int i = 0; i <= n; i++) pts.Add(new PointF(r.X + r.Width * i / n, r.Y + (float)rnd.NextDouble() * r.Height * 0.16f));
        for (int i = 0; i < 4; i++)                    // dry-brush bristles at the end
        {
            float y = r.Y + r.Height * (0.2f + 0.2f * i);
            pts.Add(new PointF(r.Right - (float)rnd.NextDouble() * 10, y));
            pts.Add(new PointF(r.Right - 12 - (float)rnd.NextDouble() * 10, y + r.Height * 0.1f));
        }
        for (int i = n; i >= 0; i--) pts.Add(new PointF(r.X + r.Width * i / n, r.Bottom - (float)rnd.NextDouble() * r.Height * 0.16f));
        var p = new GraphicsPath();
        p.AddPolygon(pts.ToArray());
        return p;
    }

    public static void Badge(Graphics g, string letter, RectangleF r, bool enabled)
    {
        Color c = enabled ? Pad(letter) : Color.FromArgb(170, 170, 170);
        using (var ring = new SolidBrush(Color.FromArgb(235, 235, 235))) g.FillEllipse(ring, r);
        var inner = RectangleF.Inflate(r, -3, -3);
        using (var b = new LinearGradientBrush(inner, Lighten(c, 0.35f), c, LinearGradientMode.Vertical)) g.FillEllipse(b, inner);
        using (var pen = new Pen(Color.FromArgb(120, 0, 0, 0), 1f)) g.DrawEllipse(pen, inner);
        using (var f = new Font(Display, inner.Height * 0.62f, GraphicsUnit.Pixel))
        using (var sf = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center })
        using (var w = new SolidBrush(Color.White))
            g.DrawString(letter, f, w, new RectangleF(inner.X, inner.Y + inner.Height * 0.04f, inner.Width, inner.Height), sf);
    }

    public static Color Lighten(Color c, float t)
    {
        return Color.FromArgb(c.A, (int)(c.R + (255 - c.R) * t), (int)(c.G + (255 - c.G) * t), (int)(c.B + (255 - c.B) * t));
    }
}

// The title strip: misty snow, ink splatter, a vine flourish and the title, in the style of the game's menus.
// Drawn into a bitmap only when its size changes, so resizing the window stays smooth.
class Banner : Control
{
    Bitmap cache;

    public Banner()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        if (Width < 2 || Height < 2) return;
        if (cache == null || cache.Width != Width || cache.Height != Height)
        {
            if (cache != null) cache.Dispose();
            cache = Render(Width, Height);
        }
        e.Graphics.DrawImageUnscaled(cache, 0, 0);
    }

    protected override void Dispose(bool disposing) { if (disposing && cache != null) cache.Dispose(); base.Dispose(disposing); }

    static Bitmap Render(int W, int H)
    {
        var bmp = new Bitmap(W, H);
        float u = H / 150f;   // everything below is laid out for a 150 px strip and scaled to the real one
        using (var g = Graphics.FromImage(bmp))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
            g.Clear(Theme.Paper);
            var rnd = new Random(11);
            for (int i = 0; i < 14; i++)   // grey mist streaks like blown snow
            {
                float x = (float)rnd.NextDouble() * W, y = (float)rnd.NextDouble() * H;
                float w = (160 + (float)rnd.NextDouble() * 360) * u, h = (24 + (float)rnd.NextDouble() * 50) * u;
                using (var b = new SolidBrush(Color.FromArgb(12 + rnd.Next(12), 90, 90, 95)))
                {
                    var st = g.Save();
                    g.TranslateTransform(x, y); g.RotateTransform(-12 + (float)rnd.NextDouble() * 6);
                    g.FillEllipse(b, -w / 2, -h / 2, w, h);
                    g.Restore(st);
                }
            }
            Splatter(g, rnd, W - 262 * u, 118 * u, 34, 0.36f * u);
            Rack(g, W - 18 * u, u);

            // Title: stencil capitals sized to fit the strip's width, on a faint grey brush wash.
            using (var f = FitFont(g, "SHAUN WHITE SNOWBOARDING", 56 * u, W - 250 * u))
            {
                var sz = g.MeasureString("SHAUN WHITE SNOWBOARDING", f);
                using (var wash = Theme.Brush(new RectangleF(14 * u, 16 * u, sz.Width + 30 * u, sz.Height * 0.9f), 3))
                using (var b = new SolidBrush(Color.FromArgb(34, 40, 40, 40))) g.FillPath(b, wash);
                var st = g.Save();
                g.TranslateTransform(26 * u, 10 * u); g.RotateTransform(-2f);
                using (var ink = new SolidBrush(Theme.Ink)) g.DrawString("SHAUN WHITE SNOWBOARDING", f, ink, 0, 0);
                g.Restore(st);
                float by = 14 * u + sz.Height;
                using (var sf = new Font(Theme.Display, 22 * u, GraphicsUnit.Pixel))
                {
                    const string sub = "PC RECOMP  /  RETAIL + TARGET EDITION";
                    var ss = g.MeasureString(sub, sf);
                    using (var banner = Theme.Brush(new RectangleF(20 * u, by, ss.Width + 50 * u, ss.Height + 12 * u), 5))
                    using (var b = new SolidBrush(Theme.Ink)) g.FillPath(b, banner);
                    using (var white = new SolidBrush(Color.White)) g.DrawString(sub, sf, white, 34 * u, by + 6 * u);
                }
            }
        }
        return bmp;
    }

    // The largest Impact (in pixels) up to maxPx whose text fits in maxWidth.
    static Font FitFont(Graphics g, string text, float maxPx, float maxWidth)
    {
        float px = maxPx;
        while (true)
        {
            var f = new Font(Theme.Display, px, GraphicsUnit.Pixel);
            if (px <= 14 || g.MeasureString(text, f).Width <= maxWidth) return f;
            f.Dispose();
            px -= 2;
        }
    }

    static void Splatter(Graphics g, Random rnd, float cx, float cy, int n, float scale)
    {
        using (var b = new SolidBrush(Color.FromArgb(200, 18, 18, 18)))
            for (int i = 0; i < n; i++)
            {
                double a = rnd.NextDouble() * Math.PI * 2, d = Math.Pow(rnd.NextDouble(), 1.6) * 90 * scale;
                float r = (float)(1 + rnd.NextDouble() * (d < 25 * scale ? 9 : 4)) * Math.Max(0.6f, scale * 1.6f);
                g.FillEllipse(b, cx + (float)(Math.Cos(a) * d) - r, cy + (float)(Math.Sin(a) * d * 0.6) - r, r * 2, r * 2);
            }
    }

    // A rack of five snowboards at the right end of the strip. Made-up designs in the pad button colours.
    static void Rack(Graphics g, float right, float u)
    {
        var colors = new[] { Theme.PadA, Color.FromArgb(214, 44, 40), Color.FromArgb(40, 110, 220), Color.FromArgb(235, 180, 20), Color.FromArgb(120, 124, 126) };
        float left = right - 200 * u, foot = 138 * u;
        using (var rail = new Pen(Theme.Ink, 6 * u) { StartCap = LineCap.Round, EndCap = LineCap.Round }) {
            g.DrawLine(rail, left + 6 * u, foot, left + 14 * u, 44 * u);
            g.DrawLine(rail, right - 6 * u, foot, right - 14 * u, 44 * u);
            g.DrawLine(rail, left + 14 * u, 50 * u, right - 14 * u, 50 * u);
        }
        for (int i = 0; i < 5; i++) {
            float len = (i % 2 == 0 ? 122 : 114) * u, w = 25 * u;
            var st = g.Save();
            g.TranslateTransform(left + (32 + i * 34) * u, foot - 4 * u - len / 2); g.RotateTransform(i % 2 == 0 ? 2.5f : -1.5f);
            using (var shape = Board(w, len)) {
                using (var b = new SolidBrush(colors[i])) g.FillPath(b, shape);
                var clip = g.Save(); g.SetClip(shape, CombineMode.Intersect);
                using (var white = new SolidBrush(Color.FromArgb(235, 255, 255, 255))) using (var ink = new SolidBrush(Theme.Ink)) using (var line = new Pen(Color.FromArgb(235, 255, 255, 255), 4 * u)) {
                    if (i == 0) for (int k = -4; k < 5; k++) g.DrawLine(line, -w, k * 16 * u + 12 * u, w, k * 16 * u - 12 * u);                     // slashes
                    if (i == 1) { g.FillRectangle(ink, -w, -len / 2, 2 * w, len * 0.3f); g.FillRectangle(white, -w, -len * 0.2f, 2 * w, 5 * u); }   // dipped nose
                    if (i == 2) for (int k = -3; k < 4; k++) g.DrawLines(line, new[] { new PointF(-w, k * 20 * u + 8 * u), new PointF(0, k * 20 * u - 6 * u), new PointF(w, k * 20 * u + 8 * u) });   // peaks
                    if (i == 3) for (int k = 0; k < 6; k++) { float r = (3 + k % 3 * 2) * u; g.FillEllipse(ink, (k % 2 * 9 - 4.5f) * u - r, (k * 19 - 48) * u - r, 2 * r, 2 * r); }   // spots
                    if (i == 4) { g.FillRectangle(white, -3 * u, -len, 6 * u, 2 * len); g.FillRectangle(ink, 4.5f * u, -len, 3 * u, 2 * len); }   // stripes
                }
                g.Restore(clip);
                using (var edge = new Pen(Theme.Ink, 2.2f * u)) g.DrawPath(edge, shape);
            }
            using (var strap = new Pen(Theme.Ink, 6 * u) { StartCap = LineCap.Round, EndCap = LineCap.Round })   // bindings
                foreach (float y in new[] { -len * 0.17f, len * 0.17f }) g.DrawLine(strap, -w * 0.46f, y, w * 0.46f, y);
            g.Restore(st);
        }
        using (var bar = new Pen(Theme.Ink, 7 * u) { StartCap = LineCap.Round, EndCap = LineCap.Round }) g.DrawLine(bar, left + 2 * u, 128 * u, right - 2 * u, 128 * u);
    }

    // Standing board outline: round ends, a little waist in the middle.
    static GraphicsPath Board(float w, float len)
    {
        float a = w / 2, t = len / 2, r = w * 0.62f, waist = w * 0.07f; var p = new GraphicsPath();
        p.AddBezier(-a, -t + r, -a, -t, a, -t, a, -t + r);
        p.AddBezier(a, -t + r, a - waist, -t * 0.3f, a - waist, t * 0.3f, a, t - r);
        p.AddBezier(a, t - r, a, t, -a, t, -a, t - r);
        p.AddBezier(-a, t - r, -a + waist, t * 0.3f, -a + waist, -t * 0.3f, -a, -t + r);
        p.CloseFigure();
        return p;
    }
}

// A TableLayoutPanel that paints off-screen first, so resizing doesn't flicker.
class BufferedTable : TableLayoutPanel
{
    public BufferedTable() { DoubleBuffered = true; ResizeRedraw = false; }
}

// A menu prompt: a black brush stroke with white stencil capitals and, for the main actions, the pad badge.
class FlatButton : Button
{
    public enum Style { Primary, Accent, Ghost }
    public Style Kind = Style.Primary;
    public string Badge;
    bool hover, down;

    public FlatButton()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
        FlatStyle = FlatStyle.Flat; FlatAppearance.BorderSize = 0;
        BackColor = Theme.Paper;
        Cursor = Cursors.Hand;
    }

    protected override void OnMouseEnter(EventArgs e) { hover = true; Invalidate(); base.OnMouseEnter(e); }
    protected override void OnMouseLeave(EventArgs e) { hover = false; down = false; Invalidate(); base.OnMouseLeave(e); }
    protected override void OnMouseDown(MouseEventArgs e) { down = true; Invalidate(); base.OnMouseDown(e); }
    protected override void OnMouseUp(MouseEventArgs e) { down = false; Invalidate(); base.OnMouseUp(e); }
    protected override void OnEnabledChanged(EventArgs e) { Invalidate(); base.OnEnabledChanged(e); }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
        g.Clear(Parent != null ? Parent.BackColor : Theme.Paper);
        float off = down ? 1.5f : 0;
        bool small = Kind == Style.Ghost;
        float badge = string.IsNullOrEmpty(Badge) ? 0 : Height - 8;
        var stroke = new RectangleF(badge * 0.55f + off, (small ? 5 : 7) + off, Width - badge * 0.55f - 2, Height - (small ? 10 : 14));
        Color ink = !Enabled ? Color.FromArgb(165, 165, 165) : small ? Color.FromArgb(hover ? 30 : 60, 60, 60) : Theme.Ink;
        using (var path = Theme.Brush(stroke, Text.GetHashCode() & 0xffff))
        using (var b = new SolidBrush(ink)) g.FillPath(b, path);
        if (hover && Enabled && !small)
            using (var pen = new Pen(Color.FromArgb(160, Theme.Pad(Badge)), 2f)) g.DrawLine(pen, stroke.X + 8, stroke.Bottom + 2, stroke.Right - 18, stroke.Bottom + 1);
        var textRect = new RectangleF(stroke.X + badge * 0.5f + 4, stroke.Y, stroke.Width - badge * 0.5f - 14, stroke.Height);
        using (var f = new Font(Theme.Display, stroke.Height * (small ? 0.62f : 0.66f), GraphicsUnit.Pixel))
        using (var sf = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center, Trimming = StringTrimming.None, FormatFlags = StringFormatFlags.NoWrap })
        using (var tb = new SolidBrush(Enabled ? Color.White : Color.FromArgb(235, 235, 235)))
            g.DrawString(Text, f, tb, textRect, sf);
        if (badge > 0) Theme.Badge(g, Badge, new RectangleF(2 + off, 4 + off, badge, badge), Enabled);
        if (Focused && ShowFocusCues)
            using (var pen = new Pen(Color.FromArgb(140, Theme.Ink)) { DashStyle = DashStyle.Dot })
                g.DrawRectangle(pen, 1, 1, Width - 3, Height - 3);
    }
}

// Progress: a grey brush track filled with black ink, a green edge where it's going.
class SnowProgress : Control
{
    // A torn strip of paint that fills up, with a snowboarder riding its end. The rider sways while something is running,
    // so a long step still looks alive.
    int value; float phase;
    readonly System.Windows.Forms.Timer sway = new System.Windows.Forms.Timer { Interval = 50 };
    public int Maximum = 1000;
    public int Value { get { return value; } set { this.value = Math.Max(0, Math.Min(Maximum, value)); sway.Enabled = this.value > 0 && this.value < Maximum && Riding; Invalidate(); } }
    bool riding;
    public bool Riding { get { return riding; } set { riding = value; Value = this.value; } }
    float RiderRoom { get { return Height * 0.7f; } }   // above the strip

    public SnowProgress()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
        BackColor = Theme.Paper;
        sway.Tick += (o, e) => { phase += 0.14f; Invalidate(); };
    }

    protected override void Dispose(bool disposing) { if (disposing) sway.Dispose(); base.Dispose(disposing); }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.Clear(Theme.Paper);
        var track = new RectangleF(0, RiderRoom, Width - 1, Height - 1 - RiderRoom);
        using (var p = Theme.Brush(track, 9)) using (var b = new SolidBrush(Color.FromArgb(70, 60, 60, 60))) g.FillPath(b, p);
        float w = track.Width * value / Maximum;
        if (w >= 2) {
            var state = g.Save();
            g.SetClip(new RectangleF(0, 0, w, Height));
            using (var p = Theme.Brush(track, 9)) using (var b = new SolidBrush(Theme.Ink)) g.FillPath(b, p);
            g.Restore(state);
        }
        if (value > 0) DrawRider(g, Math.Max(RiderRoom * 0.55f, Math.Min(w, Width - RiderRoom * 0.6f)), RiderRoom + track.Height * 0.06f, RiderRoom / 88f);
    }

    // Drawn for this tool: a crouched rider, x / y = where the board touches the snow, k = pixels per unit (about 88 units tall).
    void DrawRider(Graphics g, float x, float y, float k)
    {
        float lean = sway.Enabled ? (float)Math.Sin(phase) : 0f;
        var state = g.Save();
        g.TranslateTransform(x, y); g.ScaleTransform(k, k);
        if (sway.Enabled)
            using (var snow = new SolidBrush(Color.FromArgb(150, 150, 156, 160)))
                for (int i = 0; i < 6; i++) {   // spray behind the board
                    float t = (phase * 0.9f + i / 6f) % 1f, r = 4.5f * (1f - t);
                    g.FillEllipse(snow, -36 - t * 34 - r, -4 - (float)Math.Sin(t * Math.PI) * (10 + 3 * (i % 3)) - r, 2 * r, 2 * r);
                }
        g.RotateTransform(4f + 3f * lean);
        float dip = 2f * lean;
        using (var board = Round(Theme.PadA, 7)) g.DrawBezier(board, -40, -9, -26, -2, 26, -2, 40, -9);
        using (var limb = Round(Theme.Ink, 11)) {
            g.DrawLines(limb, new[] { new PointF(-17, -9), new PointF(-22, -26), new PointF(-7, -37 + dip) });
            g.DrawLines(limb, new[] { new PointF(16, -9), new PointF(15, -28), new PointF(-7, -37 + dip) });
        }
        using (var body = Round(Theme.Ink, 17)) g.DrawLine(body, -6, -41 + dip, 5, -59 + dip);
        using (var arm = Round(Theme.Ink, 8)) {
            g.DrawLines(arm, new[] { new PointF(6, -62 + dip), new PointF(22, -53 + dip), new PointF(37, -60 + dip - 3 * lean) });
            g.DrawLines(arm, new[] { new PointF(2, -62 + dip), new PointF(-15, -61 + dip), new PointF(-29, -70 + dip + 3 * lean) });
        }
        using (var b = new SolidBrush(Theme.Ink)) g.FillEllipse(b, 5, -85 + dip, 18, 18);
        using (var goggles = Round(Theme.PadA, 4)) g.DrawLine(goggles, 16, -77 + dip, 21, -76 + dip);
        g.Restore(state);
    }

    static Pen Round(Color c, float w) { return new Pen(c, w) { StartCap = LineCap.Round, EndCap = LineCap.Round, LineJoin = LineJoin.Round }; }
}


// After a build: "How do you want to play?" Base game (normal progression) or Base game + (everything unlocked on
// every start). Same look as the main window; the choice can be changed later with the Base game + tick.
// The save backups tools\run.ps1 makes (save-backups\<time>_<before|after>\saves), with a way back to any of them.
class SavesDialog : Form
{
    readonly string userdata, backups;
    readonly ListBox list = new ListBox();
    readonly List<string> dirs = new List<string>();
    readonly FlatButton restore;

    static int S(int px) { try { using (var g = Graphics.FromHwnd(IntPtr.Zero)) return (int)Math.Round(px * Math.Max(1f, g.DpiX / 96f)); } catch { return px; } }

    public SavesDialog(string installDir)
    {
        userdata = Path.Combine(installDir, "userdata"); backups = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "SWSBR", "save-backups");
        Text = SetupForm.AppTitle;
        FormBorderStyle = FormBorderStyle.FixedDialog; MaximizeBox = false; MinimizeBox = false;
        StartPosition = FormStartPosition.CenterParent; ShowInTaskbar = false;
        BackColor = Theme.Paper; ForeColor = Theme.Ink; Font = new Font("Segoe UI", 10f);
        AutoScaleMode = AutoScaleMode.None;
        ClientSize = new Size(S(620), S(440));
        var title = new Label { Text = "SAVES", Font = new Font(Theme.Display, 22f), AutoSize = true, Location = new Point(S(28), S(16)), BackColor = Theme.Paper };
        var info = new Label { AutoSize = false, Location = new Point(S(30), S(66)), Size = new Size(S(560), S(48)), BackColor = Theme.Paper,
            Text = "Your save is backed up every time the game starts and closes, if it changed. Backups are kept even if you delete or reinstall the game. Pick one to go back to it." };
        list.Location = new Point(S(30), S(120)); list.Size = new Size(S(560), S(220)); list.IntegralHeight = false;
        restore = new FlatButton { Text = "RESTORE", Kind = FlatButton.Style.Primary, Size = new Size(S(200), S(54)), Location = new Point(S(30), S(362)) };
        var open = new FlatButton { Text = "OPEN FOLDER", Kind = FlatButton.Style.Accent, Size = new Size(S(200), S(54)), Location = new Point(S(250), S(362)) };
        restore.Click += (o, e) => Restore();
        open.Click += (o, e) => { if (Directory.Exists(userdata)) Process.Start("explorer.exe", "\"" + userdata + "\""); };
        list.SelectedIndexChanged += (o, e) => restore.Enabled = list.SelectedIndex >= 0 && list.SelectedIndex < dirs.Count;
        Controls.AddRange(new Control[] { title, info, list, restore, open });
        Fill();
    }

    void Fill()
    {
        list.Items.Clear(); dirs.Clear(); restore.Enabled = false;
        if (Directory.Exists(backups))
            foreach (string d in Directory.GetDirectories(backups).OrderByDescending(x => x)) {
                string n = Path.GetFileName(d); DateTime t;
                if (n.Length < 15 || !File.Exists(Path.Combine(d, "files.txt"))) continue;
                if (!DateTime.TryParseExact(n.Substring(0, 15), "yyyyMMdd_HHmmss", System.Globalization.CultureInfo.InvariantCulture, System.Globalization.DateTimeStyles.None, out t)) continue;
                dirs.Add(d);
                list.Items.Add(t.ToString("f") + (n.EndsWith("_after") ? "   -   after playing" : n.EndsWith("_before") ? "   -   before playing" : "   -   before a restore"));
            }
        if (dirs.Count == 0) list.Items.Add("No backups yet. The first one is made the next time you play.");
    }

    static void CopyTree(string from, string to, bool skipCache)
    {
        Directory.CreateDirectory(to);
        foreach (string f in Directory.GetFiles(from)) File.Copy(f, Path.Combine(to, Path.GetFileName(f)), true);
        foreach (string d in Directory.GetDirectories(from))
            if (!skipCache || !string.Equals(Path.GetFileName(d), "cache", StringComparison.OrdinalIgnoreCase)) CopyTree(d, Path.Combine(to, Path.GetFileName(d)), false);
    }

    void Restore()
    {
        int i = list.SelectedIndex;
        if (i < 0 || i >= dirs.Count) return;
        if (Process.GetProcessesByName("sws").Length > 0) { MessageBox.Show(this, "Close the game first.", Text); return; }
        if (MessageBox.Show(this, "Go back to the save from " + list.Items[i] + "?", Text, MessageBoxButtons.YesNo) != DialogResult.Yes) return;
        try {
            if (Directory.Exists(userdata)) {
                string keep = Path.Combine(backups, DateTime.Now.ToString("yyyyMMdd_HHmmss", System.Globalization.CultureInfo.InvariantCulture) + "_restore");
                CopyTree(userdata, Path.Combine(keep, "saves"), true);
                File.WriteAllText(Path.Combine(keep, "files.txt"), "restore");
            }
            CopyTree(Path.Combine(dirs[i], "saves"), userdata, false);
            MessageBox.Show(this, "Done. Your save is back.", Text);
            Fill();
        } catch (Exception e) { MessageBox.Show(this, "The save could not be restored: " + e.Message, Text); }
    }
}

class ModeDialog : Form
{
    public bool PlusChosen { get; private set; }

    static int S(int px) { try { using (var g = Graphics.FromHwnd(IntPtr.Zero)) return (int)Math.Round(px * Math.Max(1f, g.DpiX / 96f)); } catch { return px; } }

    public ModeDialog(bool plusNow)
    {
        Text = SetupForm.AppTitle;
        FormBorderStyle = FormBorderStyle.FixedDialog; MaximizeBox = false; MinimizeBox = false;
        StartPosition = FormStartPosition.CenterParent; ShowInTaskbar = false;
        BackColor = Theme.Paper; ForeColor = Theme.Ink; Font = new Font("Segoe UI", 10f);
        AutoScaleMode = AutoScaleMode.None;
        ClientSize = new Size(S(620), S(330));

        var title = new Label { Text = "HOW DO YOU WANT TO PLAY?", Font = new Font(Theme.Display, 22f), AutoSize = true, Location = new Point(S(28), S(20)), BackColor = Theme.Paper };
        var basic = new Label { AutoSize = false, Location = new Point(S(30), S(80)), Size = new Size(S(560), S(48)), BackColor = Theme.Paper,
            Text = "BASE GAME - the normal game: earn money, unlock boards and gear, and work your way up." };
        var plus = new Label { AutoSize = false, Location = new Point(S(30), S(132)), Size = new Size(S(560), S(70)), BackColor = Theme.Paper,
            Text = "BASE GAME + - everything available from the start: all boards and gear in the shops, the money to buy them, and all focus powers. " +
                   "On the Target Limited Edition disc it also opens the Target mountain. You can switch later with the Base game + tick." };
        var a = new FlatButton { Text = "BASE GAME", Badge = "A", Kind = FlatButton.Style.Accent, Size = new Size(S(240), S(54)), Location = new Point(S(30), S(232)) };
        var y = new FlatButton { Text = "BASE GAME +", Badge = "Y", Kind = FlatButton.Style.Primary, Size = new Size(S(260), S(54)), Location = new Point(S(330), S(232)) };
        a.Click += (o, e) => { PlusChosen = false; DialogResult = DialogResult.OK; };
        y.Click += (o, e) => { PlusChosen = true; DialogResult = DialogResult.OK; };
        Controls.AddRange(new Control[] { title, basic, plus, a, y });
        AcceptButton = plusNow ? y : a;
        CancelButton = null;
    }
}
