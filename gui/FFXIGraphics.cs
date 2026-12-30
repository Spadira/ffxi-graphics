// FFXI Graphics: a small settings window for ffxigraphics.ini (the ffxichain d3d8.dll settings).
// Every change is written straight away to every ffxigraphics.ini it can find (next to the exe, and in the
// PlayOnlineViewer / FINAL FANTASY XI folders of the same install), and the files keep their comments.
// Settings marked "live" show up in a running game within a second; the rest wait for the next game start.
// Build: csc /target:winexe /out:FFXIGraphics.exe FFXIGraphics.cs  (.NET Framework 4's csc, so C# 5 at most)
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

// The old Win32 ini calls. They edit one key in place and leave the rest of the file alone, comments
// included, which is exactly what we want for a hand-commented ini.
static class Ini {
    [DllImport("kernel32", CharSet = CharSet.Unicode)]
    static extern int GetPrivateProfileString(string s, string k, string d, StringBuilder r, int n, string f);
    [DllImport("kernel32", CharSet = CharSet.Unicode)]
    static extern bool WritePrivateProfileString(string s, string k, string v, string f);

    // null when the key isn't there at all. \u0001 as the default tells "missing" apart from "set to nothing".
    public static string Read(string file, string section, string key) {
        var sb = new StringBuilder(512);
        GetPrivateProfileString(section, key, "\u0001", sb, sb.Capacity, file);
        string v = sb.ToString();
        if (v == "\u0001") return null;
        int c = v.IndexOf(';');  // our files put comments after values too
        return (c >= 0 ? v.Substring(0, c) : v).Trim();
    }
    public static void Write(string file, string section, string key, string value) { WritePrivateProfileString(section, key, value, file); }
}

enum Kind { Bool, Number, Choice }

// One ini key and how the window shows it: a checkbox, a slider with a number box, or a drop-down.
class Setting {
    public string Section, Key, Label, Help, Default;
    public Kind Kind;
    public double Min, Max, Step;
    public string[] Choices;   // value|label
    // Choices split once up front: what goes in the ini, and what the drop-down shows.
    public string[] ChoiceValues, ChoiceLabels;
    public bool Live;

    public static Setting B(string sec, string key, string label, bool def, bool live, string help) {
        return new Setting { Section = sec, Key = key, Label = label, Kind = Kind.Bool, Default = def ? "1" : "0", Live = live, Help = help };
    }
    public static Setting N(string sec, string key, string label, double min, double max, double step, double def, bool live, string help) {
        return new Setting { Section = sec, Key = key, Label = label, Kind = Kind.Number, Min = min, Max = max, Step = step,
            Default = def.ToString(CultureInfo.InvariantCulture), Live = live, Help = help };
    }
    public static Setting C(string sec, string key, string label, string def, bool live, string help, params string[] choices) {
        var s = new Setting { Section = sec, Key = key, Label = label, Kind = Kind.Choice, Choices = choices, Default = def, Live = live, Help = help };
        s.ChoiceValues = new string[choices.Length];
        s.ChoiceLabels = new string[choices.Length];
        for (int i = 0; i < choices.Length; i++) {
            string[] parts = choices[i].Split('|');
            s.ChoiceValues[i] = parts[0];
            s.ChoiceLabels[i] = parts[1];
        }
        return s;
    }

    // Which choice an ini value means (ignoring case), or -1 for none of them. If two choices ever shared
    // a value the last one would win, as it always has.
    public int ChoiceIndex(string value) {
        for (int i = ChoiceValues.Length - 1; i >= 0; i--)
            if (string.Equals(ChoiceValues[i], value, StringComparison.OrdinalIgnoreCase)) return i;
        return -1;
    }

