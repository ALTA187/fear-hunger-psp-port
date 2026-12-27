// Fear & Hunger PSP Converter: a window around tools/convert_fh.py.
// The converter script and the PSP engine are embedded; no game data is.
// Needs Python 3.8+ with Pillow on the PC.  Built by build_app.ps1.
using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Windows.Forms;

[assembly: AssemblyTitle("Fear & Hunger PSP Converter (unofficial)")]
[assembly: AssemblyVersion("1.0.0.0")]

class MainForm : Form
{
    [System.Runtime.InteropServices.DllImport("user32.dll")]
    static extern bool SetProcessDPIAware();

    // What convert_fh.py prints at the end of each part, in order.
    static readonly string[] Steps = { "maps:", "common events:", "battle:", "images:", "animations:", "audio:" };
    static readonly string[] Doing = { "Converting maps...", "Converting events...", "Converting the battle data...",
        "Converting pictures...", "Converting animations...", "Copying sound and font...", "Finishing..." };

    TextBox game = new TextBox(), dest = new TextBox(), log = new TextBox();
    Button pickGame = new Button(), pickDest = new Button(), start = new Button(), open = new Button();
    ProgressBar bar = new ProgressBar();
    Label status = new Label();
    volatile Process running;
    volatile bool cancelled;
    string autoShot;          // --auto: convert at once, save a picture of the window, exit
    int exitCode = 1;

    MainForm()
    {
        SuspendLayout();
        Text = "Fear & Hunger PSP Converter (unofficial)";
        Font = new Font("Segoe UI", 9.5f);
        AutoScaleDimensions = new SizeF(96, 96);
        AutoScaleMode = AutoScaleMode.Dpi;
        ClientSize = new Size(640, 452);
        StartPosition = FormStartPosition.CenterScreen;
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch (ArgumentException) { }

        AddLabel("1. Your Fear && Hunger 1.4.1 folder (only read, never changed)", 14);
        Place(game, 16, 38, 504, 26); Place(pickGame, 530, 37, 94, 28); pickGame.Text = "Browse...";
        AddLabel("2. Where to put the PSP version (a FEARHUNGER folder is made there)", 78);
        Place(dest, 16, 102, 504, 26); Place(pickDest, 530, 101, 94, 28); pickDest.Text = "Browse...";
        Place(start, 16, 146, 150, 36); start.Text = "Convert";
        Place(open, 176, 146, 150, 36); open.Text = "Open result"; open.Enabled = false;
        Place(bar, 16, 196, 608, 18); bar.Maximum = Steps.Length + 1;
        Place(status, 16, 220, 608, 22); status.Text = "Choose your game folder, then press Convert.";
        Place(log, 16, 246, 608, 190);
        log.Multiline = true; log.ReadOnly = true; log.ScrollBars = ScrollBars.Vertical; log.BackColor = Color.White;
        game.Anchor = dest.Anchor = bar.Anchor = status.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
        pickGame.Anchor = pickDest.Anchor = AnchorStyles.Top | AnchorStyles.Right;
        log.Anchor = AnchorStyles.Top | AnchorStyles.Bottom | AnchorStyles.Left | AnchorStyles.Right;
        ResumeLayout(true);
        MinimumSize = Size;

        pickGame.Click += delegate { Pick(game, "Choose the Fear & Hunger folder (the one with Game.exe or www)"); };
        pickDest.Click += delegate { Pick(dest, "Choose where the FEARHUNGER folder should be made"); };
        start.Click += delegate { if (running != null) Cancel(); else Begin(); };
        open.Click += delegate { Process.Start("explorer.exe", "\"" + Result() + "\""); };
        FormClosing += delegate(object s, FormClosingEventArgs e)
        {
            if (running == null) return;
            if (MessageBox.Show(this, "The conversion is still running. Stop it and close?", Text,
                MessageBoxButtons.YesNo, MessageBoxIcon.Question) == DialogResult.Yes) Cancel(); else e.Cancel = true;
        };

        dest.Text = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
        // Started from inside the game's folder: find it without asking.
        for (DirectoryInfo d = new DirectoryInfo(Application.StartupPath); d != null; d = d.Parent)
            if (FindWww(d.FullName) != null) { game.Text = d.FullName; break; }
    }

