// SPDX-License-Identifier: AGPL-3.0-only
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Security.Principal;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using System.Windows.Forms;

[assembly: AssemblyTitle("SPARC DSP 설치")]
[assembly: AssemblyProduct("SPARC DSP")]

internal sealed class Payload
{
    internal const string App = "SPARC DSP.exe";
    internal const string Trial = "Virtual AVR Test/";
    const string Manifest = "SHA256SUMS";
    const string Marker = ".sparc-setup-v1";
    static readonly string[] Driver = { "SPARCACX.sys", "SPARCACX.inf", "SPARCACX.cat",
                                         "SPARCACX-Test.cer", "TESTING.ko.md", "LICENSE.Microsoft" };
    // Only the exact shipped worker files of desktop-preview-20261221 may be
    // retired during an update. Never enumerate a user's Python environment.
    static readonly Dictionary<string,string> RetiredWorker = new Dictionary<string,string>(StringComparer.Ordinal)
    {
        { "mimo/setup.py", "7ed232e6e00ae2cb706b4589895db3aca8873955d0267804869bd248ee78ceea" },
        { "mimo/tools/lowband_mimo_generator/__init__.py", "c7267a84761a4664de16b320bbecc64dca7de15eb5a8de962705fb39a528892b" },
        { "mimo/tools/lowband_mimo_generator/app_worker.py", "1ac9bee40d800167c8c6affffb5e8c9cb81d97095d37300c58b0bb4baaea134b" },
        { "mimo/tools/lowband_mimo_generator/diagnostics.py", "476823fa7d80b04663a986eb8834d03546292b9be11816bff4facf5d09a931cd" },
        { "mimo/tools/lowband_mimo_generator/dsp.py", "1d0215f505fd965dfcb8c08813424912f886fd53f8c4686635978362302d999e" },
        { "mimo/tools/lowband_mimo_generator/generator.py", "f9eefb8a47f83000c397001095a570b8a1c8f2b7d6cb41ec764efceb0fc0452f" },
        { "mimo/tools/lowband_mimo_generator/measurement.py", "ed8d4fbb819c081c8444eb95a6b346e867f94ae0e175c8e71d0513b735c3da44" },
        { "mimo/tools/lowband_mimo_generator/native_artifact.py", "34055283f7a5a2d4840161b64dae4dd82d60a745a6048c13de49b7fa0a3622ae" },
        { "mimo/tools/lowband_mimo_generator/objectives.py", "ac5d2b24325a21220ba977dabfaa9255e437f1d17846d6f709ee586b669476d8" },
        { "mimo/tools/lowband_mimo_generator/optimizer.py", "f07455354cd0172131424ef24337d47f9682bad6ae15bc4dc8bf53ccf2db52e2" },
        { "mimo/tools/lowband_mimo_generator/peq.py", "e664c8e186f9cc162364beff60038e415e6d74553e1a7d15c4b2a63b916b025a" },
        { "mimo/tools/lowband_mimo_generator/poles.py", "6f5a4887524d95e18b888af5ad4a24ec9432a03166ae4caef152d117d1b93beb" },
    };
    readonly Dictionary<string,string> hashes = new Dictionary<string,string>(StringComparer.OrdinalIgnoreCase);
    readonly string plain, full;
    internal bool HasTrial { get { return plain != full; } }

    static ZipArchive Open()
    {
        return new ZipArchive(Assembly.GetExecutingAssembly().GetManifestResourceStream("SPARC.Payload"));
    }

    static ZipArchive TrialArchive()
    {
        var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("SPARC.Trial");
        return stream == null ? null : new ZipArchive(stream);
    }

    static void Check(bool ok)
    {
        if (!ok) throw new InvalidDataException("설치 파일을 검증할 수 없습니다. 공식 배포본을 다시 받아 주세요.");
    }

    static bool Optional(string name) { return name.StartsWith(Trial, StringComparison.Ordinal); }

    static void CheckPath(string name)
    {
        Check(name.Length > 0 && name.Length < 220 && !Path.IsPathRooted(name));
        foreach (string part in name.Split('/'))
            Check(part.Length != 0 && !part.EndsWith(".") && part.Trim() == part
                  && part.IndexOfAny(Path.GetInvalidFileNameChars()) < 0
                  && !Regex.IsMatch(part, @"^(CON|PRN|AUX|NUL|COM\d|LPT\d)(\.|$)", RegexOptions.IgnoreCase));
    }

