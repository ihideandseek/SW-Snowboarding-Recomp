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
    readonly Button savesBtn = new Button();
    readonly Button logsBtn = new Button();
    readonly ComboBox pictureBox = new ComboBox();
    readonly ProgressBar bar = new ProgressBar();
    readonly Label status = new Label();
    readonly CheckBox detailsCheck = new CheckBox();
    readonly TextBox log = new TextBox();
    readonly Button installBtn = new Button();
    readonly Button playBtn = new Button();
    readonly Button folderBtn = new Button();

    Process proc;
    bool cancelled;
    string lastError;
    readonly string settingsFile = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "SWSBR", "setup.ini");

    public SetupForm()
    {
        Text = AppTitle;
        Font = new Font("Segoe UI", 9f);
        AutoScaleMode = AutoScaleMode.Dpi;
        StartPosition = FormStartPosition.CenterScreen;
        MinimumSize = new Size(620, 420);
        Size = new Size(680, 470);
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

        var root = new TableLayoutPanel { Dock = DockStyle.Fill, Padding = new Padding(16), ColumnCount = 3 };
        root.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        root.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        root.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        Controls.Add(root);

        var title = new Label { Text = "Shaun White Snowboarding", AutoSize = true, Font = new Font("Segoe UI", 15f, FontStyle.Bold), Margin = new Padding(0, 0, 0, 2) };
        var sub = new Label {
            Text = "Builds the game on this PC from your own Xbox 360 disc image (retail or Target Limited Edition, no title update). " +
                   "The first build takes 10-40 minutes and needs an internet connection and about 15 GB free (25 GB if the build tools are new).",
            AutoSize = true, MaximumSize = new Size(620, 0), ForeColor = SystemColors.GrayText, Margin = new Padding(0, 0, 0, 12) };
        root.Controls.Add(title, 0, 0); root.SetColumnSpan(title, 3);
        root.Controls.Add(sub, 0, 1); root.SetColumnSpan(sub, 3);

        AddRow(root, 2, "Disc image (.iso):", isoBox, "Browse...", BrowseIso);
        AddRow(root, 3, "Install folder:", dirBox, "Browse...", BrowseDir);

        root.Controls.Add(new Label { Text = "Picture:", AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(0, 6, 8, 6) }, 0, 4);
        pictureBox.DropDownStyle = ComboBoxStyle.DropDownList;
        pictureBox.Items.AddRange(new object[] { "Sharp - 1440p + FXAA (recommended)", "Fast - 720p, for slower graphics cards" });
        pictureBox.SelectedIndex = 0;
        pictureBox.Width = 300;
        pictureBox.Anchor = AnchorStyles.Left;
        root.Controls.Add(pictureBox, 1, 4);
        mnkCheck.Text = "Keyboard and mouse as the controller";
        mnkCheck.AutoSize = true; mnkCheck.Anchor = AnchorStyles.Left;
        root.Controls.Add(mnkCheck, 2, 4);

        toolsCheck.Text = "Install Microsoft's C++ build tools and LLVM if they are missing (one administrator prompt)";
        toolsCheck.AutoSize = true; toolsCheck.Margin = new Padding(0, 10, 0, 0);
        root.Controls.Add(toolsCheck, 0, 5); root.SetColumnSpan(toolsCheck, 3);
        var lic = new LinkLabel { Text = "Ticking this accepts the Visual Studio licence terms.", AutoSize = true, Margin = new Padding(18, 0, 0, 4) };
        lic.LinkArea = new LinkArea(lic.Text.IndexOf("Visual"), "Visual Studio licence terms".Length);
        lic.LinkClicked += (s, e) => OpenUrl(VsLicenseUrl);
        root.Controls.Add(lic, 0, 6); root.SetColumnSpan(lic, 3);
        shortcutCheck.Text = "Create a desktop shortcut to play";
        shortcutCheck.Checked = true; shortcutCheck.AutoSize = true;
        root.Controls.Add(shortcutCheck, 0, 7); root.SetColumnSpan(shortcutCheck, 3);

        bar.Dock = DockStyle.Fill; bar.Maximum = 1000; bar.Margin = new Padding(0, 14, 0, 4); bar.Height = 22;
        root.Controls.Add(bar, 0, 8); root.SetColumnSpan(bar, 3);
        status.AutoSize = true; status.Text = "Pick your disc image, then press Install.";
        status.MaximumSize = new Size(620, 0);
        root.Controls.Add(status, 0, 9); root.SetColumnSpan(status, 3);

        detailsCheck.Text = "Show details"; detailsCheck.AutoSize = true; detailsCheck.Margin = new Padding(0, 6, 0, 0);
        detailsCheck.CheckedChanged += (s, e) => { log.Visible = detailsCheck.Checked; if (log.Visible && Height < 640) Height = 640; };
        root.Controls.Add(detailsCheck, 0, 10); root.SetColumnSpan(detailsCheck, 3);

        log.Multiline = true; log.ReadOnly = true; log.ScrollBars = ScrollBars.Both; log.WordWrap = false;
        log.Font = new Font("Consolas", 8.5f); log.Dock = DockStyle.Fill; log.Visible = false; log.MinimumSize = new Size(0, 120);
        root.RowStyles.Clear();
        for (int i = 0; i < 11; i++) root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        root.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        root.Controls.Add(log, 0, 11); root.SetColumnSpan(log, 3);

        var buttons = new FlowLayoutPanel { FlowDirection = FlowDirection.RightToLeft, Dock = DockStyle.Fill, AutoSize = true, Margin = new Padding(0, 10, 0, 0) };
        foreach (var b in new[] { playBtn, installBtn, folderBtn, savesBtn, logsBtn }) { b.AutoSize = true; b.MinimumSize = new Size(110, 32); b.Padding = new Padding(8, 0, 8, 0); }
        playBtn.Text = "Play"; playBtn.Click += (s, e) => Play();
        installBtn.Text = "Install"; installBtn.Click += (s, e) => { if (proc != null) Cancel(); else Install(); };
        folderBtn.Text = "Open folder"; folderBtn.Click += (s, e) => { if (Directory.Exists(dirBox.Text)) Process.Start("explorer.exe", Quote(dirBox.Text)); };
        savesBtn.Text = "Saves"; savesBtn.Click += (s, e) => OpenSub("userdata");
        logsBtn.Text = "Logs"; logsBtn.Click += (s, e) => OpenSub(Path.Combine("src", "logs"));
        buttons.Controls.Add(playBtn); buttons.Controls.Add(installBtn); buttons.Controls.Add(folderBtn);
        buttons.Controls.Add(logsBtn); buttons.Controls.Add(savesBtn);
        root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        root.Controls.Add(buttons, 0, 12); root.SetColumnSpan(buttons, 3);
        AcceptButton = installBtn;

        LoadSettings();
        dirBox.TextChanged += (s, e) => RefreshState();
        RefreshState();
        FormClosing += OnClosing;
    }

    static void AddRow(TableLayoutPanel t, int row, string label, TextBox box, string btnText, Action onClick)
    {
        t.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(0, 6, 8, 6) }, 0, row);
        box.Dock = DockStyle.Fill; box.Margin = new Padding(0, 3, 6, 3);
        t.Controls.Add(box, 1, row);
        var b = new Button { Text = btnText, AutoSize = true };
        b.Click += (s, e) => onClick();
        t.Controls.Add(b, 2, row);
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
        if (proc == null) installBtn.Text = built ? "Rebuild / update" : "Install";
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
        if (!File.Exists(run)) return "The game's files are incomplete (src\\tools\\run.ps1 is missing). Press Rebuild / update.";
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
        installBtn.Text = busy ? "Cancel" : (IsBuilt(InstallDir) ? "Rebuild / update" : "Install");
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