    void Place(Control c, int x, int y, int w, int h) { c.SetBounds(x, y, w, h); Controls.Add(c); }
    void AddLabel(string t, int y) { Label l = new Label(); l.Text = t; l.AutoSize = true; l.Location = new Point(13, y); Controls.Add(l); }
    string Result() { return Path.Combine(dest.Text.Trim(), "FEARHUNGER"); }

    void Pick(TextBox box, string text)
    {
        using (FolderBrowserDialog d = new FolderBrowserDialog())
        {
            d.Description = text;
            if (Directory.Exists(box.Text)) d.SelectedPath = box.Text;
            if (d.ShowDialog(this) == DialogResult.OK) box.Text = d.SelectedPath;
        }
    }

    static string FindWww(string dir)
    {
        if (dir == "") return null;
        foreach (string d in new[] { dir, Path.Combine(dir, "www") })
            if (File.Exists(Path.Combine(d, "data", "System.json"))) return Path.GetFullPath(d).TrimEnd('\\');
        return null;
    }

    static string Check(string www, string outDir)
    {
        if (www == null) return "Not an RPG Maker MV game folder: www\\data\\System.json was not found.";
        string sys = File.ReadAllText(Path.Combine(www, "data", "System.json"), Encoding.UTF8);
        Match m = Regex.Match(sys, "\"gameTitle\"\\s*:\\s*\"([^\"]*)\"");
        if (!m.Success || m.Groups[1].Value.IndexOf("hunger", StringComparison.OrdinalIgnoreCase) < 0)
            return "Only Fear & Hunger 1.4.1 is supported. This game is: " + (m.Success ? m.Groups[1].Value : "unknown");
        if (Regex.IsMatch(sys, "\"hasEncrypted(Images|Audio)\"\\s*:\\s*true"))
            return "The pictures or sounds of this copy are encrypted and cannot be converted.";
        if ((outDir + "\\").StartsWith(www + "\\", StringComparison.OrdinalIgnoreCase)) return "Choose a place outside the game's www folder.";
        if (new DriveInfo(Path.GetPathRoot(outDir)).AvailableFreeSpace < 500L * 1024 * 1024) return "At least 500 MB of free space is needed there.";
        return null;
    }

    void Begin()
    {
        string www, outDir;
        log.Clear(); bar.Value = 0; cancelled = false;
        try
        {
            www = FindWww(game.Text.Trim());
            if (dest.Text.Trim() == "" || !Directory.Exists(dest.Text.Trim())) throw new IOException("Choose an existing folder for the PSP version.");
            outDir = Path.GetFullPath(Result());
            string bad = Check(www, outDir);
            if (bad != null) throw new IOException(bad);
        }
        catch (Exception e) { Finish(false, e.Message); return; }
        SetBusy(true);
        status.ForeColor = SystemColors.ControlText;
        status.Text = "Looking for Python...";
        Thread t = new Thread(delegate() { Work(www, outDir); });
        t.IsBackground = true; t.Start();
    }

    void SetBusy(bool on)
    {
        game.Enabled = dest.Enabled = pickGame.Enabled = pickDest.Enabled = !on;
        start.Text = on ? "Cancel" : "Convert"; start.Enabled = !on;
        open.Enabled = false;
    }

    static ProcessStartInfo Info(string exe, string args)
    {
        ProcessStartInfo i = new ProcessStartInfo(exe, args);
        i.UseShellExecute = false; i.CreateNoWindow = true;
        i.RedirectStandardOutput = i.RedirectStandardError = true;
        i.StandardOutputEncoding = i.StandardErrorEncoding = Encoding.UTF8;
        return i;
    }

    // The first Python 3.8+ that has Pillow, as "exe|arguments"; "" = only Python without Pillow; null = none.
    static string FindPython()
    {
        string found = null;
        foreach (string c in new[] { "python|", "py|-3", "py|-3.14", "py|-3.13", "py|-3.12", "py|-3.11", "py|-3.10", "py|-3.9", "py|-3.8" })
        {
            string[] p = c.Split('|');
            try
            {
                using (Process q = Process.Start(Info(p[0], p[1] + " -c \"import sys; print('PY3' if sys.version_info >= (3, 8) else 'OLD', flush=True); import PIL.Image; print('PIL')\"")))
                {
                    q.ErrorDataReceived += delegate { };
                    q.BeginErrorReadLine();
                    string s = q.StandardOutput.ReadToEnd();
                    q.WaitForExit();
                    if (!s.Contains("PY3")) continue;
                    if (s.Contains("PIL")) return c;
                    found = "";
                }
            }
            catch (System.ComponentModel.Win32Exception) { }
        }
        return found;
    }