    internal Payload()
    {
        using (var zip = Open())
        {
            Check(zip.Entries.Count <= 1024 && zip.Entries.Sum(e => e.Length) <= 512L * 1024 * 1024);
            var manifest = zip.GetEntry(Manifest);
            Check(manifest != null && manifest.Length <= 512 * 1024);
            using (var reader = new StreamReader(manifest.Open(), Encoding.UTF8))
                full = reader.ReadToEnd();
            var lines = new StringBuilder();
            foreach (var line in full.Split(new[] {'\n'}, StringSplitOptions.RemoveEmptyEntries))
            {
                Check(Regex.IsMatch(line, @"^[0-9a-f]{64}  .+$"));
                string path = line.Substring(66);
                CheckPath(path);
                Check(zip.GetEntry(path) != null && !String.Equals(path, Manifest, StringComparison.OrdinalIgnoreCase));
                Check(!path.StartsWith("Virtual AVR", StringComparison.OrdinalIgnoreCase)
                    || (Optional(path) && Driver.Contains(path.Substring(Trial.Length))));
                Check(path == App || !path.EndsWith(".exe", StringComparison.OrdinalIgnoreCase));
                hashes.Add(path, line.Substring(0, 64));
                if (!Optional(path)) lines.Append(line).Append('\n');
            }
            plain = lines.ToString();
            Check(hashes.Count + 1 == zip.Entries.Count && hashes.ContainsKey(App)
                  && hashes.ContainsKey("AizuEleWOF@48000.sofa") && hashes.ContainsKey("LICENSE"));
            // The portable ZIP stays byte-identical. Only the installer can
            // contain an additional, independently checked test-file resource.
            using (var extra = TrialArchive())
            {
                if (extra != null)
                {
                    Check(!HasTrial && extra.Entries.Count == Driver.Length + 1
                          && extra.Entries.Sum(e => e.Length) <= 16L * 1024 * 1024);
                    var sums = extra.GetEntry(Manifest);
                    Check(sums != null && sums.Length <= 4096);
                    string contents;
                    using (var reader = new StreamReader(sums.Open(), Encoding.UTF8))
                        contents = reader.ReadToEnd();
                    foreach (var line in contents.Split(new[] {'\n'}, StringSplitOptions.RemoveEmptyEntries))
                    {
                        Check(Regex.IsMatch(line, @"^[0-9a-f]{64}  .+$"));
                        string path = line.Substring(66);
                        Check(Optional(path) && Driver.Contains(path.Substring(Trial.Length))
                              && extra.GetEntry(path) != null);
                        hashes.Add(path, line.Substring(0, 64));
                    }
                    full = plain + contents;
                    Check(HasTrial);
                }
            }
            Check(!HasTrial || Driver.All(n => hashes.ContainsKey(Trial + n)));
        }
    }

    static string Hash(string path)
    {
        using (var file = File.OpenRead(path))
        using (var sha = SHA256.Create())
            return BitConverter.ToString(sha.ComputeHash(file)).Replace("-", "").ToLowerInvariant();
    }

    static void NoLink(string path)
    {
        try
        {
            if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
                throw new IOException("연결된 폴더 또는 파일이 있어 중단했습니다.");
        }
        catch (FileNotFoundException) { }
        catch (DirectoryNotFoundException) { }
    }

    // Check existing path components before reading, copying or deleting anything.
    static string Inside(string root, string relative)
    {
        NoLink(root);
        string path = root;
        foreach (var part in relative.Split('/'))
        {
            path = Path.Combine(path, part);
            NoLink(path);
        }
        return path;
    }

    static void ReadInventory(string root, out string marker, out string sums)
    {
        string mark = Inside(root, Marker), manifest = Inside(root, Manifest);
        if (!File.Exists(mark) || new FileInfo(mark).Length > 128 ||
            !File.Exists(manifest) || new FileInfo(manifest).Length > 512 * 1024)
            throw new IOException("알 수 없는 설치 폴더를 보존했습니다. 기존 폴더를 확인하세요.");
        marker = File.ReadAllText(mark);
        sums = File.ReadAllText(manifest);
    }

    internal bool NeedsUpdate(string root, out bool trial)
    {
        trial = false;
        NoLink(Path.GetDirectoryName(root));
        NoLink(root);
        if (!Directory.Exists(root)) return false;
        string mark, sums;
        ReadInventory(root, out mark, out sums);
        if (mark == hashes[App] && (sums == plain || sums == full)) return false;
        var old = Previous(mark, sums);
        trial = old.Keys.Any(Optional);
        return true;
    }