    // Slider positions for a number: how many steps the range has, and the step nearest a value.
    public int StepCount { get { return (int)Math.Round((Max - Min) / Step); } }
    public int StepIndex(double value) { return Math.Max(0, Math.Min(StepCount, (int)Math.Round((value - Min) / Step))); }
    // Enough decimals to show one step: 0.05 -> 2, 1 -> 0. The 1e-9 soaks up float error in Log10 so an
    // exact step like 0.001 can't come out one place too many.
    public int Decimals { get { return Math.Max(0, (int)Math.Ceiling(-Math.Log10(Step) - 1e-9)); } }
}

class MainForm : Form {
    readonly List<string> files = new List<string>();
    readonly Dictionary<string, Setting[]> tabs = new Dictionary<string, Setting[]>();
    // One per setting: puts the value from the file back into its control. "Reload" just runs them all.
    readonly List<Action> reloaders = new List<Action>();
    readonly Label status = new Label();
    // True while the reloaders run, so filling in the controls doesn't write every value straight back.
    bool loading;

    static readonly string[] TabOrder = { "Anti-aliasing & post", "Ambient occlusion", "Lighting", "Home points & flags", "Display", "DXVK" };

    MainForm() {
        Text = "FFXI Graphics";
        Font = new Font("Segoe UI", 9f);
        AutoScaleMode = AutoScaleMode.Dpi;
        ClientSize = new Size(720, 600);
        MinimumSize = new Size(560, 400);
        FindFiles();
        Define();
        LoadDefaults();

        var tc = new TabControl { Dock = DockStyle.Fill };
        foreach (string name in TabOrder) tc.TabPages.Add(BuildTab(name, tabs[name]));
        Controls.Add(tc);
        Controls.Add(BuildButtons(tc));
        LoadAll();
        status.Text = files.Count == 0 ? "No ffxigraphics.ini found: put this program in the FINAL FANTASY XI folder."
            : "Editing: " + string.Join("  +  ", files.ConvertAll(Path.GetDirectoryName).ToArray());
    }

    static Button MakeButton(string text, EventHandler onClick) {
        var b = new Button { Text = text, AutoSize = true };
        b.Click += onClick;
        return b;
    }