    static void Unpack(string name, string path)
    {
        using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream(name))
        using (FileStream f = File.Create(path)) s.CopyTo(f);
    }

    void Work(string www, string outDir)
    {
        string tmp = Path.Combine(Path.GetTempPath(), "FHConverter_" + Guid.NewGuid().ToString("N"));
        string error = null;
        try
        {
            string py = FindPython();
            if (py == null) throw new IOException("Python was not found. Install Python 3.10 or newer from python.org and try again.");
            if (py == "") throw new IOException("Python has no Pillow. Run this in a terminal: python -m pip install Pillow");
            Directory.CreateDirectory(tmp);
            Directory.CreateDirectory(outDir);
            string script = Path.Combine(tmp, "convert_fh.py");
            Unpack("convert_fh.py", script);
            string[] p = py.Split('|');
            int step = 0;
            using (Process q = new Process())
            {
                q.StartInfo = Info(p[0], p[1] + " -B -u -X utf8 \"" + script + "\" \"" + www + "\" \"" + outDir + "\"");
                DataReceivedEventHandler line = delegate(object s, DataReceivedEventArgs e)
                {
                    if (e.Data == null) return;
                    Ui(delegate
                    {
                        log.AppendText(e.Data + "\r\n");
                        if (step >= Steps.Length || !e.Data.StartsWith(Steps[step])) return;
                        bar.Value = ++step;
                        if (!cancelled) status.Text = Doing[step];
                    });
                };
                q.OutputDataReceived += line; q.ErrorDataReceived += line;
                q.Start();
                running = q;
                Ui(delegate { status.Text = Doing[0]; start.Enabled = true; });
                q.BeginOutputReadLine(); q.BeginErrorReadLine();
                q.WaitForExit();
                running = null;
                if (cancelled) throw new IOException("Stopped. The PSP version is not complete; press Convert to start again.");
                if (q.ExitCode != 0) throw new IOException("The conversion failed. The lines below say why.");
            }
            // Last, so an unfinished folder never looks ready to play.
            Unpack("crash.prx", Path.Combine(outDir, "crash.prx"));
            Unpack("EBOOT.PBP", Path.Combine(outDir, "EBOOT.PBP"));
        }
        catch (Exception e) { error = e.Message; }
        running = null;
        try { if (Directory.Exists(tmp)) Directory.Delete(tmp, true); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        Ui(delegate { Finish(error == null, error ?? "Done. Copy the FEARHUNGER folder to PSP\\GAME on the memory stick."); });
    }

    void Ui(MethodInvoker f) { try { Invoke(f); } catch (InvalidOperationException) { } }

    void Cancel()
    {
        Process q = running;
        if (q == null) return;
        cancelled = true; start.Enabled = false; status.Text = "Stopping...";
        // The script has helper processes: stop the whole tree.
        try { Process.Start(Info("taskkill", "/T /F /PID " + q.Id)); } catch (InvalidOperationException) { }
    }

    void Finish(bool ok, string text)
    {
        SetBusy(false);
        start.Enabled = true;
        status.Text = text.Replace("&", "&&");
        status.ForeColor = ok ? Color.DarkGreen : Color.Firebrick;
        if (ok) { bar.Value = bar.Maximum; open.Enabled = true; }
        log.AppendText(text + "\r\n");
        if (autoShot == null) return;
        Refresh();
        using (Bitmap b = new Bitmap(Width, Height)) { DrawToBitmap(b, new Rectangle(0, 0, Width, Height)); b.Save(autoShot); }
        exitCode = ok ? 0 : 1;
        Close();
    }

    [STAThread]
    static int Main(string[] a)
    {
        SetProcessDPIAware();
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        MainForm f = new MainForm();
        if (a.Length >= 4 && a[0] == "--auto")
        {
            f.game.Text = a[1]; f.dest.Text = a[2]; f.autoShot = Path.GetFullPath(a[3]);
            f.Shown += delegate { f.Begin(); };
            if (a.Length == 5)      // seconds until Cancel is pressed
            {
                System.Windows.Forms.Timer t = new System.Windows.Forms.Timer();
                t.Interval = 1000 * int.Parse(a[4]);
                t.Tick += delegate { t.Stop(); f.Cancel(); };
                t.Start();
            }
        }
        Application.Run(f);
        return f.exitCode;
    }
}
