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
[assembly: AssemblyProduct("SWSBR - Shaun White Snowboarding recompilation")]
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

    [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);

    public SetupForm()
    {
        Text = AppTitle;
        Font = new Font("Segoe UI", 9.5f);
        AutoScaleMode = AutoScaleMode.Dpi;
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = Theme.Night;
        ForeColor = Theme.Snow;
        MinimumSize = new Size(720, 600);
        Size = new Size(760, 640);
        DoubleBuffered = true;
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

        // Dock order: the last control added docks first, so the body (Fill) goes in first.
        var body = new TableLayoutPanel { Dock = DockStyle.Fill, Padding = new Padding(28, 18, 28, 8), ColumnCount = 3, BackColor = Theme.Night };
        body.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        body.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        body.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        Controls.Add(body);
        var footer = new Panel { Dock = DockStyle.Bottom, Height = 76, BackColor = Theme.Deep, Padding = new Padding(28, 16, 28, 16) };
        Controls.Add(footer);
        var header = new HeaderBanner { Dock = DockStyle.Top, Height = 180 };
        Controls.Add(header);

        int row = 0;
        Caption(body, row++, "DISC IMAGE");
        PathRow(body, row++, isoBox, BrowseIso);
        Caption(body, row++, "INSTALL FOLDER");
        PathRow(body, row++, dirBox, BrowseDir);

        Caption(body, row++, "PICTURE");
        pictureBox.DropDownStyle = ComboBoxStyle.DropDownList;
        pictureBox.FlatStyle = FlatStyle.Flat;
        pictureBox.BackColor = Theme.Field; pictureBox.ForeColor = Theme.Snow;
        pictureBox.Items.AddRange(new object[] { "Sharp  -  1440p + FXAA", "Fast  -  720p, for slower graphics cards" });
        pictureBox.SelectedIndex = 0;
        pictureBox.Width = 300; pictureBox.Margin = new Padding(0, 2, 20, 2);
        Style(mnkCheck, "Keyboard + mouse as the controller");
        mnkCheck.Margin = new Padding(0, 4, 0, 0);
        var pictureRow = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Dock = DockStyle.Fill, Margin = new Padding(0), BackColor = Theme.Night };
        pictureRow.Controls.Add(pictureBox); pictureRow.Controls.Add(mnkCheck);
        body.Controls.Add(pictureRow, 0, row); body.SetColumnSpan(pictureRow, 3);
        row++;

        Style(toolsCheck, "Install Microsoft's C++ build tools and LLVM if missing (one admin prompt)");
        toolsCheck.Margin = new Padding(0, 16, 0, 0);
        body.Controls.Add(toolsCheck, 0, row); body.SetColumnSpan(toolsCheck, 3); row++;
        var lic = new LinkLabel { Text = "Ticking this accepts the Visual Studio licence terms.", AutoSize = true, Margin = new Padding(20, 0, 0, 2),
            ForeColor = Theme.Mist, LinkColor = Theme.Ice, ActiveLinkColor = Theme.Snow, VisitedLinkColor = Theme.Ice, BackColor = Theme.Night };
        lic.LinkArea = new LinkArea(lic.Text.IndexOf("Visual"), "Visual Studio licence terms".Length);
        lic.LinkClicked += (s, e) => OpenUrl(VsLicenseUrl);
        body.Controls.Add(lic, 0, row); body.SetColumnSpan(lic, 3); row++;
        Style(shortcutCheck, "Create a desktop shortcut");
        shortcutCheck.Checked = true;
        body.Controls.Add(shortcutCheck, 0, row); body.SetColumnSpan(shortcutCheck, 3); row++;

        bar.Dock = DockStyle.Fill; bar.Height = 14; bar.Margin = new Padding(0, 18, 0, 6);
        body.Controls.Add(bar, 0, row); body.SetColumnSpan(bar, 3); row++;
        status.AutoSize = true; status.ForeColor = Theme.Snow; status.Font = new Font("Segoe UI Semibold", 10f);
        status.Text = "Pick your disc image, then press Install.";
        status.MaximumSize = new Size(680, 0);
        body.Controls.Add(status, 0, row); body.SetColumnSpan(status, 3); row++;

        Style(detailsCheck, "Show details");
        detailsCheck.ForeColor = Theme.Mist;
        detailsCheck.CheckedChanged += (s, e) => { log.Visible = detailsCheck.Checked; if (log.Visible && Height < 820) Height = 820; };
        body.Controls.Add(detailsCheck, 0, row); body.SetColumnSpan(detailsCheck, 3); row++;

        log.Multiline = true; log.ReadOnly = true; log.ScrollBars = ScrollBars.Both; log.WordWrap = false;
        log.Font = new Font("Consolas", 8.5f); log.Dock = DockStyle.Fill; log.Visible = false; log.MinimumSize = new Size(0, 120);
        log.BackColor = Theme.Deep; log.ForeColor = Theme.Mist; log.BorderStyle = BorderStyle.None;
        body.RowStyles.Clear();
        for (int i = 0; i < row; i++) body.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        body.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        body.Controls.Add(log, 0, row); body.SetColumnSpan(log, 3);

        // Footer: small ghost buttons on the left, the main actions on the right.
        var left = new FlowLayoutPanel { Dock = DockStyle.Left, AutoSize = true, WrapContents = false, BackColor = Theme.Deep };
        var right = new FlowLayoutPanel { Dock = DockStyle.Right, AutoSize = true, WrapContents = false, FlowDirection = FlowDirection.RightToLeft, BackColor = Theme.Deep };
        foreach (var b in new[] { savesBtn, logsBtn, folderBtn }) { b.Kind = FlatButton.Style.Ghost; b.Size = new Size(84, 40); b.Margin = new Padding(0, 2, 8, 0); left.Controls.Add(b); }
        savesBtn.Text = "Saves"; savesBtn.Click += (s, e) => OpenSub("userdata");
        logsBtn.Text = "Logs"; logsBtn.Click += (s, e) => OpenSub(Path.Combine("src", "logs"));
        folderBtn.Text = "Folder"; folderBtn.Click += (s, e) => { if (Directory.Exists(dirBox.Text)) Process.Start("explorer.exe", Quote(dirBox.Text)); };
        playBtn.Kind = FlatButton.Style.Accent; playBtn.Size = new Size(170, 44); playBtn.Margin = new Padding(12, 0, 0, 0);
        playBtn.Text = "PLAY"; playBtn.Click += (s, e) => Play();
        installBtn.Kind = FlatButton.Style.Primary; installBtn.Size = new Size(170, 44);
        installBtn.Text = "INSTALL"; installBtn.Click += (s, e) => { if (proc != null) Cancel(); else Install(); };
        right.Controls.Add(playBtn); right.Controls.Add(installBtn);
        footer.Controls.Add(left); footer.Controls.Add(right);

        LoadSettings();
        Shown += (s, e) => { isoBox.SelectionStart = isoBox.TextLength; isoBox.SelectionLength = 0; (IsBuilt(InstallDir) ? playBtn : installBtn).Focus(); };
        dirBox.TextChanged += (s, e) => RefreshState();
        RefreshState();
        FormClosing += OnClosing;
    }

    protected override void OnHandleCreated(EventArgs e)
    {
        base.OnHandleCreated(e);
        // Dark title bar on Windows 10 20H1+ and 11 (attribute 20; 19 on older 10 builds). Harmless where unsupported.
        int on = 1;
        try { if (DwmSetWindowAttribute(Handle, 20, ref on, 4) != 0) DwmSetWindowAttribute(Handle, 19, ref on, 4); } catch { }
    }

    static void Caption(TableLayoutPanel t, int row, string text)
    {
        var l = new Label { Text = text, AutoSize = true, ForeColor = Theme.Ice, Font = new Font("Segoe UI Semibold", 8.5f), Margin = new Padding(0, 10, 0, 3) };
        t.Controls.Add(l, 0, row); t.SetColumnSpan(l, 3);
    }

    static void PathRow(TableLayoutPanel t, int row, TextBox box, Action onBrowse)
    {
        box.Dock = DockStyle.Fill; box.Margin = new Padding(0, 0, 8, 0);
        box.BackColor = Theme.Field; box.ForeColor = Theme.Snow; box.BorderStyle = BorderStyle.FixedSingle;
        box.Font = new Font("Segoe UI", 10.5f);
        t.Controls.Add(box, 0, row); t.SetColumnSpan(box, 2);
        var b = new FlatButton { Text = "Browse", Kind = FlatButton.Style.Ghost, Size = new Size(96, 30), Margin = new Padding(0) };
        b.Click += (s, e) => onBrowse();
        t.Controls.Add(b, 2, row);
    }

    static void Style(CheckBox c, string text)
    {
        c.Text = text; c.AutoSize = true; c.ForeColor = Theme.Snow; c.FlatStyle = FlatStyle.Flat;
        c.FlatAppearance.BorderColor = Theme.Ice; c.FlatAppearance.CheckedBackColor = Theme.Field;
        c.BackColor = Theme.Night;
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
        else dirBox.Text = Path.Combine(ExeDir, "SWS Recomp");
        if (kv.TryGetValue("iso", out v) && File.Exists(v)) isoBox.Text = v;
        else isoBox.Text = FindIso() ?? "";
        if (kv.TryGetValue("picture", out v) && v == "fast") pictureBox.SelectedIndex = 1;
        if (kv.TryGetValue("tools", out v) && v == "1") toolsCheck.Checked = true;
        if (kv.TryGetValue("mnk", out v) && v == "1") mnkCheck.Checked = true;
    }

    void SaveSettings()
    {
        try {
            Directory.CreateDirectory(Path.GetDirectoryName(settingsFile));
            File.WriteAllLines(settingsFile, new[] { "dir=" + dirBox.Text.Trim(), "iso=" + isoBox.Text.Trim(),
                "picture=" + Preset, "tools=" + (toolsCheck.Checked ? "1" : "0"), "mnk=" + (mnkCheck.Checked ? "1" : "0") });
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

    string Preset { get { return pictureBox.SelectedIndex == 1 ? "fast" : "sharp"; } }
    string InstallDir { get { return dirBox.Text.Trim().TrimEnd('\\', '/'); } }
    bool IsBuilt(string dir) { return File.Exists(Path.Combine(dir, "sws_ready.txt")) && File.Exists(Path.Combine(dir, "Play.cmd")); }

    void RefreshState()
    {
        bool built = InstallDir.Length > 0 && IsBuilt(InstallDir);
        playBtn.Enabled = built && proc == null;
        savesBtn.Enabled = InstallDir.Length > 0 && Directory.Exists(Path.Combine(InstallDir, "userdata"));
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
        if (!toolsCheck.Checked)
        {
            var r = MessageBox.Show(this,
                "Should setup install Microsoft's C++ build tools and LLVM if this PC doesn't have them?\n\n" +
                "They are free but needed to build the game. Choosing Yes accepts the Visual Studio licence terms (" + VsLicenseUrl + ").\n\n" +
                "Choose No only if you have installed Visual Studio 2022 Build Tools (C++) and LLVM 20+ yourself.",
                AppTitle, MessageBoxButtons.YesNoCancel, MessageBoxIcon.Question);
            if (r == DialogResult.Cancel) return;
            toolsCheck.Checked = r == DialogResult.Yes;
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
                    e.ExtractToFile(target, true);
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
            if (MessageBox.Show(this, "The game is built. Play now?", AppTitle, MessageBoxButtons.YesNo, MessageBoxIcon.Information) == DialogResult.Yes) Play();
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
        args.Append(" -Scale ").Append(Preset == "fast" ? "1" : "2").Append(" -NoXmaDiag");
        args.Append(" -UserData ").Append(Quote(Path.Combine(dir, "userdata")));
        if (mnkCheck.Checked) args.Append(" -Mnk");
        try {
            Process.Start(new ProcessStartInfo("powershell.exe", args.ToString()) {
                UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Path.Combine(dir, "src") });
            return null;
        } catch (Exception e) { return "The game could not be started: " + e.Message; }
    }

    // Problems that stop the game from running on this PC at all, found before a long build.
    [DllImport("kernel32.dll")] static extern bool IsProcessorFeaturePresent(int feature);
    const int PF_AVX2_INSTRUCTIONS_AVAILABLE = 40;

    static string PcProblem()
    {
        if (!Environment.Is64BitOperatingSystem) return "This game needs 64-bit Windows 10 or 11.";
        var v = Environment.OSVersion.Version;
        if (v.Major < 10) return "This game needs Windows 10 or 11.";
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
        playBtn.Enabled = !busy && IsBuilt(InstallDir);
        foreach (Control c in new Control[] { isoBox, dirBox, toolsCheck, pictureBox, mnkCheck }) c.Enabled = !busy;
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


// ---------- look ----------
static class Theme
{
    public static readonly Color Night = Color.FromArgb(12, 22, 38);     // window
    public static readonly Color Deep  = Color.FromArgb(7, 14, 26);      // footer, log
    public static readonly Color Field = Color.FromArgb(22, 38, 62);     // text boxes
    public static readonly Color Snow  = Color.FromArgb(240, 246, 255);
    public static readonly Color Mist  = Color.FromArgb(150, 172, 200);
    public static readonly Color Ice   = Color.FromArgb(96, 196, 255);
    public static readonly Color Glacier = Color.FromArgb(38, 120, 220);
    public static readonly Color Flame = Color.FromArgb(255, 112, 32);   // Play
    public static readonly Color Ember = Color.FromArgb(232, 72, 24);

    public static GraphicsPath Round(RectangleF r, float rad)
    {
        var p = new GraphicsPath();
        float d = rad * 2;
        p.AddArc(r.X, r.Y, d, d, 180, 90);
        p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
        p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
        p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
        p.CloseFigure();
        return p;
    }
}

// Flat rounded button: Accent (orange, Play), Primary (ice blue), Ghost (outline). Dims when disabled.
class FlatButton : Button
{
    public enum Style { Primary, Accent, Ghost }
    public Style Kind = Style.Primary;
    bool hover, down;

    public FlatButton()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
        FlatStyle = FlatStyle.Flat; FlatAppearance.BorderSize = 0;
        Cursor = Cursors.Hand;
        Font = new Font("Segoe UI Semibold", 10f);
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
        g.Clear(Parent != null ? Parent.BackColor : Theme.Night);
        var r = new RectangleF(0.5f, 0.5f, Width - 1.5f, Height - 1.5f);
        using (var path = Theme.Round(r, Math.Min(10f, Height / 2f - 1)))
        {
            Color a, b, text;
            if (Kind == Style.Accent) { a = Theme.Flame; b = Theme.Ember; text = Color.White; }
            else if (Kind == Style.Primary) { a = Theme.Ice; b = Theme.Glacier; text = Color.White; }
            else { a = b = Color.FromArgb(hover ? 40 : 0, Theme.Ice); text = Theme.Snow; }
            if (!Enabled) { a = Blend(a, Theme.Night, 0.7f); b = Blend(b, Theme.Night, 0.7f); text = Blend(text, Theme.Night, 0.55f); }
            else if (down) { a = Blend(a, Color.Black, 0.15f); b = Blend(b, Color.Black, 0.15f); }
            else if (hover && Kind != Style.Ghost) { a = Blend(a, Color.White, 0.15f); b = Blend(b, Color.White, 0.1f); }
            using (var br = new LinearGradientBrush(new RectangleF(0, 0, Width, Height + 1), a, b, LinearGradientMode.Vertical)) g.FillPath(br, path);
            if (Kind == Style.Ghost)
                using (var pen = new Pen(Enabled ? Color.FromArgb(hover ? 220 : 120, Theme.Ice) : Color.FromArgb(50, Theme.Ice), 1.2f)) g.DrawPath(pen, path);
            else if (Enabled && Kind == Style.Accent)
                using (var glow = new Pen(Color.FromArgb(90, 255, 200, 150), 1f)) g.DrawPath(glow, path);
            TextRenderer.DrawText(g, Text, Font, Rectangle.Round(r), text,
                TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis);
        }
        if (Focused && ShowFocusCues)
            using (var pen = new Pen(Color.FromArgb(160, Theme.Snow)) { DashStyle = DashStyle.Dot })
                g.DrawRectangle(pen, 3, 3, Width - 7, Height - 7);
    }

    static Color Blend(Color c, Color to, float t)
    {
        return Color.FromArgb(c.A, (int)(c.R + (to.R - c.R) * t), (int)(c.G + (to.G - c.G) * t), (int)(c.B + (to.B - c.B) * t));
    }
}

// Rounded progress track with an ice-to-orange fill (0..1000).
class SnowProgress : Control
{
    int value;
    public int Maximum = 1000;
    public int Value { get { return value; } set { this.value = Math.Max(0, Math.Min(Maximum, value)); Invalidate(); } }

    public SnowProgress()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.Clear(Parent != null ? Parent.BackColor : Theme.Night);
        var track = new RectangleF(0.5f, 0.5f, Width - 1.5f, Height - 1.5f);
        float rad = track.Height / 2f;
        using (var p = Theme.Round(track, rad)) using (var b = new SolidBrush(Theme.Field)) g.FillPath(b, p);
        float w = track.Width * value / Maximum;
        if (w < 1) return;
        var fill = new RectangleF(track.X, track.Y, Math.Max(w, track.Height), track.Height);
        using (var p = Theme.Round(fill, rad))
        using (var b = new LinearGradientBrush(new RectangleF(0, 0, Width, Height), Theme.Ice, Theme.Flame, LinearGradientMode.Horizontal))
        {
            g.FillPath(b, p);
            using (var shine = new SolidBrush(Color.FromArgb(60, Color.White)))
                g.FillRectangle(shine, fill.X + rad, fill.Y + 2, Math.Max(0, fill.Width - 2 * rad), fill.Height / 3f);
        }
    }
}

// The banner: night sky, two ridges of snowy peaks, falling snow and the title. Drawn in code (no game artwork).
class HeaderBanner : Control
{
    readonly PointF[] flakes;

    public HeaderBanner()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
        var rnd = new Random(7);
        flakes = new PointF[90];
        for (int i = 0; i < flakes.Length; i++) flakes[i] = new PointF((float)rnd.NextDouble(), (float)rnd.NextDouble());
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        float W = Width, H = Height;
        using (var sky = new LinearGradientBrush(new RectangleF(0, 0, W, H + 1), Color.FromArgb(10, 30, 70), Color.FromArgb(40, 110, 190), LinearGradientMode.Vertical))
            g.FillRectangle(sky, 0, 0, W, H);
        // Back ridge
        Ridge(g, W, H, new[] { 0f, .62f, .10f, .40f, .22f, .55f, .36f, .28f, .50f, .48f, .63f, .22f, .78f, .46f, .90f, .34f, 1f, .52f },
              Color.FromArgb(70, 120, 180), Color.FromArgb(40, 80, 140), 0.0f);
        // Front ridge, with snow caps
        var front = new[] { 0f, .86f, .14f, .60f, .27f, .80f, .44f, .38f, .58f, .72f, .72f, .50f, .86f, .78f, 1f, .64f };
        Ridge(g, W, H, front, Color.FromArgb(225, 236, 250), Color.FromArgb(150, 180, 215), 0.0f);
        // Snow
        using (var b = new SolidBrush(Color.FromArgb(200, 255, 255, 255)))
            for (int i = 0; i < flakes.Length; i++)
            {
                float s = 1.2f + (i % 3);
                g.FillEllipse(b, flakes[i].X * W, flakes[i].Y * H * 0.75f, s, s);
            }
        // A board's carve line across the slope
        using (var pen = new Pen(Color.FromArgb(150, 255, 140, 60), 3f) { StartCap = LineCap.Round, EndCap = LineCap.Round })
            g.DrawBezier(pen, W * .50f, H * .98f, W * .58f, H * .80f, W * .66f, H * .92f, W * .74f, H * .70f);
        // Title
        using (var shadow = new SolidBrush(Color.FromArgb(120, 0, 10, 30)))
        using (var white = new SolidBrush(Color.White))
        using (var f1 = new Font("Segoe UI Black", 24f, FontStyle.Italic))
        using (var f2 = new Font("Segoe UI Semibold", 9.5f))
        {
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
            g.DrawString("SHAUN WHITE", f1, shadow, 30, 20);
            g.DrawString("SHAUN WHITE", f1, white, 28, 18);
            float y2 = 18 + f1.GetHeight(g) * 0.92f, y3 = y2 + f1.GetHeight(g) + 4;
            g.DrawString("SNOWBOARDING", f1, shadow, 30, y2 + 2);
            g.DrawString("SNOWBOARDING", f1, white, 28, y2);
            using (var tag = new SolidBrush(Color.FromArgb(255, 120, 40)))
                g.FillRectangle(tag, 32, y3, 4, f2.GetHeight(g));
            using (var sub = new SolidBrush(Color.FromArgb(225, 240, 250)))
                g.DrawString("PC RECOMP   |   RETAIL + TARGET LIMITED EDITION", f2, sub, 42, y3);
        }
    }

    static void Ridge(Graphics g, float W, float H, float[] xy, Color top, Color bottom, float lift)
    {
        var pts = new List<PointF> { new PointF(0, H) };
        for (int i = 0; i < xy.Length; i += 2) pts.Add(new PointF(xy[i] * W, (xy[i + 1] - lift) * H));
        pts.Add(new PointF(W, H));
        using (var path = new GraphicsPath())
        {
            path.AddPolygon(pts.ToArray());
            using (var b = new LinearGradientBrush(new RectangleF(0, H * 0.2f, W, H * 0.8f + 1), top, bottom, LinearGradientMode.Vertical)) g.FillPath(b, path);
        }
    }
}