    // The strip along the bottom: the buttons, then the status line that says what was just written.
    Control BuildButtons(TabControl tc) {
        var bottom = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 64, FlowDirection = FlowDirection.LeftToRight, Padding = new Padding(6) };
        var reload = MakeButton("Reload from file", (s, e) => LoadAll());
        var defaults = MakeButton("Defaults for this tab", (s, e) => {
            if (MessageBox.Show(this, "Set every value on this tab to its default?", Text, MessageBoxButtons.OKCancel) != DialogResult.OK) return;
            foreach (Setting st in tabs[tc.SelectedTab.Text]) WriteValue(st, st.Default);
            LoadAll();
        });
        var saveDefaults = MakeButton("Save as defaults", (s, e) => {
            if (MessageBox.Show(this, "Make the current values (all tabs) the defaults that \"Defaults for this tab\" restores?", Text, MessageBoxButtons.OKCancel) != DialogResult.OK) return;
            SaveDefaults();
        });
        var open = MakeButton("Open ini", (s, e) => { if (files.Count > 0) System.Diagnostics.Process.Start("notepad.exe", "\"" + files[0] + "\""); });
        status.AutoSize = false; status.Width = 680; status.Height = 22; status.ForeColor = SystemColors.GrayText;
        bottom.Controls.AddRange(new Control[] { reload, defaults, saveDefaults, open, status });
        return bottom;
    }

    // The game and POL each load the ini from their own folder, so we look next to this exe and a few
    // levels up for both, and edit every copy we find. The first one found is the one we read from.
    void FindFiles() {
        string dir = AppDomain.CurrentDomain.BaseDirectory;
        var cands = new List<string> { Path.Combine(dir, "ffxigraphics.ini") };
        string up = dir;
        for (int i = 0; i < 4 && up != null; i++) {
            cands.Add(Path.Combine(up, @"PlayOnlineViewer\ffxigraphics.ini"));
            cands.Add(Path.Combine(up, @"SquareEnix\PlayOnlineViewer\ffxigraphics.ini"));
            cands.Add(Path.Combine(up, @"FINAL FANTASY XI\ffxigraphics.ini"));
            cands.Add(Path.Combine(up, @"SquareEnix\FINAL FANTASY XI\ffxigraphics.ini"));
            up = Path.GetDirectoryName(up.TrimEnd('\\'));
        }
        foreach (string c in cands) {
            string full = Path.GetFullPath(c);
            if (File.Exists(full) && !files.Exists(f => string.Equals(f, full, StringComparison.OrdinalIgnoreCase))) files.Add(full);
        }
    }

    // Every setting the window knows, tab by tab. The section/key pairs must match what the chain reads.
    // The defaults here are what "Defaults for this tab" restores unless ffxigraphics.defaults.ini says otherwise.
    void Define() {
        tabs["Anti-aliasing & post"] = new[] {
            Setting.B("Post", "AA", "SMAA anti-aliasing", true, true, "Smooths jagged geometry edges. Runs before the UI, so text stays sharp."),
            Setting.C("Post", "AAQuality", "SMAA quality", "2", true, "Higher finds more edges (high and ultra also diagonal ones) at a little more GPU cost.", "0|Low", "1|Medium", "2|High", "3|Ultra"),
            Setting.B("Post", "TAA", "TAA (temporal AA)", false, true, "Blends each frame with earlier ones: removes shimmer, sub-pixel seams and jaggies. Slightly softer; fast motion can smear a little."),
            Setting.N("Post", "TAABlend", "TAA current-frame weight", 0.05, 0.5, 0.01, 0.1, true, "Lower = smoother and more stable, but more blur/ghosting on motion. Higher = sharper, less smoothing."),
            Setting.N("Post", "Sharpen", "Sharpen / soften", -1, 1, 0.05, 0, true, "Above 0: contrast-adaptive sharpening (makes shimmer and seams stand out). Below 0: softening, which hides them."),
            Setting.N("Post", "Bloom", "Bloom", 0, 2, 0.05, 0.35, true, "Glow around bright areas. 0 = off."),
            Setting.N("Post", "BloomThreshold", "Bloom threshold", 0, 1, 0.01, 0.8, true, "Brightness where the glow starts."),
            Setting.N("Post", "BloomKnee", "Bloom softness", 0, 1, 0.01, 0.25, true, "How gradually the glow fades in around the threshold."),
            Setting.N("Post", "BloomSpread", "Bloom spread", 0, 1, 0.05, 0.7, true, "How far the glow reaches."),
            Setting.B("Post", "GlowFilter", "Game glow filter", true, true, "FFXI's own glow (around spells, bright gear) reads a properly averaged copy of the scene, so it has no stepped, crawling halo. Off = as the game draws it."),
            Setting.N("Post", "GameGlow", "Game glow strength", 0, 3, 0.05, 1, true, "Brightness of FFXI's own glow (spells, bright gear). 1 = as the game, 0 = off. Needs the game glow filter on."),
            Setting.N("Post", "GlowTrail", "Game glow afterimage", 0, 0.95, 0.05, 0, true, "Bright things leave a fading trail in the glow as they move. 0 = off, 0.5 short, 0.8 long. Needs the game glow filter on."),
            Setting.N("Post", "Exposure", "Exposure (stops)", -2, 2, 0.05, 0, true, "Overall brightness of the 3D scene."),
            Setting.N("Post", "Contrast", "Contrast", 0.5, 1.5, 0.01, 1, true, "1 = unchanged."),
            Setting.N("Post", "Saturation", "Saturation", 0, 2, 0.01, 1, true, "1 = unchanged."),
            Setting.N("Post", "Vibrance", "Vibrance", -1, 1, 0.01, 0, true, "Boosts dull colours more than already-strong ones."),
            Setting.N("Post", "Gamma", "Gamma", 0.5, 2, 0.01, 1, true, "Above 1 brightens mid-tones."),
            Setting.N("Post", "Warmth", "Warmth", -1, 1, 0.01, 0, true, "-1 blue .. 1 orange."),
            Setting.N("Post", "Tint", "Tint", -1, 1, 0.01, 0, true, "-1 green .. 1 magenta."),
            Setting.N("Post", "Dither", "Dither", 0, 2, 0.1, 1, true, "Fine noise that hides colour banding. 0 = off."),
        };
        tabs["Ambient occlusion"] = new[] {
            Setting.B("AO", "Enabled", "Ambient occlusion", true, false, "Darkens creases and contact points. Needs a game restart to switch on/off."),
            Setting.N("AO", "Intensity", "Intensity", 0, 3, 0.05, 1, true, "0 = off without restarting."),
            Setting.N("AO", "Radius", "Radius (yalms)", 0.1, 5, 0.05, 1, true, "How far around each point it looks for occluders."),
            Setting.N("AO", "Bias", "Bias", 0, 0.2, 0.005, 0.02, true, "Raise if flat ground gets dark speckles."),
            Setting.N("AO", "MaxPixels", "Max radius (pixels)", 8, 200, 1, 80, true, "Caps the on-screen radius up close (cost)."),
            Setting.N("AO", "FadeStart", "Fade start (distance)", 0, 500, 1, 60, true, "Distance where it starts fading out."),
            Setting.N("AO", "FadeEnd", "Fade end (distance)", 0, 1000, 1, 120, true, "Distance where it is gone."),
            Setting.B("AO", "Debug", "Show occlusion only", false, true, "Shows the occlusion as grey for tuning."),
        };
        tabs["Lighting"] = new[] {
            Setting.B("Lights", "PerPixel", "Per-pixel lights", true, true, "Lamps lit per pixel instead of per vertex."),
            Setting.B("Lights", "SunPerPixel", "Sun per pixel", false, true, "Also light the sun/moon per pixel."),
            Setting.N("Lights", "RangeFade", "Lamp range fade", 0, 1, 0.01, 0.25, true, "Fraction of a lamp's range over which it fades out."),
            Setting.N("Lights", "MinDistance", "Lamp min distance", 0, 5, 0.05, 0, true, "Softens lamps very close to surfaces."),
            Setting.N("Lights", "Share", "Lamp sharing", 0, 8, 1, 4, true, "The N lamps nearest the camera light every surface, not just the pieces the game picked. 0 = off."),
            Setting.N("Lights", "Memory", "Lamp memory (s)", 0, 60, 1, 10, true, "Keeps lamps lit that the game drops when they are near the screen edge or very close to the camera. Needs lamp sharing. 0 = off."),
            Setting.N("Lights", "LampLimit", "Lamp limit", 0, 5, 0.05, 1.5, true, "Caps per-pixel lamp light at this many times the game's own. 0 = off."),
            Setting.N("Bump", "Strength", "Texture grit (bump strength)", 0, 3, 0.05, 1, true, "How deep the game's normal-mapped textures look. Lower smooths gritty surfaces, higher roughens them. 1 = exactly as the game draws them."),
            Setting.B("Bump", "Relief", "Corrected bumps", false, true, "Lights the bumps from the right side and takes them from the original height maps. The grit slider sets how strong they are. Off = as the game draws them."),
            Setting.N("Bump", "Shade", "Bumps in shade", 0, 4, 0.05, 0.5, true, "With corrected bumps: how much they show where the sun doesn't reach. 0 = not at all, as the game."),
            Setting.N("Bump", "Lamps", "Bumps in lamp light", 0, 1, 0.05, 1, true, "With corrected bumps: how much they show in lamp light. 0 = not at all, as the game."),
            Setting.N("Bump", "LampBoost", "Lamp boost", 0, 5, 0.05, 1, true, "Brightness of every point/spot lamp. 1 = as the game."),
            Setting.B("Shadows", "Screen", "Sun shadows (screen space)", true, true, "Shadows from the sun traced through the depth buffer: buildings, props, characters onto what is near them. Use with FFXI shadows on Medium."),
            Setting.N("Shadows", "ScreenStrength", "Sun shadow strength", 0, 1, 0.05, 0.5, true, "Share of the light a shadow removes (ambient and lamps stay). Scaled by the sun's brightness automatically."),
            Setting.N("Shadows", "ScreenLength", "Sun shadow length", 0.5, 20, 0.5, 4, true, "How far toward the sun to look for occluders (world units). Longer reaches further but misses thin objects."),
            Setting.N("Shadows", "ScreenThickness", "Occluder thickness", 0.1, 10, 0.1, 1.5, true, "How thick a surface is assumed to be. Too small: gaps; too large: shadows behind objects that should not cast them."),
            Setting.N("Shadows", "ScreenBias", "Sun shadow bias", 0, 0.5, 0.01, 0.05, true, "Raise if surfaces shadow themselves (speckles)."),
            Setting.N("Shadows", "Lift", "Shadow lift", 0, 0.1, 0.001, 0.01, true, "Stops shadow decals flickering into the ground."),
        };
        tabs["Home points & flags"] = new[] {
            Setting.B("ZoneLights", "Enable", "Home point glow", true, true, "A light at each home point crystal (data: ffxi_zonelights.txt from the XI Model Viewer)."),
            Setting.N("ZoneLights", "HomePoints", "Home point glow strength", 0, 3, 0.05, 1, true, "Brightness of the light at home points. 0 = off."),
            Setting.N("ZoneLights", "HomePointMax", "Home point glow cap", 0.05, 3, 0.05, 0.5, true, "Brightest the home point glow can get right next to the crystal (1 = full white light). Lower if bright ground near a crystal turns white."),
            Setting.N("ZoneLights", "Reach", "Home point glow reach", 20, 400, 5, 200, true, "Distance from the camera where home point lights are on. They fade in over the outer 30%."),
            Setting.B("Depth", "Flags", "Flags in front", true, true, "Every flag and banner (the [FlagRules] list) is drawn slightly in front of the wall it hangs on, the same at every distance, so it no longer sinks into the wall far away."),
            Setting.N("Depth", "FlagPull", "Flag pull (yalms)", 0, 1, 0.01, 0.2, true, "How far toward the camera flags are drawn. Raise if a flag still vanishes into its wall; too high and it shows through things just in front of it. 0 = off."),
        };
        tabs["Display"] = new[] {
            Setting.N("Chain", "FrameLimit", "Frame limit (fps)", 0, 240, 1, 60, true, "0 = off."),
            Setting.C("Chain", "D3D8", "D3D8 front end", "dxvk", false, "Which D3D8-to-D3D9 layer runs the game (DXVK backend only). Takes effect at the next game start.", "dxvk|DXVK d3d8", "d3d8to9|d3d8to9 (built in)"),
            Setting.C("Chain", "Presenter", "Presenter", "dxgi", false, "dxgi = flip-model presenter (smooth desktop); backend = DXVK presents.", "dxgi|DXGI flip model", "backend|DXVK (Vulkan)"),
            Setting.C("Chain", "SquareScene", "3D scene buffer", "1", false, "Square power-of-two scene buffer like the original client (Windower uses the window size). Auto picks the size closest to the window's larger side: 1920x1080 -> 2048x2048.", "0|Window size (Windower)", "1|Square, auto", "2048|2048 x 2048", "4096|4096 x 4096"),
            Setting.B("Chain", "AsyncReadback", "Asynchronous readback", true, true, "FFXI reads small render targets back dozens of times a frame (visibility tests); this answers them from 2 frames earlier instead of stalling the GPU. Big speed-up in some areas."),
            Setting.N("Chain", "AsyncReadbackTolerance", "Readback follow tolerance", 0, 0.1, 0.005, 0.02, true, "How far a visibility test may move (fraction of the screen over 2 frames) and still reuse its earlier result while you or others move. Lower if things blink while moving; 0 = only while everything is still."),
            Setting.N("Mips", "Sharpen", "Texture sharpness far away (mips)", -16, 16, 1, 0, true, "0 = FFXI's own mip levels. Positive: sharper far away (16 = always the full-size image; can sparkle, TAA calms it). Negative: blurrier, switching to smaller levels sooner (smooths sparkle on fine patterns)."),
            Setting.B("Debug", "Perf", "Performance log", true, true, "Writes timings to the chain log every 5 s."),
        };
        tabs["DXVK"] = new[] {
            Setting.C("DXVK", "d3d9.samplerAnisotropy", "Anisotropic filtering", "16", false, "Sharper textures at angles. Works best with mipmapping on.", "0|Off", "2|2x", "4|4x", "8|8x", "16|16x"),
            Setting.N("DXVK", "d3d9.samplerLodBias", "Texture LOD bias", -2, 2, 0.1, 0, false, "Negative = sharper but more shimmer; positive = softer, less shimmer."),
            Setting.N("DXVK", "d3d9.textureMemory", "Mapped texture memory (MB)", 0, 512, 10, 100, false, "Texture copies DXVK keeps mapped in the game's 32-bit address space; the rest stay on the GPU and in unmapped memory. Raising it uses up address space (crash risk with HD texture packs); 100 is right."),
            Setting.C("DXVK", "dxvk.hud", "On-screen HUD", "0", false, "DXVK's overlay.", "0|Off", "fps|FPS", "fps,frametimes|FPS + frame times", "fps,frametimes,gpuload,memory|Full"),
        };
    }

    IEnumerable<Setting> AllSettings() {
        foreach (Setting[] list in tabs.Values)
            foreach (Setting st in list) yield return st;
    }

    // One row per setting: label, control, and a number box for sliders. Hovering the label also shows
    // the [Section] Key it writes, which helps when you go looking in the file.
    TabPage BuildTab(string name, Setting[] settings) {
        var page = new TabPage(name) { AutoScroll = true, Padding = new Padding(8) };
        var t = new TableLayoutPanel { ColumnCount = 3, AutoSize = true, Dock = DockStyle.Top, Padding = new Padding(0, 4, 0, 4) };
        t.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 200));
        t.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 300));
        t.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        var tip = new ToolTip { AutoPopDelay = 15000 };
        foreach (Setting st in settings) {
            var label = new Label { Text = st.Label + (st.Live ? "" : "  (restart)"), AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(3, 8, 3, 3) };
            tip.SetToolTip(label, st.Help + "\n[" + st.Section + "] " + st.Key);
            Control extra;
            Control editor = MakeEditor(st, out extra);
            tip.SetToolTip(editor, st.Help);
            t.Controls.Add(label); t.Controls.Add(editor); t.Controls.Add(extra);
        }
        page.Controls.Add(t);
        return page;
    }

    // Builds the control for a setting and registers its reloader. extra is the third column: the number
    // box for sliders, an empty label otherwise so the table stays in step.
    Control MakeEditor(Setting s, out Control extra) {
        if (s.Kind == Kind.Bool) { extra = new Label { AutoSize = true }; return BoolEditor(s); }
        if (s.Kind == Kind.Choice) { extra = new Label { AutoSize = true }; return ChoiceEditor(s); }
        return NumberEditor(s, out extra);
    }

    Control BoolEditor(Setting s) {
        var cb = new CheckBox { AutoSize = true, Anchor = AnchorStyles.Left, Text = "on" };
        cb.CheckedChanged += (o, e) => { if (!loading) WriteValue(s, cb.Checked ? "1" : "0"); };
        reloaders.Add(() => cb.Checked = Parse(Get(s)) != 0);
        return cb;
    }

    Control ChoiceEditor(Setting s) {
        var combo = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 220, Anchor = AnchorStyles.Left };
        foreach (string label in s.ChoiceLabels) combo.Items.Add(label);
        combo.SelectedIndexChanged += (o, e) => { if (!loading && combo.SelectedIndex >= 0) WriteValue(s, s.ChoiceValues[combo.SelectedIndex]); };
        // A value that isn't one of the choices leaves the box blank rather than guessing.
        reloaders.Add(() => combo.SelectedIndex = s.ChoiceIndex(Get(s)));
        return combo;
    }

    // A slider and a number box that follow each other. The slider works in whole steps from Min; the
    // number box is the one that writes to the ini, so dragging the slider writes through it. sync stops
    // the two from bouncing updates back and forth.
    Control NumberEditor(Setting s, out Control extra) {
        int steps = s.StepCount;
        int decimals = s.Decimals;
        var bar = new TrackBar { Minimum = 0, Maximum = steps, TickStyle = TickStyle.None, Width = 290, Anchor = AnchorStyles.Left, AutoSize = false, Height = 28 };
        var num = new NumericUpDown { DecimalPlaces = decimals, Increment = (decimal)s.Step, Minimum = (decimal)s.Min, Maximum = (decimal)s.Max, Width = 80, Anchor = AnchorStyles.Left };
        bool sync = false;
        bar.Scroll += (o, e) => { if (sync) return; sync = true; num.Value = (decimal)Math.Round(s.Min + bar.Value * s.Step, decimals); sync = false; };
        num.ValueChanged += (o, e) => {
            if (!sync) { sync = true; bar.Value = s.StepIndex((double)num.Value); sync = false; }
            if (!loading) WriteValue(s, ((double)num.Value).ToString(CultureInfo.InvariantCulture));
        };
        reloaders.Add(() => {
            // Out-of-range values in the file are shown clamped; nothing is written until you change it.
            double v = Math.Max(s.Min, Math.Min(s.Max, Parse(Get(s))));
            num.Value = (decimal)Math.Round(v, decimals);
            bar.Value = s.StepIndex(v);
        });
        extra = num;
        return bar;
    }

    // ffxigraphics.defaults.ini next to this program: the values "Defaults for this tab" restores (written by
    // "Save as defaults"); without it the built-in defaults apply.
    string DefaultsFile() { return Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "ffxigraphics.defaults.ini"); }

    void LoadDefaults() {
        string f = DefaultsFile();
        if (!File.Exists(f)) return;
        foreach (Setting st in AllSettings()) { string v = Ini.Read(f, st.Section, st.Key); if (!string.IsNullOrEmpty(v)) st.Default = v; }
    }

    void SaveDefaults() {
        string f = DefaultsFile();
        foreach (Setting st in AllSettings()) { string v = Get(st); Ini.Write(f, st.Section, st.Key, v); st.Default = v; }
        status.Text = "Current values saved as defaults: " + f;
    }

    // The value in the first ini we found, or the default when it's missing or empty there.
    string Get(Setting s) {
        string v = files.Count > 0 ? Ini.Read(files[0], s.Section, s.Key) : null;
        return string.IsNullOrEmpty(v) ? s.Default : v;
    }

    // Always the invariant culture: the ini uses '.' for decimals whatever Windows is set to. Junk reads as 0.
    static double Parse(string v) {
        double d;
        return double.TryParse(v, NumberStyles.Float, CultureInfo.InvariantCulture, out d) ? d : 0;
    }

    void WriteValue(Setting s, string value) {
        foreach (string f in files) Ini.Write(f, s.Section, s.Key, value);
        status.Text = string.Format("[{0}] {1} = {2}  ({3})", s.Section, s.Key, value, s.Live ? "applies now" : "applies at next game start");
    }

    void LoadAll() {
        loading = true;
        foreach (Action a in reloaders) a();
        loading = false;
    }

    [DllImport("user32")] static extern bool SetProcessDPIAware();

    [STAThread]
    static void Main() {
        // Without this Windows bitmap-stretches the window on high-DPI screens and the text goes blurry.
        // The call is missing before Vista, hence the try.
        try { SetProcessDPIAware(); } catch { }
        Application.EnableVisualStyles();
        Application.Run(new MainForm());
    }
}