    Dictionary<string,string> Previous(string mark, string sums)
    {
        var old = new Dictionary<string,string>(StringComparer.OrdinalIgnoreCase);
        foreach (string line in sums.Split(new[] {'\n'}, StringSplitOptions.RemoveEmptyEntries))
        {
            Check(Regex.IsMatch(line, @"^[0-9a-f]{64}  .+$"));
            string name = line.Substring(66);
            CheckPath(name);
            // The installed inventory cannot grant removal authority.
            string digest;
            if (!hashes.ContainsKey(name) &&
                (!RetiredWorker.TryGetValue(name, out digest) || digest != line.Substring(0, 64)))
                throw new IOException("파일 구성이 달라 자동 업데이트할 수 없습니다. 기존 설치 프로그램으로 먼저 제거하세요.");
            old.Add(name, line.Substring(0, 64));
        }
        Check(old.ContainsKey(App) && old[App] == mark && old.ContainsKey("LICENSE"));
        return old;
    }

    // Only relocate an installation with a recognized inventory and original
    // executable. Move the directory as a unit so unmanaged files survive.
    internal void Migrate(string previous, string root, bool trial, bool testRollback = false)
    {
        if (Path.GetDirectoryName(previous) != Path.GetDirectoryName(root))
            throw new IOException("설치 경로를 확인하세요.");
        NoLink(Path.GetDirectoryName(root));
        NoLink(root);
        string marker, sums;
        ReadInventory(previous, out marker, out sums);
        Previous(marker, sums);
        string app = Inside(previous, App);
        if (!File.Exists(app) || Hash(app) != marker || Directory.Exists(root) || File.Exists(root))
            throw new IOException("이전 설치 파일 또는 새 경로를 확인하세요. 기존 폴더를 유지했습니다.");
        using (File.Open(app, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) {}
        Directory.Move(previous, root);
        try
        {
            bool hadTrial;
            if (NeedsUpdate(root, out hadTrial)) UpdateFiles(root, trial, testRollback);
            else Install(root, trial);
        }
        catch
        {
            NoLink(root);
            Directory.Move(root, previous);
            throw;
        }
    }

    internal void UpdateFiles(string root, bool trial, bool testRollback = false)
    {
        NoLink(Path.GetDirectoryName(root));
        string mark, sums;
        ReadInventory(root, out mark, out sums);
        var old = Previous(mark, sums);
        Check(trial || !old.Keys.Any(Optional));
        var names = hashes.Keys.Where(p => trial || !Optional(p)).ToList();
        foreach (string name in names)
        {
            string path = Inside(root, name);
            if (old.ContainsKey(name) ? !File.Exists(path) || Hash(path) != old[name]
                                      : File.Exists(path) || Directory.Exists(path))
                throw new IOException("변경되거나 충돌하는 파일을 보존했습니다. 업데이트 중단 · " + name);
        }
        // Windows prevents exclusive write access to a running image. Never terminate it.
        using (File.Open(Inside(root, App), FileMode.Open, FileAccess.ReadWrite, FileShare.None)) {}
        string parent = Path.GetDirectoryName(root);
        NoLink(parent);
        string work = Path.Combine(parent, ".sparc-update-" + Guid.NewGuid().ToString("N"));
        string staged = Path.Combine(work, "new"), backup = Path.Combine(work, "old");
        var retired = new Stack<string>();
        var changed = new Stack<string>();
        var newDirs = new Stack<string>();
        bool keep = false;
        try
        {
            Install(staged, trial);
            names.Remove(App);
            names.Insert(0, App);
            names.Add(Manifest);
            names.Add(Marker);
            foreach (string name in names)
            {
                string dest = Inside(root, name), src = Inside(staged, name);
                if (old.ContainsKey(name) || name == Manifest || name == Marker)
                {
                    if (name == Marker || name == Manifest)
                        Check(File.ReadAllText(dest) == (name == Marker ? mark : sums));
                    else Check(Hash(dest) == old[name]);
                    string copy = Inside(backup, name);
                    Directory.CreateDirectory(Path.GetDirectoryName(copy));
                    File.Replace(src, dest, copy);
                }
                else
                {
                    string dir = root;
                    string[] parts = name.Split('/');
                    foreach (string part in parts.Take(parts.Length - 1))
                    {
                        dir = Path.Combine(dir, part);
                        if (!Directory.Exists(dir)) { Directory.CreateDirectory(dir); newDirs.Push(dir); }
                    }
                    File.Move(src, dest);
                }
                changed.Push(name);
            }
            foreach (string name in old.Keys.Where(key => !hashes.ContainsKey(key)))
            {
                string path = Inside(root, name);
                if (!File.Exists(path)) continue;
                if (Hash(path) != RetiredWorker[name])
                    throw new IOException("수정된 MIMO 파일을 보존했습니다. 업데이트 중단 · " + name);
                string copy = Inside(backup, name);
                Directory.CreateDirectory(Path.GetDirectoryName(copy));
                File.Move(path, copy);
                retired.Push(name);
                Check(Hash(copy) == RetiredWorker[name]);
            }
            if (testRollback) throw new IOException("rollback test");
            bool actual;
            Check(Installed(root, out actual) && actual == trial);
            foreach (var pair in hashes)
                if (!Optional(pair.Key) || trial) Check(Hash(Inside(root, pair.Key)) == pair.Value);
        }
        catch
        {
            try
            {
                while (retired.Count > 0)
                {
                    string name = retired.Pop();
                    File.Move(Inside(backup, name), Inside(root, name));
                }
                while (changed.Count > 0)
                {
                    string name = changed.Pop(), dest = Inside(root, name);
                    if (name != Manifest && name != Marker) Check(Hash(dest) == hashes[name]);
                    if (old.ContainsKey(name) || name == Manifest || name == Marker)
                        File.Replace(Inside(backup, name), dest, null);
                    else File.Delete(dest);
                }
                foreach (string dir in newDirs)
                    if (!Directory.EnumerateFileSystemEntries(dir).Any()) Directory.Delete(dir);
            }
            catch
            {
                keep = true;
                throw new IOException("복구를 마치지 못했습니다. 백업 위치를 확인하세요. " + backup);
            }
            throw;
        }
        finally { if (!keep && Directory.Exists(work)) Directory.Delete(work, true); }
    }

    internal bool Installed(string root, out bool trial)
    {
        trial = false;
        if (!Directory.Exists(root)) return false;
        string marker = Inside(root, Marker), sums = Inside(root, Manifest);
        if (!File.Exists(marker) || new FileInfo(marker).Length > 128 ||
            File.ReadAllText(marker) != hashes[App] || !File.Exists(sums) || new FileInfo(sums).Length > 512 * 1024)
            throw new IOException("기존 폴더를 보존했습니다. 이전 설치 프로그램에서 앱을 제거하거나 설치 폴더를 확인하세요.");
        string text = File.ReadAllText(sums);
        if (text != plain && text != full)
            throw new IOException("설치 목록이 다릅니다. 기존 폴더를 변경하지 않았습니다.");
        trial = HasTrial && text == full;
        return true;
    }

    internal void Install(string root, bool trial)
    {
        bool hadTrial;
        bool existing = Installed(root, out hadTrial);
        Check(!trial || HasTrial);
        if (existing && (hadTrial || !trial)) return;
        string parent = Path.GetDirectoryName(root);
        NoLink(parent);
        Directory.CreateDirectory(parent);
        string stage = Path.Combine(parent, ".sparc-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(stage);
        try
        {
            using (var zip = Open())
            using (var extra = trial ? TrialArchive() : null)
            {
                foreach (var item in hashes)
                {
                    if (Optional(item.Key) ? !trial : existing) continue;
                    string dest = Inside(stage, item.Key);
                    Directory.CreateDirectory(Path.GetDirectoryName(dest));
                    var source = Optional(item.Key) && extra != null ? extra : zip;
                    using (var input = source.GetEntry(item.Key).Open())
                    using (var output = File.Open(dest, FileMode.CreateNew, FileAccess.Write))
                        input.CopyTo(output);
                    Check(Hash(dest) == item.Value);
                }
            }
            string sums = Inside(stage, Manifest);
            File.WriteAllText(sums, trial ? full : plain);
            if (!existing)
            {
                File.WriteAllText(Inside(stage, Marker), hashes[App]);
                Directory.Move(stage, root);
            }
            else
            {
                // Only the optional folder may be added to an existing installation.
                Check(Hash(Inside(root, App)) == hashes[App]);
                string src = Inside(stage, Trial.TrimEnd('/')), dest = Inside(root, Trial.TrimEnd('/'));
                Directory.Move(src, dest);
                try { File.Replace(sums, Inside(root, Manifest), null); }
                catch { Directory.Move(dest, src); throw; }
            }
        }
        finally { if (Directory.Exists(stage)) Directory.Delete(stage, true); }
    }

    internal bool Remove(string root)
    {
        bool trial;
        Check(Installed(root, out trial));
        var folders = new HashSet<string>();
        var paths = hashes.Where(p => trial || !Optional(p.Key))
            .Select(p => new { Path = Inside(root, p.Key), Digest = p.Value }).ToArray();
        // Check the application first so uninstall cannot partially proceed when it is in use.
        string exe = Inside(root, App);
        if (File.Exists(exe)) using (File.Open(exe, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) {}
        foreach (var item in paths)
        {
            if (File.Exists(item.Path) && Hash(item.Path) == item.Digest) File.Delete(item.Path);
            for (string dir = Path.GetDirectoryName(item.Path); dir != root; dir = Path.GetDirectoryName(dir))
                folders.Add(dir);
        }
        File.Delete(Inside(root, Manifest));
        File.Delete(Inside(root, Marker));
        foreach (var dir in folders.OrderByDescending(d => d.Length).Concat(new[] {root}))
            if (Directory.Exists(dir) && !Directory.EnumerateFileSystemEntries(dir).Any()) Directory.Delete(dir);
        return Directory.Exists(root);
    }

    internal bool AppVerified(string root) { return Hash(Inside(root, App)) == hashes[App]; }

    void TestUpdate(string root)
    {
        Install(root, false);
        string app = Inside(root, App), marker = Inside(root, Marker), sums = Inside(root, Manifest);
        string user = Inside(root, "project.txt");
        File.WriteAllText(user, "user");
        File.WriteAllText(app, "previous version");
        string previous = Hash(app);
        File.WriteAllText(marker, previous);
        File.WriteAllText(sums, plain.Replace(hashes[App] + "  " + App + "\n", previous + "  " + App + "\n"));
        bool trial;
        Check(NeedsUpdate(root, out trial) && !trial);
        bool rolledBack = false;
        try { UpdateFiles(root, HasTrial, true); } catch (IOException ex) { rolledBack = ex.Message == "rollback test"; }
        Check(rolledBack && NeedsUpdate(root, out trial) && Hash(app) == previous
              && !Directory.Exists(Inside(root, Trial.TrimEnd('/'))));
        File.WriteAllText(app, "edited");
        bool refused = false;
        try { UpdateFiles(root, HasTrial); } catch (IOException) { refused = true; }
        Check(refused && File.ReadAllText(app) == "edited");
        File.WriteAllText(app, "previous version");
        UpdateFiles(root, HasTrial);
        Check(Installed(root, out trial) && trial == HasTrial && AppVerified(root)
              && File.ReadAllText(user) == "user");
        File.Delete(user);
        Check(!Remove(root));
    }

    internal void SelfTest()
    {
        foreach (string invalid in new[] { "../app", "folder/../app", "C:/outside", @"folder\escape", "data:stream" })
        {
            bool rejected = false;
            try { CheckPath(invalid); } catch (InvalidDataException) { rejected = true; }
            Check(rejected);
        }
        string dir = Path.Combine(Path.GetTempPath(), "SPARC-check-" + Guid.NewGuid().ToString("N"));
        string root = Path.Combine(dir, "test");
        try
        {
            TestUpdate(root);
            string previous = Path.Combine(dir, "legacy");
            Install(previous, false);
            string userPath = Inside(previous, "user.txt");
            File.WriteAllText(userPath, "keep");
            Directory.CreateDirectory(root);
            bool conflict = false;
            try { Migrate(previous, root, false); } catch (IOException) { conflict = true; }
            Check(conflict && File.Exists(userPath));
            Directory.Delete(root);
            Migrate(previous, root, HasTrial);
            Check(!Directory.Exists(previous) && File.ReadAllText(Inside(root, "user.txt")) == "keep");
            Check(Remove(root));
            File.Delete(Inside(root, "user.txt"));
            Directory.Delete(root);
            foreach (bool trial in HasTrial ? new[] {false, true} : new[] {false})
            {
                bool actual;
                Install(root, trial);
                Check(Installed(root, out actual) && actual == trial && AppVerified(root));
                foreach (var pair in hashes)
                    Check(File.Exists(Inside(root, pair.Key)) == (!Optional(pair.Key) || trial));
                if (!trial && HasTrial)
                {
                    Install(root, true);
                    Check(Installed(root, out actual) && actual);
                }
                Check(!Remove(root));
            }
            Install(root, false);
            string user = Inside(root, "project.txt"), changed = Inside(root, "START.ko.txt");
            File.WriteAllText(user, "user");
            File.WriteAllText(changed, "edited");
            Check(Remove(root) && File.ReadAllText(user) == "user" && File.ReadAllText(changed) == "edited");
            bool refused = false;
            try { Install(root, false); } catch (IOException) { refused = true; }
            Check(refused && File.ReadAllText(user) == "user");
        }
        finally { if (Directory.Exists(dir)) Directory.Delete(dir, true); }
    }
}

internal sealed class Setup : Form
{
    readonly Payload payload;
    readonly string root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                                        "Programs", "SPARC DSP");
    readonly string previous = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                                            "Programs", "SPARC DSP Open");
    readonly bool migrating;
    readonly string shortcut = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory),
                                            "SPARC DSP.lnk");
    readonly CheckBox webcam = new CheckBox(), driver = new CheckBox(), link = new CheckBox();
    readonly Label heading = new Label(), status = new Label();
    readonly PictureBox signature = new PictureBox();

    static Bitmap LoadSignature()
    {
        using (var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("SPARC.Signature"))
        using (var source = Image.FromStream(stream))
            return new Bitmap(source);
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing && signature.Image != null)
        {
            var image = signature.Image;
            signature.Image = null;
            image.Dispose();
        }
        base.Dispose(disposing);
    }
    readonly Button install = new Button(), remove = new Button(), close = new Button();
    readonly ProgressBar progress = new ProgressBar();
    bool busy, installed, trial, done, updating;

    static readonly Color Ink = Color.FromArgb(24, 40, 58);
    static readonly Color Accent = Color.FromArgb(14, 87, 160);
    const string ShortcutTag = "SPARC DSP · 설치 프로그램";

    [STAThread]
    static int Main(string[] args)
    {
        bool test = args.Length == 1 && args[0] == "--self-test";
        try
        {
            if (test)
            {
                using (var logo = LoadSignature())
                    if (logo.Width != 975 || logo.Height != 178)
                        throw new InvalidDataException("Invalid SPARC DSP signature.");
                new Payload().SelfTest();
                Console.WriteLine("Setup extraction and preservation checks passed.");
                return 0;
            }
            if (args.Length != 0) return 2;
            if (new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator))
                throw new InvalidOperationException("설치 프로그램은 관리자 권한 없이 일반 계정으로 실행하세요.");
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            bool created;
            using (var single = new System.Threading.Mutex(true, @"Local\SPARC-DSP-Open-Setup", out created))
            {
                if (!created) throw new IOException("이미 실행 중인 설치 창을 확인하세요.");
                try { Application.Run(new Setup(new Payload())); }
                finally { single.ReleaseMutex(); }
            }
            return 0;
        }
        catch (Exception e)
        {
            if (test) Console.Error.WriteLine(e.ToString());
            else MessageBox.Show(e.Message, "SPARC DSP", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return 1;
        }
    }

    void Place(Control c, string text, int x, int y, int w, int h)
    {
        c.Text = text;
        c.SetBounds(x, y, w, h);
        Controls.Add(c);
    }

    void Action(Button b, string text, int x, int w, bool primary, EventHandler handler)
    {
        Place(b, text, x, 434, w, 44);
        b.FlatStyle = FlatStyle.Flat;
        b.BackColor = primary ? Accent : Color.White;
        b.ForeColor = primary ? Color.White : Ink;
        b.FlatAppearance.BorderColor = primary ? Accent : Color.FromArgb(190, 203, 216);
        b.Click += handler;
    }

    Setup(Payload package)
    {
        payload = package;
        migrating = !Directory.Exists(root) && Directory.Exists(previous)
                    && File.Exists(Path.Combine(previous, ".sparc-setup-v1"));
        string selected = migrating ? previous : root;
        updating = payload.NeedsUpdate(selected, out trial) || migrating;
        installed = updating || payload.Installed(selected, out trial);
        Text = "SPARC DSP  ·  Windows x64";
        Font = new Font("Malgun Gothic", 10);
        AutoScaleDimensions = new SizeF(96, 96);
        AutoScaleMode = AutoScaleMode.Dpi;
        BackColor = Color.White;
        ForeColor = Ink;
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = false;
        StartPosition = FormStartPosition.CenterScreen;
        ClientSize = new Size(620, 504);
        Icon = System.Drawing.Icon.ExtractAssociatedIcon(Application.ExecutablePath);
        signature.Image = LoadSignature();
        signature.SizeMode = PictureBoxSizeMode.Zoom;
        signature.AccessibleName = "SPARC DSP";
        Place(signature, "", 32, 21, 219, 40);
        Place(heading, updating ? "업데이트" : installed ? "관리" : "설치", 268, 18, 320, 46);
        heading.TextAlign = ContentAlignment.MiddleLeft;
        heading.Font = new Font(Font.FontFamily, 15, FontStyle.Bold);
        Place(new Label(), "이 계정에 재생과 측정 기능을 함께 설치합니다.", 32, 72, 556, 26);
        Place(new Label { ForeColor = Accent, AutoEllipsis = true }, root, 32, 99, 556, 28);
        Place(link, "바탕 화면에 바로 가기 만들기", 32, 144, 556, 28);
        link.Enabled = !File.Exists(shortcut);
        link.Checked = link.Enabled && (!installed || (migrating && LegacyShortcut(false)));
        Place(webcam, "웹캠 트래커 설치 (약 121 MB 다운로드)", 32, 185, 556, 28);
        Place(new Label(), "GitHub에서 OpenSeeFace를 받습니다. 나중에 앱 설정에서도 설치할 수 있습니다.", 52, 216, 542, 44);
        Place(driver, "가상 AVR 시험 드라이버 파일 포함", 32, 263, 556, 28);
        driver.Enabled = payload.HasTrial && !trial;
        driver.Checked = trial;
        Place(new Label(), payload.HasTrial
            ? "전용 시험 PC에서만 사용하세요. 장치 등록이나 부팅 모드 변경은 하지 않습니다."
            : "이 배포본에는 가상 AVR 시험 파일이 없습니다.", 52, 294, 542, 46);
        Place(progress, "", 32, 348, 556, 5);
        progress.Visible = false;
        Place(status, updating ? "앱을 닫은 다음 이 설치본으로 업데이트하세요. 수정한 파일이 있으면 중단합니다." : "앱을 제거할 때 이 설치 프로그램을 다시 실행하세요.", 32, 364, 556, 66);
        status.ForeColor = Ink;
        Action(remove, "앱 제거", 32, 104, false, RemoveClicked);
        remove.Visible = installed && !updating;
        Action(close, "닫기", 338, 94, false, delegate { Close(); });
        Action(install, updating ? "업데이트" : installed ? "선택 항목 적용" : "설치", 444, 144, true, InstallClicked);
        CancelButton = close;
        FormClosing += delegate(object sender, FormClosingEventArgs e) { e.Cancel = busy; };
    }

    void Busy(bool active, string text)
    {
        busy = active;
        progress.Style = active ? ProgressBarStyle.Marquee : ProgressBarStyle.Blocks;
        progress.Visible = active;
        status.Text = text;
        close.Enabled = !active;
        install.Enabled = !active;
        remove.Enabled = !active;
        webcam.Enabled = !active && !done;
        driver.Enabled = !active && !done && payload.HasTrial && !trial;
        link.Enabled = !active && !done && !File.Exists(shortcut);
    }

    bool LegacyShortcut(bool delete)
    {
        try
        {
            string path = Path.Combine(Path.GetDirectoryName(shortcut), "SPARC DSP Open.lnk");
            if (!File.Exists(path) || (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0) return false;
            dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("WScript.Shell", true));
            dynamic item = shell.CreateShortcut(path);
            if ((string)item.Description != "SPARC DSP Open · 설치 프로그램"
                || (string)item.TargetPath != Path.Combine(previous, Payload.App)
                || !String.IsNullOrEmpty((string)item.Arguments)) return false;
            if (delete) File.Delete(path);
            return true;
        }
        catch (Exception) { return false; }
    }

    void Shortcut(bool delete)
    {
        string exe = Path.Combine(root, Payload.App);
        dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("WScript.Shell", true));
        if (delete)
        {
            if (!File.Exists(shortcut) || (File.GetAttributes(shortcut) & FileAttributes.ReparsePoint) != 0) return;
            dynamic current = shell.CreateShortcut(shortcut);
            if ((string)current.Description == ShortcutTag && (string)current.TargetPath == exe
                && String.IsNullOrEmpty((string)current.Arguments)) File.Delete(shortcut);
            return;
        }
        if (File.Exists(shortcut)) return;
        string temp = Path.Combine(Path.GetDirectoryName(shortcut), Guid.NewGuid().ToString("N") + ".lnk");
        try
        {
            dynamic item = shell.CreateShortcut(temp);
            item.TargetPath = exe;
            item.WorkingDirectory = root;
            item.Description = ShortcutTag;
            item.Save();
            File.Move(temp, shortcut);
            if (migrating) LegacyShortcut(true);
        }
        finally { if (File.Exists(temp)) File.Delete(temp); }
    }

    async void InstallClicked(object sender, EventArgs e)
    {
        if (done)
        {
            try { Process.Start(new ProcessStartInfo(root) { UseShellExecute = true, Verb = "open" }); }
            catch (Exception ex) { status.Text = ex.Message; }
            return;
        }
        if (updating && MessageBox.Show((migrating ? "이전 설치 폴더를 SPARC DSP로 옮기고 업데이트할까요?\n"
                                                   : "현재 설치된 앱을 이 설치본으로 교체할까요?\n")
            + "새 버전인지는 자동 비교하지 않습니다. 프로젝트와 추가 파일은 유지합니다.\n"
            + "실행 중인 SPARC DSP를 먼저 닫아 주세요.", "업데이트 확인",
            MessageBoxButtons.OKCancel, MessageBoxIcon.Question, MessageBoxDefaultButton.Button2)
            != DialogResult.OK) return;
        bool include = driver.Checked;
        Busy(true, "설치 파일을 확인하고 있습니다.");
        try
        {
            if (migrating) await Task.Run(() => payload.Migrate(previous, root, include));
            else if (updating) await Task.Run(() => payload.UpdateFiles(root, include));
            else await Task.Run(() => payload.Install(root, include));
            installed = payload.Installed(root, out trial);
            if (!installed || !payload.AppVerified(root)) throw new IOException("앱 파일을 확인할 수 없습니다.");
            string message = trial ? "Virtual AVR Test 폴더의 TESTING.ko.md를 확인하세요." : "설치 폴더에서 SPARC DSP.exe를 실행하세요.";
            if (link.Checked)
            {
                try { Shortcut(false); }
                catch (Exception) { message = "바로 가기를 만들지 못했습니다. 설치 폴더에서 실행하세요."; }
            }
            if (webcam.Checked)
            {
                status.Text = "웹캠 트래커 설치 중입니다. 다운로드 창에서 진행 상황을 확인하세요.";
                try
                {
                    int code = await Task.Run(() =>
                    {
                        using (var child = Process.Start(new ProcessStartInfo(Path.Combine(root, Payload.App),
                            "--setup-webcam") { UseShellExecute = false, WorkingDirectory = root }))
                        {
                            child.WaitForExit();
                            return child.ExitCode;
                        }
                    });
                    if (code != 0) message = "웹캠 트래커는 앱의 머리 추적 설정에서 다시 설치할 수 있습니다.";
                }
                catch (Exception) { message = "웹캠 트래커는 앱의 머리 추적 설정에서 다시 설치할 수 있습니다."; }
            }
            done = true;
            heading.Text = updating ? "업데이트 완료" : "설치 완료";
            remove.Visible = false;
            install.Text = "설치 폴더 열기";
            Busy(false, message);
        }
        catch (Exception ex) { Busy(false, ex.Message); }
    }

    async void RemoveClicked(object sender, EventArgs e)
    {
        if (MessageBox.Show("앱을 닫은 뒤 제거하세요. 설치한 앱 파일만 제거합니다.\n"
            + "프로젝트, 수정한 파일, 웹캠 트래커와 Windows 장치 설정은 그대로 남습니다.",
            "SPARC DSP 제거", MessageBoxButtons.OKCancel, MessageBoxIcon.Question,
            MessageBoxDefaultButton.Button2) != DialogResult.OK) return;
        Busy(true, "앱 파일을 확인하고 있습니다.");
        try
        {
            bool left = await Task.Run(() => payload.Remove(root));
            string message = left ? "수정한 파일과 추가 파일은 설치 폴더에 남겨 두었습니다." : "앱을 제거했습니다.";
            try { Shortcut(true); }
            catch (Exception) { message += " 바탕 화면 바로 가기를 확인하세요."; }
            done = true;
            heading.Text = "제거 완료";
            install.Visible = remove.Visible = false;
            Busy(false, message);
        }
        catch (Exception ex) { Busy(false, ex.Message); }
    }
}
