// Prüft die C#-Bindings: Fehler mit Grund, Busy bei zweitem Kontext, Uhr, sys.info.
// Die Bibliothek nhal_shared muss im Suchpfad liegen (NHAL_LIB_DIR oder neben dem Programm).
using System.Runtime.InteropServices;
using Nhal;

var dir = Environment.GetEnvironmentVariable("NHAL_LIB_DIR");
if (dir is not null)
    NativeLibrary.SetDllImportResolver(typeof(Context).Assembly, (name, _, _) =>
    {
        var file = OperatingSystem.IsWindows() ? $"{name}.dll" : OperatingSystem.IsMacOS() ? $"lib{name}.dylib" : $"lib{name}.so";
        return NativeLibrary.Load(Path.Combine(dir, file));
    });

int failures = 0;
void Check(bool ok, string what) { if (!ok) { Console.Error.WriteLine($"csharp_test: {what} fehlgeschlagen"); ++failures; } }

Check(Library.FeatureId("time.monotonic") == 0xf84053ceu, "Feature-ID wie im Generator");
Check(Library.Platform.Length > 0, "Plattformname");

try { using var bad = new Context(Request.Need("time.monotonic", 99)); Check(false, "Version 99 abgelehnt"); }
catch (NhalException e) { Check(e.Feature == "time.monotonic" && e.Reason.Length > 0, "Fehler nennt Feature und Grund"); }

using (var ctx = new Context(Request.Need("time.monotonic", 1), Request.Want("sys.info", 1), Request.Want("sys.process", 1), Request.Want("gibt.es.nicht", 1),
                             Request.Want("fs.file", 1), Request.Want("compute.tensor_basic", 1), Request.Want("net.tls", 1),
                             Request.Want("fs.async_read", 2), Request.Want("fs.nworld", 1), Request.Want("text.truetype", 1),
                             Request.Want("net.resolve", 1), Request.Want("net.socket_tcp", 1), Request.Want("sys.shell", 1),
                             Request.Want("net.socket_udp", 1), Request.Want("fs.async_write", 1), Request.Want("audio.decode", 1),
                             Request.Want("ipc.local_socket", 1), Request.Want("proc.spawn", 1), Request.Want("net.websocket", 1),
                             Request.Want("sys.crash_report", 1), Request.Want("thread.scheduler", 1),
                             Request.Want("window.basic", 1), Request.Want("input.state", 1),
                             Request.Want("input.gamepad", 1), Request.Want("input.actions", 1),
                             Request.Want("audio.mixer", 1), Request.Want("audio.output", 1), Request.Want("audio.input", 1),
                             Request.Want("gfx.device", 2), Request.Want("compute.tensor_gpu", 1), Request.Want("gfx.buffer_address", 1), Request.Want("gfx.atomics64", 1),
                             Request.Want("gfx2d.batch", 1), Request.Want("ui.basic", 1),
                             Request.Want("gfx.allocator", 1),
                             Request.Want("gfx.mesh_shader", 1),
                             Request.Want("gfx.raytracing", 1),
                             Request.Want("sys.random", 1), Request.Want("time.calendar", 1), Request.Want("sys.stop_request", 1),
                             Request.Want("sys.library", 1), Request.Want("net.poll", 1), Request.Want("net.http", 1)))
{
    try { using var second = new Context(Request.Need("time.monotonic", 1)); Check(false, "zweiter Kontext"); }
    catch (NhalException e) { Check(e.Code == Code.Busy, "zweiter Kontext liefert Busy"); }

    var clock = ctx.Clock;
    Check(clock is not null, "time.monotonic aktiv");
    if (clock is not null)
    {
        var a = clock.NowNs;
        Thread.Sleep(5);
        var b = clock.NowNs;
        Check(b > a && b - a >= 4_000_000, "Uhr läuft");
        Check(clock.ResolutionNs > 0, "Auflösung");
    }
    var info = ctx.Query("time.monotonic");
    Check(info is { Active: true, Version: 1 }, "query");
    var si = ctx.SystemInfo;
    if (si is not null)
    {
        Check(si.OsName.Length > 0 && si.LogicalCores >= 1 && si.MemoryBytes > 0, "sys.info");
        Console.WriteLine($"csharp_test: {si.OsName} {si.OsVersion} {si.Arch}, {si.LogicalCores} Kerne");
    }
    if (ctx.ResidentBytes is ulong rbBefore)
    {
        var block = new byte[64 << 20];
        for (int i = 0; i < block.Length; i += 4096) block[i] = 1;
        var rbAfter = ctx.ResidentBytes ?? 0;
        Check(rbBefore >= 256u << 10 && rbAfter > rbBefore + (32u << 20), "sys.process wächst mit belegtem Speicher");
        Console.WriteLine($"csharp_test: sys.process {rbBefore >> 20} MiB -> {rbAfter >> 20} MiB");
        GC.KeepAlive(block);
    }
    var fs = ctx.Files;
    if (fs is not null)
    {
        var tmp = Path.Combine(Path.GetTempPath(), $"nhal-cs-{Environment.ProcessId}").Replace('\\', '/');
        fs.MakeDir(tmp);
        var file = tmp + "/daten.bin";
        fs.WriteAll(file, "Hallo aus C#"u8);
        Check(System.Text.Encoding.UTF8.GetString(fs.ReadAll(file)) == "Hallo aus C#", "lesen/schreiben");
        var st = fs.Stat(file);
        Check(st.Exists && !st.IsDir && st.Size == 12, "stat");
        using (var f = fs.Open(file, OpenFlags.Read))
        {
            Check(f.Seek(6, SeekOrigin.Begin) == 6, "seek");
            var buf = new byte[3];
            Check(f.Read(buf) == 3 && System.Text.Encoding.UTF8.GetString(buf) == "aus", "read nach seek");
        }
        Check(fs.ListDir(tmp).Select(e => e.Name).SequenceEqual(new[] { "daten.bin" }), "list_dir");
        try { fs.Open(tmp + "/fehlt", OpenFlags.Read).Dispose(); Check(false, "fehlende Datei"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "fehlende Datei liefert NotFound"); }
        fs.WriteAll(file + ".neu", "neuer Stand"u8);   // sicher speichern: Zwischendatei, dann Rename
        fs.Rename(file + ".neu", file);
        Check(System.Text.Encoding.UTF8.GetString(fs.ReadAll(file)) == "neuer Stand" && !fs.Stat(file + ".neu").Exists,
              "rename ersetzt");
        if (fs.HasExt)
        {
            fs.SyncDir(tmp);
            fs.SetMode(file, 0x124); // 0444
            Check((fs.GetMode(file) & 0x92) == 0, "schreibgeschützt");
            fs.SetMode(file, 0x1A4); // 0644
            Check((fs.GetMode(file) & 0x80) != 0, "wieder beschreibbar");
            try
            {
                fs.MakeLink("daten.bin", tmp + "/verweis");
                Check(fs.IsLink(tmp + "/verweis") && !fs.IsLink(file) && fs.ReadLink(tmp + "/verweis") == "daten.bin", "Link");
                fs.Remove(tmp + "/verweis");
            }
            catch (NhalException e) { Check(e.Code == Code.Unavailable, $"Link ohne Recht ({e.Code})"); }
            using (var f = fs.Open(file, OpenFlags.Read | OpenFlags.Write))
            {
                f.Lock(true, false);
                f.Unlock();
                f.Lock(false, true);
            }
            Console.WriteLine("csharp_test: fs.file – sync_dir, Rechte, Link, Sperren");
        }
        fs.Remove(file);
        fs.Remove(tmp);
        Check(!fs.Stat(tmp).Exists, "remove");
        Console.WriteLine("csharp_test: fs.file – schreiben, lesen, seek, stat, list_dir, rename, remove");
    }
    var ts = ctx.Tensors;
    if (ts is not null)
    {
        var a = new Tensor(new uint[] { 2, 3 }, new float[] { 1, 2, 3, 4, 5, 6 });
        var b = new Tensor(new uint[] { 3, 2 }, new float[] { 1, 0, 0, 1, 1, 1 });
        var c = ts.Matmul(a, b);
        Check(c.Shape.SequenceEqual(new uint[] { 2, 2 }) && c.Data.SequenceEqual(new float[] { 4, 5, 10, 11 }), "matmul");
        var r = ts.Relu(ts.Add(c, new Tensor(new uint[] { 2 }, new float[] { -4, -6 })));
        Check(r.Data.SequenceEqual(new float[] { 0, 0, 6, 5 }), "add + relu");
        Check(Math.Abs(ts.Softmax(new Tensor(new uint[] { 2 }, new float[] { 0, 0 })).Data[0] - 0.5f) < 1e-6f, "softmax");
        Check(ts.SumLast(a).Data.SequenceEqual(new float[] { 6, 15 }), "sum_last");
        try { ts.Matmul(a, a); Check(false, "falsche Form"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "falsche Form liefert InvalidArgument"); }
        Check(ts.Sub(c, new Tensor(new uint[] { 2 }, new float[] { -4, -6 })).Data.SequenceEqual(new float[] { 8, 11, 14, 17 }), "sub");
        Check(ts.Div(c, new Tensor(new uint[] { 1 }, new float[] { 2 })).Data.SequenceEqual(new float[] { 2, 2.5f, 5, 5.5f }), "div");
        var z = new Tensor(new uint[] { 3 }, new float[] { 0, 1, -1 });
        Check(ts.Sigmoid(z).Data[0] == 0.5f, "sigmoid");
        var th = ts.Tanh(z);
        Check(Math.Abs(th.Data[1] - 0.7615942f) < 1e-6f && th.Data[2] == -th.Data[1], "tanh");
        Check(Math.Abs(ts.Gelu(z).Data[1] - 0.841192f) < 1e-5f, "gelu");
        Check(Math.Abs(ts.LayerNorm(new Tensor(new uint[] { 1, 4 }, new float[] { 1, 2, 3, 4 }), 0).Data[0] + 1.3416408f) < 1e-5f, "layer_norm");
        Check(ts.MaxLast(a).Data.SequenceEqual(new float[] { 3, 6 }), "max_last");
        var tr = ts.Transpose(a);
        Check(tr.Shape.SequenceEqual(new uint[] { 3, 2 }) && tr.Data.SequenceEqual(new float[] { 1, 4, 2, 5, 3, 6 }), "transpose");
        Console.WriteLine("csharp_test: compute.tensor_basic – matmul, add, relu, softmax, sum_last, sub, div, sigmoid, tanh, gelu, layer_norm, max_last, transpose");
    }
    var tls = ctx.Tls;
    if (tls is not null)
    {
        try { tls.Connect("", 443).Dispose(); Check(false, "leerer Name"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "leerer Name liefert InvalidArgument"); }
        try { tls.Connect("gibt-es-nicht.invalid", 443).Dispose(); Check(false, "unbekannter Rechner"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "unbekannter Rechner liefert NotFound"); }
        try
        {
            using var s = tls.Connect("127.0.0.1", 1, null, "localhost");
            Code got = Code.Busy;
            for (int i = 0; i < 1000 && got == Code.Busy; ++i)
            {
                try { s.State(); got = Code.Ok; }
                catch (NhalException e) { got = e.Code; }
                if (got == Code.Busy) { try { s.Wait(false, true, 10_000_000); } catch (NhalException) { } }
            }
            Check(got == Code.Unavailable && s.Version == 0, "abgelehnter Port liefert Unavailable");
        }
        catch (NhalException e) { Check(e.Code == Code.Unavailable, "abgelehnter Port sofort Unavailable"); }
        Console.WriteLine("csharp_test: net.tls – Fehlerwege (leerer Name, unbekannter Rechner, abgelehnter Port)");
        TlsServer(tls);
    }
    var files = ctx.Files;
    var rd = ctx.Reader;
    if (files is not null && rd is not null)
    {
        var path = Path.Combine(Path.GetTempPath(), $"nhal-cs-{Environment.ProcessId}.bin");
        files.WriteAll(path, "0123456789"u8);
        Check(rd.Read(path, 3, 4).AsSpan().SequenceEqual("3456"u8), "fs.async_read Bereich");
        Check(rd.Read(path, 8, 10).AsSpan().SequenceEqual("89"u8), "fs.async_read kürzer am Ende");
        try { rd.Read(path + ".fehlt", 0, 4); Check(false, "fehlende Datei"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "fehlende Datei liefert NotFound"); }
        files.Remove(path);
        Console.WriteLine($"csharp_test: fs.async_read – Bereiche lesen ({rd.IoThreads} I/O-Threads)");
    }
    var worlds = ctx.Worlds;
    if (worlds is not null && files is not null)
    {
        var path = Path.Combine(Path.GetTempPath(), $"nhal-cs-{Environment.ProcessId}.nworld");
        using (var wr = worlds.Create(path))
        {
            wr.Add("kachel/0_0", 0, "Gras"u8);
            wr.Add(null, 42, "ohne Namen"u8);
            wr.Finish();
        }
        var k = worlds.Key("kachel/0_0");
        ulong at;
        using (var w = worlds.Open(path))
        {
            var es = w.Entries;
            Check(es.Count == 2 && es[0].Key < es[1].Key, "nworld Index sortiert");
            Check(w.Find(k)?.Name == "kachel/0_0", "nworld Name");
            Check(w.Read(k).AsSpan().SequenceEqual("Gras"u8), "nworld lesen mit Namen");
            Check(w.Read(42).AsSpan().SequenceEqual("ohne Namen"u8), "nworld lesen ohne Namen");
            Check(w.Find(7) is null, "nworld fehlender Schlüssel");
            try { w.Read(7); Check(false, "nworld fehlender Teil"); }
            catch (NhalException e) { Check(e.Code == Code.NotFound, "nworld fehlender Teil liefert NotFound"); }
            at = w.Find(k)!.Offset;
        }
        Check(worlds.Crc32c("123456789"u8) == 0xE3069283u, "CRC-32C");
        var bytes = files.ReadAll(path);
        bytes[at] ^= 1;
        files.WriteAll(path, bytes);
        using (var w = worlds.Open(path))
        {
            try { w.Read(k); Check(false, "verfälschter Teil"); }
            catch (NhalException e) { Check(e.Code == Code.Io, "verfälschter Teil liefert Io"); }
        }
        files.Remove(path);
        Console.WriteLine("csharp_test: fs.nworld – schreiben, Index, lesen, Prüfsumme");
    }
    var fonts = ctx.Fonts;
    if (fonts is not null)
    {
        try { fonts.Load("kein Font"u8).Dispose(); Check(false, "kein Font"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "kein Font liefert InvalidArgument"); }
        using var f = fonts.Load(File.ReadAllBytes(Path.Combine(AppContext.BaseDirectory, "nhal_test.ttf")));
        var a = f.GlyphIndex('A');
        Check(a == 1 && f.GlyphIndex('Z') == 0, "glyph_index");
        var s = f.ScaleForPixelHeight(20);
        Check(Math.Abs(s - 0.02f) < 1e-6f && Math.Abs(f.Metrics(s).Ascent - 16) < 1e-4f, "Maßstab und Maße");
        var (g, px) = f.Rasterize(a, s);
        Check(g is { X0: 0, Y0: -10, X1: 10, Y1: 0 } && Math.Abs(g.Advance - 12) < 1e-4f && px.Length == 100 && px.All(v => v == 255), "rastern");
        Check(f.Shape("AZA").SequenceEqual(new[] { (1u, 0u), (0u, 1u), (1u, 2u) }), "shape");
        var axes = f.Axes();
        Check(axes.Count == 1 && axes[0].Tag == Fonts.Tag("wght") && axes[0].Min == 100 && axes[0].Max == 900, "Achsen");
        f.SetVariation((Fonts.Tag("wght"), 900));
        var gv = f.GlyphInfo(a, 1);
        Check(gv.X1 == 800 && gv.Advance == 900, "Variation wght 900");
        f.SetVariation();
        Check(f.GlyphInfo(a, 1).X1 == 500, "zurück zum Standard");
        Console.WriteLine("csharp_test: text.truetype – laden, Maße, rastern, shape, Achsen und Variation");
    }
    if (ctx.Resolver is { } res && ctx.Tcp is { } tcp)
    {
        try { res.Resolve("gibt-es-nicht.invalid", 80); Check(false, "unbekannter Name"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "unbekannter Name liefert NotFound"); }
        var local = res.Resolve("localhost", 0, Family.V4);
        Check(local.Count > 0 && local.All(a => a.Family == Family.V4 && a.Bytes[0] == 127), "localhost auflösen");
        Check(tcp.Parse(tcp.Format(local[0])) == local[0], "Adresse als Text hin und zurück");
        try { tcp.Parse("kein Text"); Check(false, "kaputte Adresse"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "kaputte Adresse liefert InvalidArgument"); }

        using var server = tcp.Listen(local[0]);
        var bound = server.LocalAddress;
        Check(bound.Port != 0, "Port vom System");
        try { server.Accept().Connection.Dispose(); Check(false, "accept ohne Gegenstelle"); }
        catch (NhalException e) { Check(e.Code == Code.Busy, "accept ohne Gegenstelle liefert Busy"); }
        using var client = tcp.Connect(bound);
        Check(server.Wait(true, false, 5_000_000_000).Readable, "Server meldet wartende Verbindung");
        var (conn, peer) = server.Accept();
        using (conn)
        {
            Check(peer.Port == client.LocalAddress.Port, "Gegenstelle");
            client.Wait(false, true, 5_000_000_000);
            client.Connected();
            client.SetNodelay(true);
            Check(client.Send("hallo nhal"u8) == 10, "senden");
            client.ShutdownSend();
            var got = new List<byte>();
            var buf = new byte[64];
            for (int i = 0; i < 500; ++i)
            {
                try { int n = conn.Recv(buf); got.AddRange(buf.Take(n)); }
                catch (NhalException e) when (e.Code == Code.Busy) { try { conn.Wait(true, false, 10_000_000); } catch (NhalException) { } }
                catch (NhalException e) { Check(e.Code == Code.Unavailable, "Ende nach ShutdownSend"); break; }
            }
            Check(got.SequenceEqual("hallo nhal"u8.ToArray()), "empfangen");
            Check(conn.PeerAddress == client.LocalAddress, "peer_address");
        }
        Console.WriteLine("csharp_test: net.resolve, net.socket_tcp – localhost, Text, Server, Verbindung, senden, Ende");
    }
    if (ctx.Resolver is { } r2 && ctx.Udp is { } udp)
    {
        var local = r2.Resolve("localhost", 0, Family.V4)[0];
        using var ua = udp.Open(local);
        using var ub = udp.Open(local);
        var (aa, ba) = (ua.LocalAddress, ub.LocalAddress);
        Check(aa.Port != 0 && ba.Port != 0 && aa.Port != ba.Port, "UDP-Ports vom System");
        Check(udp.Parse(udp.Format(ba)) == ba, "UDP-Adresse als Text");
        Check(ub.RecvFrom(64) is null, "noch nichts da: kein Fehler");
        ua.SendTo(ba, "ping"u8);
        ua.SendTo(ba, "zu lang fuer vier"u8);
        Check(ub.Wait(5000), "UDP warten");
        var d1 = ub.RecvFrom(64);
        Check(d1 is not null && d1.Data.AsSpan().SequenceEqual("ping"u8) && !d1.Truncated && d1.From == aa, "UDP empfangen");
        Check(ub.Wait(5000), "UDP warten 2");
        var d2 = ub.RecvFrom(4);
        Check(d2 is not null && d2.Data.AsSpan().SequenceEqual("zu l"u8) && d2.Truncated, "UDP abgeschnitten");
        Console.WriteLine("csharp_test: net.socket_udp – zwei Sockets, senden, warten, empfangen, abgeschnitten");
    }
    if (ctx.Writer is { } aw && ctx.Files is { } files2)
    {
        var path = Path.Combine(Path.GetTempPath(), $"nhal-cs-{Environment.ProcessId}.w").Replace('\\', '/');
        Check(aw.Write(path, 0, "0123456789"u8, create: true, truncate: true) == 10, "schreiben mit Anlegen");
        Check(aw.Write(path, 4, "xy"u8) == 2, "an Stelle schreiben");
        Check(files2.ReadAll(path).AsSpan().SequenceEqual("0123xy6789"u8), "Inhalt nach dem Schreiben");
        try { aw.Write(path + ".ordner/fehlt", 0, "a"u8, create: true); Check(false, "fehlender Ordner"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "fehlender Ordner liefert NotFound"); }
        files2.Remove(path);
        Console.WriteLine($"csharp_test: fs.async_write – anlegen, kürzen, an Stelle schreiben ({aw.IoThreads} I/O-Thread)");
    }
    if (ctx.Decoder is { } dec)
    {
        // WAV, 16 Bit, Stereo, 8000 Hz, 5 Frames: links k * 4096, rechts -k * 4096
        var wav = new List<byte>();
        void U32(uint v) => wav.AddRange(BitConverter.GetBytes(v));
        void U16(ushort v) => wav.AddRange(BitConverter.GetBytes(v));
        wav.AddRange("RIFF"u8.ToArray()); U32(36 + 20); wav.AddRange("WAVEfmt "u8.ToArray()); U32(16);
        U16(1); U16(2); U32(8000); U32(32000); U16(4); U16(16); wav.AddRange("data"u8.ToArray()); U32(20);
        for (short k = 0; k < 5; ++k) { wav.AddRange(BitConverter.GetBytes((short)(k * 4096))); wav.AddRange(BitConverter.GetBytes((short)(-k * 4096))); }
        var bytes = wav.ToArray();
        var probed = dec.Probe(bytes);
        Check(probed is { Container: Container.Wav, SampleRate: 8000, Channels: 2, BitsPerSample: 16, Frames: 5 }, "audio probe");
        var (_, pcm) = dec.Decode(bytes);
        Check(pcm.Length == 10 && Math.Abs(pcm[2] - 0.125f) < 1e-6f && Math.Abs(pcm[3] + 0.125f) < 1e-6f, "audio decode");
        try { dec.Probe("kein Audio"u8); Check(false, "kein Audio"); }
        catch (NhalException e) { Check(e.Code is Code.Unsupported or Code.InvalidArgument, "kein Audio liefert Fehler"); }
        using (var st = dec.Stream(bytes))
        {
            Check(st.Read(2).SequenceEqual(pcm[..4]) && st.Tell == 2, "Strom lesen");
            st.Seek(4);
            Check(st.Read(8).SequenceEqual(pcm[8..]) && st.Read(8).Length == 0, "Strom seek und Ende");
        }
        Console.WriteLine("csharp_test: audio.decode – probe, decode, Strom mit read, tell und seek (WAV)");
    }
    if (ctx.Ipc is { } ipc)
    {
        var name = $"nhal-cs-{Environment.ProcessId}";
        try { ipc.Connect(name).Dispose(); Check(false, "niemand lauscht"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "niemand lauscht liefert NotFound"); }
        using var server = ipc.Listen(name);
        try { ipc.Listen(name).Dispose(); Check(false, "Name belegt"); }
        catch (NhalException e) { Check(e.Code == Code.Busy, "Name belegt liefert Busy"); }
        var client = ipc.Connect(name);
        Check(server.Wait(true, false, 5_000_000_000).Readable, "Server meldet Verbindung");
        using var conn = server.Accept();
        try { client.Wait(false, true, 5_000_000_000); } catch (NhalException) { }
        Check(client.Send("hallo"u8) == 5, "IPC senden");
        client.Dispose();
        var got = new List<byte>();
        var buf = new byte[16];
        for (int i = 0; i < 500; ++i)
        {
            try { int n = conn.Recv(buf); got.AddRange(buf.Take(n)); }
            catch (NhalException e) when (e.Code == Code.Busy) { try { conn.Wait(true, false, 10_000_000); } catch (NhalException) { } }
            catch (NhalException e) { Check(e.Code == Code.Unavailable, "IPC Ende"); break; }
        }
        Check(got.SequenceEqual("hallo"u8.ToArray()), "IPC empfangen");
        Console.WriteLine("csharp_test: ipc.local_socket – Name frei, belegt, verbinden, senden, Ende");
    }
    if (ctx.Processes is { } procs)
    {
        bool win = OperatingSystem.IsWindows();
        var (shell, flag) = win ? ("cmd", "/c") : ("sh", "-c");
        var script = win ? "echo %NHAL_CS_X%& exit 5" : "echo \"$NHAL_CS_X\"; exit 5";
        using (var p = procs.Spawn(shell, new[] { flag, script },
                   new SpawnOptions { Env = new[] { "NHAL_CS_X=a b" }, Flags = ProcFlags.SearchPath | ProcFlags.PipeStdout }))
        {
            Check(p.Pid != 0, "Prozess-ID");
            var text = System.Text.Encoding.UTF8.GetString(p.ReadToEnd(ProcStream.Stdout, 10_000_000_000)).TrimEnd();
            Check(text == "a b", $"Ausgabe mit Umgebung ({text})");
            Check(p.Wait(false, false, true, 10_000_000_000).Exited, "Ende gemeldet");
            Check(p.Status()?.ExitCode == 5, "Exit-Code 5");
        }
        try { procs.Spawn("nhal-gibt-es-nicht", Array.Empty<string>(), new SpawnOptions { Flags = ProcFlags.SearchPath }).Dispose(); Check(false, "fehlendes Programm"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "fehlendes Programm liefert NotFound"); }
        using (var p = procs.Spawn(shell, new[] { flag, win ? "ping -n 30 127.0.0.1 >NUL" : "sleep 30" }, new SpawnOptions { Flags = ProcFlags.SearchPath }))
        {
            Check(p.Status() is null, "läuft noch");
            p.Terminate(true);
            Check(p.Wait(false, false, true, 10_000_000_000).Exited && p.Status() is not null, "hart beendet");
        }
        Console.WriteLine("csharp_test: proc.spawn – Shell mit Umgebung und Exit-Code, fehlendes Programm, hart beendet");
    }
    if (ctx.SecureRandom is { } rnd)
    {
        var (a, b) = (new byte[32], new byte[32]);
        rnd.Fill(a);
        rnd.Fill(b);
        Check(!a.AsSpan().SequenceEqual(b), "Zufall unterscheidet sich");
        Check(Enumerable.Range(0, 100).All(_ => rnd.Below(6) < 6), "Below(6) < 6");
        try { rnd.Below(0); Check(false, "Below(0)"); } catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "Below(0) abgelehnt"); }
        Console.WriteLine("csharp_test: sys.random – Fill, Below");
    }
    if (ctx.Calendar is { } cal)
    {
        var d = cal.ToUtc(1_798_761_599_000_000_000);
        Check((d.Year, d.Month, d.Day, d.Hour, d.Minute, d.Second, d.Weekday, d.Yearday) == (2026, 12, 31, 23, 59, 59, 4, 365), "2026-12-31 UTC");
        Check(cal.FromFields(new CalendarTime(2026, 12, 31, 23, 59, 59)) == 1_798_761_599_000_000_000, "aus Feldern");
        long now = cal.Now();
        var local = cal.ToLocal(now);
        Check(cal.FromFields(local) == now, "Ortszeit hin und zurück");
        Console.WriteLine($"csharp_test: time.calendar – UTC, Felder, Ortszeit (Versatz {local.UtcOffsetS} s)");
    }
    if (ctx.StopRequests is { } stop)
    {
        Check((stop.Supported & StopReason.Interrupt) != 0, "Strg+C unterstützt");
        stop.Enable(StopReason.Interrupt);
        Check(stop.Take() == StopReason.None && stop.Wait(1_000_000) is null, "nichts angekommen");
        stop.Disable(StopReason.Interrupt);
        Console.WriteLine($"csharp_test: sys.stop_request – unterstützt {stop.Supported}");
    }
    if (ctx.Libraries is { } libs)
    {
        var name = libs.FileName("plugin");
        Check(name.Contains("plugin") && name.Length > 6, $"Dateiname {name}");
        try { libs.Open("nhal-gibt-es-nicht-xyz").Dispose(); Check(false, "fehlende Bibliothek"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "fehlende Bibliothek liefert NotFound"); }
        Console.WriteLine($"csharp_test: sys.library – {name}, fehlende Bibliothek");
    }
    if (ctx.Polls is { } polls && ctx.Resolver is { } r4 && ctx.Tcp is { } tcp4)
    {
        using var server = tcp4.Listen(r4.Resolve("localhost", 0, Family.V4)[0]);
        using var poller = polls.Create();
        poller.Add(server, true, false, 7);
        try { poller.Wait(4, 1_000_000); Check(false, "Zeit um"); } catch (NhalException e) { Check(e.Code == Code.Busy, "Wait: Zeit um"); }
        using var client = tcp4.Connect(server.LocalAddress);
        var ev = poller.Wait(4, 5_000_000_000);
        Check(ev.Length == 1 && ev[0].Key == 7 && ev[0].Readable, "Server lesbar");
        poller.Remove(server);
        var waker = new System.Threading.Thread(() => { System.Threading.Thread.Sleep(20); poller.Wake(); });
        waker.Start();
        Check(poller.Wait(4, 5_000_000_000).Length == 0, "aus anderem Thread geweckt");
        waker.Join();
        Console.WriteLine("csharp_test: net.poll – Server lesbar, Zeit um, geweckt");
    }
    if (ctx.Http is { } http)
    {
        var listener = new System.Net.Sockets.TcpListener(System.Net.IPAddress.Loopback, 0);
        listener.Start();
        int port = ((System.Net.IPEndPoint)listener.LocalEndpoint).Port;
        var srv = new System.Threading.Thread(() =>
        {
            for (int i = 0; i < 3; ++i)
            {
                using var c = listener.AcceptTcpClient();
                var st = c.GetStream();
                var req = new List<byte>();
                var buf = new byte[1024];
                while (!System.Text.Encoding.ASCII.GetString(req.ToArray()).Contains("\r\n\r\n")) { int n = st.Read(buf); if (n == 0) break; req.AddRange(buf[..n]); }
                var text = System.Text.Encoding.ASCII.GetString(req.ToArray());
                var reply = text.StartsWith("GET /weiter ")
                    ? "HTTP/1.1 302 Found\r\nLocation: /ziel\r\nContent-Length: 0\r\n\r\n"
                    : "HTTP/1.1 200 OK\r\nX-Test: ja\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhallo\r\n4\r\n c#!\r\n0\r\n\r\n";
                st.Write(System.Text.Encoding.ASCII.GetBytes(reply));
            }
        });
        srv.Start();
        var (code, body) = http.Get($"http://127.0.0.1:{port}/weiter", 10_000_000_000);
        Check(code == 200 && System.Text.Encoding.ASCII.GetString(body) == "hallo c#!", $"Weiterleitung und chunked ({code})");
        using (var r = http.Start(new HttpRequest($"http://127.0.0.1:{port}/") { Headers = new[] { "X-A: 1" } }))
        {
            Check(System.Text.Encoding.ASCII.GetString(r.ReadToEnd(10_000_000_000)) == "hallo c#!", "Inhalt");
            Check(r.Header("x-TEST") == "ja" && r.Header("fehlt") is null, "Kopfzeile");
            Check(r.Headers().Any(h => h.Name == "x-test" && h.Value == "ja"), "alle Kopfzeilen");
        }
        srv.Join();
        listener.Stop();
        try { http.Start(new HttpRequest("ftp://x/")).Dispose(); Check(false, "falsche URL"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "falsche URL abgelehnt"); }
        Console.WriteLine("csharp_test: net.http – Weiterleitung, chunked, Kopfzeilen, falsche URL");
    }
    if (ctx.Processes is { } procsPty && procsPty.HasPty && !OperatingSystem.IsWindows())
    {
        using var p = procsPty.Spawn("sh", new[] { "-c", "stty size" }, new SpawnOptions { Flags = ProcFlags.Pty | ProcFlags.SearchPath, PtyCols = 100, PtyRows = 30 });
        var text = System.Text.Encoding.UTF8.GetString(p.ReadToEnd(ProcStream.Stdout, 10_000_000_000));
        Check(text.Contains("30 100"), $"Pseudo-Terminal 100 × 30 ({text.Trim()})");
        Console.WriteLine("csharp_test: proc.spawn – Pseudo-Terminal 100 × 30");
    }
    if (ctx.WebSockets is { } wsf && ctx.Resolver is { } r3 && ctx.Tcp is { } tcp3)
    {
        try { wsf.Connect("http://localhost/").Dispose(); Check(false, "falsches Schema"); }
        catch (NhalException) { }
        // Gegenstelle: eigener TCP-Server, der den Handshake liest und dann auflegt.
        using var server = tcp3.Listen(r3.Resolve("localhost", 0, Family.V4)[0]);
        using var ws = wsf.Connect($"ws://{tcp3.Format(server.LocalAddress)}/pfad");
        TcpSocket? conn = null;
        var req = new List<byte>();
        var buf = new byte[512];
        for (int i = 0; i < 500 && !System.Text.Encoding.ASCII.GetString(req.ToArray()).Contains("\r\n\r\n"); ++i)
        {
            ws.Wait(1);
            if (conn is null) { try { conn = server.Accept().Connection; } catch (NhalException) { } continue; }
            try { int n = conn.Recv(buf); req.AddRange(buf.Take(n)); }
            catch (NhalException e) when (e.Code == Code.Busy) { }
        }
        var handshake = System.Text.Encoding.ASCII.GetString(req.ToArray()).ToLowerInvariant();
        Check(handshake.StartsWith("get /pfad http/1.1\r\n") && handshake.Contains("upgrade: websocket"), "Handshake-Anfrage");
        conn?.Dispose();
        for (int i = 0; i < 500 && ws.State != WsState.Closed; ++i) ws.Wait(10);
        Check(ws.State == WsState.Closed && ws.CloseCode == 1006, "Abbruch ohne Close (1006)");
        try { ws.Recv(64); Check(false, "geschlossen und leer"); }
        catch (NhalException e) { Check(e.Code == Code.Unavailable, "geschlossen und leer liefert Unavailable"); }
        Console.WriteLine("csharp_test: net.websocket – falsches Schema, Handshake-Anfrage, Abbruch ohne Close (1006)");
    }
    if (ctx.CrashReports is { } cr)
    {
        var crashDir = Path.Combine(Path.GetTempPath(), $"nhal-cs-crash-{Environment.ProcessId}");
        Directory.CreateDirectory(crashDir);
        try { cr.Install(crashDir, "kein/name"); Check(false, "falscher App-Name"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "falscher App-Name liefert InvalidArgument"); }
        cr.Install(crashDir, "nhal-cs", "1.0");
        var report = cr.WriteReport("sollte nie passieren");
        var body = File.ReadAllText(report);
        Check(body.Contains("sollte nie passieren") && body.Contains("nhal-cs"), "Bericht ohne Absturz");
        Check(cr.Previous() is null, "nur Berichte früherer Läufe");
        cr.SetCoreDump(CoreDump.Off);
        Check(!cr.CoreDumpInfo().Enabled, "Speicherabzug aus");
        cr.SetCoreDump(CoreDump.System);
        cr.Uninstall();
        Directory.Delete(crashDir, true);
        Console.WriteLine("csharp_test: sys.crash_report – install, Bericht ohne Absturz, previous, Speicherabzug aus");
    }
    if (ctx.Scheduler is { } sch)
    {
        var order = new List<string>();
        var ta = sch.Submit(() => { lock (order) order.Add("a"); });
        var tb = sch.Submit(() => { lock (order) order.Add("b"); }, Priority.Low, ta);
        var tc = sch.Submit(() => { lock (order) order.Add("c"); }, Priority.High, ta, tb, TaskHandle.None);
        sch.Wait(tc);
        Check(sch.IsDone(ta) && sch.IsDone(tb) && sch.IsDone(tc) && sch.IsDone(TaskHandle.None), "Aufgaben fertig");
        Check(string.Join("", order) == "abc", "Reihenfolge durch Abhängigkeiten");
        long sum = 0;
        for (int i = 1; i <= 100; ++i) { int k = i; sch.Submit(() => Interlocked.Add(ref sum, k)); }
        sch.Submit(() => throw new InvalidOperationException("absichtlich"));
        sch.WaitAll();
        Check(Interlocked.Read(ref sum) == 5050 && sch.Capacity >= 100, "100 Aufgaben");
        Console.WriteLine($"csharp_test: thread.scheduler – Abhängigkeiten, 100 Aufgaben, Ausnahme abgefangen ({sch.WorkerCount} Worker)");
    }
    if (ctx.Windows is { } wins)
    {
        var sent = new Event[]
        {
            new(EventType.KeyDown) { Key = new KeyEvent(Key.A, Mods.Shift) },
            new(EventType.TextInput) { Text = "grüß" },
            new(EventType.MouseDown) { Mouse = new MouseEvent(3, 4, 0, 0, MouseButton.Right, 2, 1, Mods.None) },
            new(EventType.FileDrop) { Drop = new DropEvent("/daten/a b.txt", 1, 2, 0, 1) },
            new(EventType.Pen) { Pen = new PenEvent(7, PointerPhase.Move, 5, 6, 0.5f, 0.25f, -0.25f, true, false, 1) },
            new(EventType.Quit),
        };
        foreach (var e in sent) wins.PushEvent(e);
        try { wins.PushEvent(new Event(EventType.KeyDown) { Key = new KeyEvent((Key)9999, Mods.None) }); Check(false, "ungültige Taste"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "ungültige Taste liefert InvalidArgument"); }
        var back = new List<Event>();
        while (wins.NextEvent() is { } e) if (e.Synthetic) back.Add(e with { Time = 0 });
        Check(back.SequenceEqual(sent), "synthetische Ereignisse hin und zurück");
        Console.WriteLine("csharp_test: window.basic – synthetische Ereignisse (Taste, Text, Maus, Drop, Stift, Quit) hin und zurück");

        Window? win = null;
        try { win = wins.Create("NHAL – C#", 320, 200, WindowFlags.Resizable | WindowFlags.Hidden); }
        catch (NhalException e) when (e.Code == Code.Unavailable) { Console.WriteLine($"csharp_test: keine Fensteroberfläche – {e.Reason}"); }
        if (win is not null)
        {
            using (win)
            {
                var sz = win.Size;
                Check(sz.Width == 320 && sz.Height == 200 && sz.Scale >= 1, "Fenstergröße");
                win.SetTitle("NHAL – Titel");
                win.SetState(WindowState.Maximized);
                Check(win.State == WindowState.Maximized, "versteckt: Zustand gemerkt");
                win.SetState(WindowState.Normal);
                Check(win.State == WindowState.Normal, "Zustand zurück");
                Check(wins.KeyName(Key.F5) == "F5" && wins.KeyName(Key.Enter) == "Enter", "feste Tastennamen");
                var keyA = wins.KeyName(Key.A);
                Check(keyA.Length == 1, $"Tastenname A ({keyA})");
                Console.WriteLine($"csharp_test: window.basic – Zustand (versteckt gemerkt), Tastennamen (A = {keyA}, Y = {wins.KeyName(Key.Y)})");
                win.InjectKey(Key.W, true);
                win.InjectKey(Key.W, false);
                bool down = false;
                for (int i = 0; i < 200 && !down; ++i)
                {
                    wins.WaitEvents(10);
                    while (wins.NextEvent() is { } e)
                        down |= e.Type == EventType.KeyDown && e.Key?.Key == Key.W && e.Window == win.Id && !e.Synthetic;
                }
                Check(down, "KEY_DOWN W nach InjectKey");
                win.SetSize(400, 300);
                bool resized = false;
                for (int i = 0; i < 300 && !resized; ++i)
                {
                    wins.WaitEvents(10);
                    while (wins.NextEvent() is { } e)
                        resized |= e.Resize is { Width: 400, Height: 300 } r && e.Window == win.Id && r.PixelWidth >= 400;
                }
                Check(resized, "RESIZE auf 400×300");
                int frames = 0;
                wins.Run(() => ++frames < 3);
                Check(frames == 3, "Run mit 3 Bildern");
            }
            Console.WriteLine("csharp_test: window.basic – Fenster, Größe, Titel, InjectKey, SetSize mit RESIZE, Run (3 Bilder)");
        }
    }
    if (ctx.Input is { } inp)
    {
        Event KeyEv(Key k, bool down = true) => new(down ? EventType.KeyDown : EventType.KeyUp, 1) { Key = new KeyEvent(k, Mods.None) };
        inp.BeginFrame();
        inp.Feed(KeyEv(Key.Space));
        inp.Feed(new Event(EventType.MouseDown, 1) { Mouse = new MouseEvent(10, 20, 0, 0, MouseButton.Left, 1, 2, Mods.None) });
        inp.Feed(new Event(EventType.TextInput, 1) { Text = "hi" });
        inp.Feed(new Event(EventType.MouseWheel, 1) { Wheel = new WheelEvent(0, 1.5f, false, Mods.None, 10, 20) });
        Check(inp.KeyPressed(Key.Space) && inp.KeyDown(Key.Space) && !inp.KeyDown(Key.A), "Taste gedrückt");
        Check(inp.MousePressed(MouseButton.Left) && inp.MouseClicks(MouseButton.Left) == 2, "Doppelklick");
        Check(inp.MousePosition == (10, 20) && inp.Wheel == (0, 1.5f) && inp.Text == "hi", "Maus, Rad, Text");
        inp.BeginFrame();
        Check(inp.KeyDown(Key.Space) && !inp.KeyPressed(Key.Space) && inp.Text == "", "Flanken nur einen Frame");
        inp.Feed(KeyEv(Key.Space, false));
        Check(inp.KeyReleased(Key.Space) && !inp.KeyDown(Key.Space), "losgelassen");
        inp.Reset();
        Console.WriteLine("csharp_test: input.state – Tasten, Maus mit Doppelklick, Rad, Text, Flanken über zwei Frames");

        var pads = ctx.Gamepads;
        if (pads is not null)
        {
            pads.Poll();
            Check(pads.State(0) is not null && pads.State(99) is null, "Gamepad-Plätze");
            try { pads.Rumble(99, 1, 1, 100); Check(false, "Rumble auf Platz 99"); }
            catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "Rumble auf Platz 99"); }
            for (uint i = 0; i < 8; ++i)
            {
                if (pads.State(i)!.Connected) continue;
                Check(pads.Features(i) == GamepadFeatures.None, "leerer Platz ohne Fähigkeiten");
                try { pads.Rumble(i, 0.5f, 0.5f, 100); Check(false, "Rumble auf leerem Platz"); }
                catch (NhalException e) { Check(e.Code == Code.NotFound, "Rumble auf leerem Platz"); }
                break;
            }
            Console.WriteLine($"csharp_test: input.gamepad – {pads.ConnectedCount} verbunden, Plätze geprüft");
        }
        if (ctx.Actions is { } act)
        {
            act.LoadDefault();
            int jump = act.Find("jump")!.Value, moveX = act.Find("move_x")!.Value;
            Check(act.Find("gibt-es-nicht") is null, "unbekannte Aktion");
            int boost = act.Define("boost");
            Check(act.Define("boost") == boost && act.Name(boost) == "boost", "Aktion definieren");
            act.Bind(boost, new Binding.OnKey(Key.B), 0.5f);
            act.Bind(boost, new Binding.OnMouseWheelY());
            inp.BeginFrame();
            inp.Feed(KeyEv(Key.Space));
            inp.Feed(KeyEv(Key.D));
            inp.Feed(KeyEv(Key.B));
            act.Update(inp, pads);
            Check(act.Pressed(jump) && act.Down(jump) && act.Value(moveX) == 1 && act.Value(boost) == 0.5f, "Aktionswerte");
            Check(act.Down(boost) && act.Count >= 9, "Aktionen zählen");
            Console.WriteLine("csharp_test: input.actions – Standardbelegung, eigene Aktion mit Taste und Rad, Werte und Flanken");
        }
    }
    if (ctx.Mixers is { } mixers)
    {
        using var mixer = mixers.Create(48000, 2, 0, 2);
        var tone = Enumerable.Repeat(1.0f, 100).ToArray();
        uint voice = mixer.Play(tone, 1, 48000, new PlayOptions());
        Check(mixer.Playing(voice), "Stimme spielt");
        mixer.BusFilter(1, BusFilter.Lowpass, 2000, 0.707f);
        mixer.BusReverb(1, 0.5f, 0.5f, 0);
        mixer.BusVolume(0, 1);
        var outBuf = new float[2 * 256];
        var th = new Thread(() => mixer.Render(outBuf)); // Render-Seite auf eigenem Thread
        th.Start();
        th.Join();
        Check(outBuf.Any(x => x > 0.1f) && !mixer.Playing(voice), "Mischer liefert Signal, Stimme fertig");
        uint sv = mixer.StreamPlay(1, 48000, new PlayOptions());
        mixer.StreamQueue(sv, Enumerable.Repeat(0.5f, 32).ToArray(), 1);
        mixer.StreamQueue(sv, Enumerable.Repeat(0.5f, 32).ToArray(), 1);
        mixer.Render(new float[2 * 128]);
        Check(mixer.StreamPlayed(sv) == 2, "Strom mit zwei Puffern");
        mixer.Stop(sv);
        Console.WriteLine("csharp_test: audio.mixer – Stimme, Bus mit Filter und Hall, Rendern auf eigenem Thread, Strom mit zwei Puffern");
    }
    if (ctx.AudioOutputs is { } outs)
    {
        long calls = 0;
        try
        {
            var (stream, fmt) = outs.Open((samples, ch) => { samples.Clear(); Interlocked.Increment(ref calls); }, 0, 2);
            using (stream)
            {
                Check(fmt.SampleRate > 0 && fmt.Channels == 2, "Ausgabeformat");
                stream.Start();
                for (int i = 0; i < 200 && stream.FramesRendered == 0; ++i) Thread.Sleep(10);
                stream.Stop();
                Console.WriteLine($"csharp_test: audio.output – {fmt.SampleRate} Hz, {fmt.Channels} Kanäle, {stream.FramesRendered} Frames gerendert");
            }
        }
        catch (NhalException e) when (e.Code == Code.Unavailable) { Console.WriteLine($"csharp_test: audio.output – kein Gerät ({e.Reason})"); }
    }
    if (ctx.AudioInputs is { } ins)
    {
        // Nur öffnen, nie aufnehmen oder fragen: Das Mikrofon soll beim Testen nicht ungefragt angehen.
        try { ins.Open(device: "gibt-es-nicht"); Check(false, "unbekanntes Aufnahmegerät"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "unbekanntes Aufnahmegerät liefert NotFound"); }
        try
        {
            var (cap, fmt) = ins.Open();
            using (cap)
            {
                Check(fmt.Channels == 1 && fmt.SampleRate >= 8000 && fmt.BufferFrames >= 1024, "Aufnahmeformat");
                Check(cap.State == CaptureState.Stopped && cap.Available == 0 && cap.Dropped == 0 && cap.Read(new float[16]) == 0, "Aufnahme steht");
                Console.WriteLine($"csharp_test: audio.input – {ins.Devices().Length} Geräte, {fmt.SampleRate} Hz Mono, Erlaubnis {ins.Permission}");
            }
        }
        catch (NhalException e) when (e.Code == Code.Unavailable) { Console.WriteLine($"csharp_test: audio.input – kein Gerät ({e.Reason})"); }
    }
    if (ctx.Gpu is { } gpu)
    {
        bool ready = true;
        try { gpu.WaitReady(TimeSpan.FromSeconds(10)); }
        catch (NhalException e) { ready = false; Console.WriteLine($"csharp_test: gfx.device – kein Gerät ({e.Reason})"); }
        if (ready)
        {
            var src = new ShaderSource
            {
                Msl = "#include <metal_stdlib>\nusing namespace metal;\n" +
                      "kernel void double_it(device float* data [[buffer(0)]], uint id [[thread_position_in_grid]]) {\n" +
                      "    data[id] = data[id] * 2.0;\n}\n",
                Wgsl = "@group(0) @binding(0) var<storage, read_write> data: array<f32>;\n" +
                       "@compute @workgroup_size(64) fn double_it(@builtin(global_invocation_id) id: vec3<u32>) {\n" +
                       "    if (id.x < arrayLength(&data)) { data[id.x] = data[id.x] * 2.0; }\n}\n",
                Hlsl = "RWStructuredBuffer<float> data : register(u0);\n" +
                       "[numthreads(NHAL_WORKGROUP_SIZE)] void double_it(uint3 id : SV_DispatchThreadID) {\n" +
                       "    uint n, stride; data.GetDimensions(n, stride);\n    if (id.x < n) data[id.x] = data[id.x] * 2.0;\n}\n",
                Glsl = "layout(set = 0, binding = 0) buffer Data { float data[]; };\n" +
                       "void double_it() { uint i = gl_GlobalInvocationID.x; if (i < data.length()) data[i] = data[i] * 2.0; }\n",
            };
            var input = Enumerable.Range(0, 256).Select(i => (float)i).ToArray();
            using var data = gpu.CreateBuffer(input, BufferUsage.Storage | BufferUsage.CopySrc | BufferUsage.CopyDst);
            using var readback = gpu.CreateBuffer(data.Size, BufferUsage.CopyDst | BufferUsage.CopySrc);
            try { gpu.CreateBuffer(6, BufferUsage.Storage).Dispose(); Check(false, "Puffergröße 6"); }
            catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "Puffergröße 6 abgelehnt"); }
            using var shader = gpu.CreateShader(src);
            using var pipe = gpu.CreateComputePipeline(shader, "double_it", new[] { (0u, BindingKind.StorageBuffer) }, 0, 64);
            ulong serial;
            using (var c = gpu.BeginCommands())
            {
                using (var p = c.BeginComputePass())
                {
                    p.SetPipeline(pipe);
                    p.SetBuffer(0, data);
                    p.Dispatch(256 / 64);
                }
                c.CopyBuffer(data, 0, readback, 0, data.Size);
                serial = c.Submit();
            }
            var outF = readback.ReadFloats();
            Check(outF.Select((v, i) => v == 2f * i).All(x => x) && gpu.Completed >= serial, "Dispatch verdoppelt");
            data.Write(0, BitConverter.GetBytes(1.0f));
            for (int k = 0; k < 2; ++k)
            {
                using var c = gpu.BeginCommands();
                using (var p = c.BeginComputePass()) { p.SetPipeline(pipe); p.SetBuffer(0, data); p.Dispatch(4); }
                c.Submit();
            }
            Check(BitConverter.ToSingle(data.Read(0, 4)) == 4f && gpu.TakeError() is null, "buffer_write vor der nächsten Liste");
            using (var tg = gpu.CreateTensors())
            {
                if (tg is null) Console.WriteLine("csharp_test: compute.tensor_gpu nicht aktiv");
                else
                {
                    static bool Near(float[] x, float[] y) => x.Length == y.Length && x.Zip(y).All(p => MathF.Abs(p.First - p.Second) <= 1e-4f * MathF.Max(1, MathF.Abs(p.Second)));
                    using var ta = tg.CreateTensor(new uint[] { 2, 3 }, new float[] { 1, 2, 3, 4, 5, 6 });
                    using var tb = tg.CreateTensor(new uint[] { 3, 2 }, new float[] { 7, 8, 9, 10, 11, 12 });
                    using var trow = tg.CreateTensor(new uint[] { 2 }, new float[] { 1, -100 });
                    using var tm = tg.CreateTensor(new uint[] { 2, 2 });
                    using var tsh = tg.CreateTensor(new uint[] { 2, 2 });
                    using var tr = tg.CreateTensor(new uint[] { 2, 2 });
                    using var tt = tg.CreateTensor(new uint[] { 2, 2 });
                    using var tsum = tg.CreateTensor(new uint[] { 2 });
                    using (var c = gpu.BeginCommands())
                    {
                        try { tg.Add(c, ta, tb, tm); Check(false, "Formfehler"); }
                        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "Formfehler sofort"); }
                        tg.Matmul(c, ta, tb, tm);
                        tg.Add(c, tm, trow, tsh);
                        tg.Relu(c, tsh, tr);
                        tg.Transpose(c, tm, tt);
                        tg.SumLast(c, tm, tsum);
                        c.Submit();
                    }
                    Check(Near(tm.Download(), new float[] { 58, 64, 139, 154 }), "tensor_gpu matmul");
                    Check(Near(tr.Download(), new float[] { 59, 0, 140, 54 }), "tensor_gpu add mit Broadcast und relu");
                    Check(Near(tt.Download(), new float[] { 58, 139, 64, 154 }) && Near(tsum.Download(), new float[] { 122, 293 }), "tensor_gpu transpose und sum_last");
                    Console.WriteLine("csharp_test: compute.tensor_gpu – matmul, add mit Broadcast, relu, transpose, sum_last");
                }
            }
            using (var b2 = gpu.CreateBatch2d())
            {
                if (b2 is null) Console.WriteLine("csharp_test: gfx2d.batch nicht aktiv");
                else
                {
                    const uint Red = 0xFF0000FF, Green = 0xFF00FF00, Blue = 0xFFFF0000, White = 0xFFFFFFFF, Yellow = 0xFF00FFFF, Cyan = 0xFFFFFF00;
                    using var small2 = gpu.CreateBatch2d(maxVertices: 8, maxIndices: 12)!;
                    using var checker = gpu.CreateTexture(2, 2, Format.Rgba8Unorm, TextureUsage.Sampled | TextureUsage.CopyDst);
                    checker.WriteRgba(new[] { Red, Green, Blue, White });
                    using var atlas2 = gpu.CreateTexture(2, 1, Format.Rgba8Unorm, TextureUsage.Sampled | TextureUsage.CopyDst);
                    atlas2.WriteRgba(new[] { Yellow, Cyan });
                    using var target = gpu.CreateTexture(64, 64, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                    using var rb2 = gpu.CreateBuffer(256 * 64, BufferUsage.CopyDst | BufferUsage.CopySrc);
                    Check(b2.Measure(null, 2, "Hi") == (24f, 18f) && b2.Measure(null, 1, "Ä\nÖüß€") == (24f, 18f), "gfx2d measure");
                    b2.Begin(64, 64);
                    b2.Rect(0, 0, 32, 64, Red);
                    b2.Text(null, 2, 2, 2, White, "H");
                    b2.SetClip(new Rect2d(0, 40, 8, 8));
                    b2.Triangles(null, new[] { new Vertex2d(-64, -64, 0, 0, Green), new Vertex2d(200, -64, 0, 0, Green), new Vertex2d(-64, 200, 0, 0, Green) }, new uint[] { 0, 1, 2 });
                    b2.SetClip(null);
                    b2.Sprite(checker, new Sprite(32, 0, 32, 32));
                    b2.Tilemap(atlas2, 2, 1, new ushort[] { 0, 1, 1, 0xFFFF }, 2, 2, 32, 32, 16, 16);
                    using (var c = gpu.BeginCommands())
                    {
                        using (var p = c.BeginRenderPass(target, (0, 0, 0, 1)))
                        {
                            Check(b2.End(p), "gfx2d End");
                            small2.Begin(64, 64);
                            for (int k = 0; k < 3; ++k) small2.Rect(60, 60, 1, 1, Blue);
                            Check(!small2.End(p), "gfx2d Überlauf gemeldet");
                        }
                        c.CopyTextureToBuffer(target, rb2, 0, 256);
                        c.Submit();
                    }
                    var px = rb2.Read(0, 256 * 64);
                    uint At(int x, int y) => BitConverter.ToUInt32(px, y * 256 + x * 4);
                    var want = new (int X, int Y, uint C, string What)[] {
                        (20, 30, Red, "Rechteck"), (2, 2, White, "Text H"), (4, 2, Red, "Text Lücke"), (4, 8, White, "Text Querstrich"),
                        (2, 44, Green, "Dreieck im Clip"), (10, 44, Red, "Dreieck außerhalb"), (2, 38, Red, "Dreieck über dem Clip"),
                        (36, 4, Red, "Sprite oben links"), (60, 4, Green, "Sprite oben rechts"), (36, 28, Blue, "Sprite unten links"),
                        (60, 28, White, "Sprite unten rechts"), (36, 36, Yellow, "Kachel 0"), (60, 36, Cyan, "Kachel 1"),
                        (36, 60, Cyan, "Kachel 1 unten"), (56, 56, 0xFF000000, "leere Kachel"), (60, 60, Blue, "Überlauf zeichnet, was passt") };
                    foreach (var w in want) Check(At(w.X, w.Y) == w.C, $"gfx2d {w.What} bei ({w.X},{w.Y}): 0x{At(w.X, w.Y):X8}");
                    Console.WriteLine("csharp_test: gfx2d.batch – Rechteck, Text, Clip, Dreiecke, Sprite, Tilemap, Überlauf; Pixel zurückgelesen");
                }
            }
            using (var ui = Ui.Create(gpu.CreateBatch2d()!))
            {
                if (ui is null) Console.WriteLine("csharp_test: ui.basic nicht aktiv");
                else
                {
                    var win = new Rect2d(20, 20, 300, 400);
                    int uiClicks = 0, uiPick = -1;
                    bool uiCheck = false;
                    float uiVol = 0;
                    string uiName = "Al";
                    Rect2d rBtn = default, rChk = default, rSl = default, rTx = default;
                    void Frame(UiFrameInput inp)
                    {
                        ui.Batch.Begin(512, 512);
                        ui.BeginFrame(inp);
                        ui.WindowBegin("Einstellungen", ref win);
                        ui.Label("Hallo");
                        if (ui.Button("Klick")) ++uiClicks;
                        rBtn = ui.LastItem;
                        ui.Checkbox("Ton an", ref uiCheck);
                        rChk = ui.LastItem;
                        ui.Slider("Lautst.", ref uiVol, 0, 1);
                        rSl = ui.LastItem;
                        ui.TextInput("Name", ref uiName, 32);
                        rTx = ui.LastItem;
                        ui.Listbox("Liste", new[] { "Eins", "Zwei", "Drei" }, ref uiPick, 2);
                        ui.WindowEnd();
                        ui.EndFrame();
                    }
                    UiFrameInput At(float x, float y, UiMouse b = UiMouse.None) => new(512, 512, x, y, b);
                    var idle = new UiFrameInput(512, 512);
                    Frame(idle); Frame(idle);
                    Check(!ui.WantMouse && !ui.WantKeyboard, "ui ruhig");
                    float Cx(Rect2d r) => r.X + r.W / 2; float Cy(Rect2d r) => r.Y + r.H / 2;
                    var (ubx, uby) = (Cx(rBtn), Cy(rBtn));
                    Frame(At(ubx, uby, UiMouse.Left));
                    Check(uiClicks == 0, "ui Klick erst beim Loslassen");
                    Frame(At(ubx, uby));
                    Check(uiClicks == 1 && ui.WantMouse, "ui Button");
                    var (ucx, ucy) = (Cx(rChk), Cy(rChk));
                    Frame(At(ucx, ucy, UiMouse.Left)); Frame(At(ucx, ucy));
                    Check(uiCheck, "ui Checkbox");
                    var (usx, usy) = (rSl.X + 4, Cy(rSl));
                    Frame(At(usx + 30, usy, UiMouse.Left)); Frame(At(usx + 400, usy, UiMouse.Left)); Frame(At(usx + 400, usy));
                    Check(MathF.Abs(uiVol - 1) < 1e-6f, "ui Slider");
                    var (ufx, ufy) = (rTx.X + 10, Cy(rTx));
                    Frame(At(ufx, ufy, UiMouse.Left)); Frame(At(ufx, ufy));
                    Check(ui.WantKeyboard, "ui Textfeld fokussiert");
                    Frame(idle with { Text = "i ü" });
                    Check(uiName == "Ali ü", $"ui Text getippt: {uiName}");
                    Frame(idle with { Keys = UiKeys.Backspace });
                    Check(uiName == "Ali ", "ui Backspace löscht ü");
                    Check(ui.TextCursor is { } uc && uc.X > rTx.X && uc.X < rTx.X + rTx.W && uc.H > 0, "ui Textcursor im Feld");
                    Frame(idle with { Keys = UiKeys.Enter });
                    Check(!ui.WantKeyboard, "ui Enter beendet");
                    Check(ui.TextCursor is null, "ui ohne Fokus kein Textcursor");
                    var (utx, uty) = (win.X + 60, win.Y + 6);
                    Frame(At(utx, uty, UiMouse.Left)); Frame(At(utx - 15, uty + 10, UiMouse.Left)); Frame(At(utx - 15, uty + 10));
                    Check(MathF.Abs(win.X - 5) < 1e-3f && MathF.Abs(win.Y - 30) < 1e-3f, $"ui Fenster gezogen: {win}");
                    using var uiTarget = gpu.CreateTexture(512, 512, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                    using var uiRb = gpu.CreateBuffer(2048 * 512, BufferUsage.CopyDst | BufferUsage.CopySrc);
                    Frame(idle);
                    using (var c = gpu.BeginCommands())
                    {
                        using (var p = c.BeginRenderPass(uiTarget, (0, 0, 0, 1))) Check(ui.Batch.End(p), "ui gezeichnet");
                        c.CopyTextureToBuffer(uiTarget, uiRb, 0, 2048);
                        c.Submit();
                    }
                    var upx = uiRb.Read(0, 2048 * 512);
                    Check(BitConverter.ToUInt32(upx, 2 * 2048 + 2 * 4) == 0xFF000000 && BitConverter.ToUInt32(upx, 120 * 2048 + 100 * 4) != 0xFF000000, "ui Fenster im Bild");
                    Console.WriteLine("csharp_test: ui.basic – Button, Checkbox, Slider, Textfeld, Liste, Fenster ziehen; Bild gezeichnet");
                }
            }
            // Render-Pipelines wie in tests/features/gfx_test.c
            {
                using var rsh = gpu.CreateShader(new ShaderSource { Msl = "#include <metal_stdlib>\nusing namespace metal;\nstruct VIn { float2 p [[attribute(0)]]; };\nstruct VOut { float4 pos [[position]]; };\nvertex VOut vs(VIn in [[stage_in]]) { VOut o; o.pos = float4(in.p, 0.0, 1.0); return o; }\nfragment float4 fs(constant float4& color [[buffer(0)]]) { return color; }\nstruct TOut { float4 pos [[position]]; float2 uv; };\nvertex TOut tvs(uint i [[vertex_id]]) {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    TOut o; o.pos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0); o.uv = float2(x, y); return o;\n}\nfragment float4 tfs(TOut in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler smp [[sampler(1)]]) {\n    return tex.sample(smp, in.uv);\n}\n", Wgsl = "struct Params { color: vec4<f32> };\n@group(0) @binding(0) var<uniform> params: Params;\n@vertex fn vs(@location(0) p: vec2<f32>) -> @builtin(position) vec4<f32> { return vec4<f32>(p, 0.0, 1.0); }\n@fragment fn fs() -> @location(0) vec4<f32> { return params.color; }\nstruct TOut { @builtin(position) pos: vec4<f32>, @location(0) uv: vec2<f32> };\n@vertex fn tvs(@builtin(vertex_index) i: u32) -> TOut {\n    let x = f32((i << 1u) & 2u); let y = f32(i & 2u);\n    var o: TOut; o.pos = vec4<f32>(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0); o.uv = vec2<f32>(x, y); return o;\n}\n@group(0) @binding(0) var tex: texture_2d<f32>;\n@group(0) @binding(1) var smp: sampler;\n@fragment fn tfs(v: TOut) -> @location(0) vec4<f32> { return textureSample(tex, smp, v.uv); }\n", Hlsl = "cbuffer Params : register(b0) { float4 color; };\nTexture2D tex : register(t0);\nSamplerState smp : register(s1);\nfloat4 vs(float2 p : TEXCOORD0) : SV_Position { return float4(p, 0.0, 1.0); }\nfloat4 fs() : SV_Target { return color; }\nstruct TOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\nTOut tvs(uint i : SV_VertexID) {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    TOut o; o.pos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0); o.uv = float2(x, y); return o;\n}\nfloat4 tfs(TOut v) : SV_Target { return tex.Sample(smp, v.uv); }\n", Glsl = "#ifdef NHAL_ENTRY_vs\nlayout(location = 0) in vec2 p;\nvoid vs() { gl_Position = vec4(p, 0.0, 1.0); }\n#endif\n#ifdef NHAL_ENTRY_fs\nlayout(set = 0, binding = 0) uniform Params { vec4 color; };\nlayout(location = 0) out vec4 o;\nvoid fs() { o = color; }\n#endif\n#ifdef NHAL_ENTRY_tvs\nlayout(location = 0) out vec2 uv;\nvoid tvs() {\n    float x = float((gl_VertexIndex << 1) & 2); float y = float(gl_VertexIndex & 2);\n    gl_Position = vec4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0); uv = vec2(x, y);\n}\n#endif\n#ifdef NHAL_ENTRY_tfs\nlayout(location = 0) in vec2 uv;\nlayout(set = 0, binding = 0) uniform texture2D tex;\nlayout(set = 0, binding = 1) uniform sampler smp;\nlayout(location = 0) out vec4 o;\nvoid tfs() { o = texture(sampler2D(tex, smp), uv); }\n#endif\n" });
                using var rvb = gpu.CreateBuffer(new float[] { -1, -1, 0, -1, 0, 1, -1, 1 }, BufferUsage.Vertex);
                using var rib = gpu.CreateBuffer(12, BufferUsage.Index, MemoryMarshal.AsBytes<ushort>(new ushort[] { 0, 1, 2, 0, 2, 3 }));
                using var rub = gpu.CreateBuffer(512, BufferUsage.Uniform | BufferUsage.CopyDst);
                rub.Write(256, MemoryMarshal.AsBytes<float>(new float[] { 1, 0, 0, 1 }));
                using var rpipe = gpu.CreateRenderPipeline(rsh, new RenderPipelineDesc
                {
                    VertexBuffers = new[] { new VertexLayout(8, new[] { new VertexAttribute(VertexFormat.Float32x2, 0, 0) }) },
                    Bindings = new[] { (0u, BindingKind.UniformBuffer) },
                    Cull = Cull.Back,
                });
                using var rtarget = gpu.CreateTexture(64, 64, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                using var rrb = gpu.CreateBuffer(256 * 64, BufferUsage.CopyDst | BufferUsage.CopySrc);
                using (var c = gpu.BeginCommands())
                {
                    using (var p = c.BeginRenderPass(rtarget, (0, 0, 1, 1)))
                    {
                        p.SetPipeline(rpipe); p.SetVertexBuffer(0, rvb); p.SetIndexBuffer(rib); p.SetBuffer(0, rub, 256, 16);
                        p.DrawIndexed(6);
                    }
                    c.CopyTextureToBuffer(rtarget, rrb, 0, 256);
                    c.Submit();
                }
                var rpx = rrb.Read(0, 256 * 64);
                Check(BitConverter.ToUInt32(rpx, 32 * 256 + 8 * 4) == 0xFF0000FF && BitConverter.ToUInt32(rpx, 32 * 256 + 56 * 4) == 0xFFFF0000, "Render: links rot, rechts blau");
                var checkerPx = new byte[64];
                for (int i = 0; i < 16; ++i) { int x = i % 4, y = i / 4; checkerPx[i * 4] = (byte)(x * 60); checkerPx[i * 4 + 1] = (byte)(y * 60); checkerPx[i * 4 + 2] = (byte)(((x + y) & 1) == 1 ? 255 : 0); checkerPx[i * 4 + 3] = 255; }
                using var rtex = gpu.CreateTexture(4, 4, Format.Rgba8Unorm, TextureUsage.Sampled | TextureUsage.CopyDst);
                rtex.Write(checkerPx, 16);
                using var rsmp = gpu.CreateSampler();
                using var tpipe = gpu.CreateRenderPipeline(rsh, new RenderPipelineDesc { VertexEntry = "tvs", FragmentEntry = "tfs", Bindings = new[] { (0u, BindingKind.SampledTexture), (1u, BindingKind.Sampler) } });
                using var rsmall = gpu.CreateTexture(4, 4, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                using (var c = gpu.BeginCommands())
                {
                    using (var p = c.BeginRenderPass(rsmall, (0, 0, 0, 0))) { p.SetPipeline(tpipe); p.SetTexture(0, rtex); p.Draw(3); }
                    try { c.Submit(); Check(false, "fehlende Bindung"); }
                    catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "fehlende Bindung gemeldet"); }
                }
                using (var c = gpu.BeginCommands())
                {
                    using (var p = c.BeginRenderPass(rsmall, (0, 0, 0, 0))) { p.SetPipeline(tpipe); p.SetTexture(0, rtex); p.SetSampler(1, rsmp); p.Draw(3); }
                    c.CopyTextureToBuffer(rsmall, rrb, 0, 256);
                    c.Submit();
                }
                var tpx = rrb.Read(0, 256 * 4);
                bool same = true;
                for (int y = 0; y < 4; ++y) same &= tpx.AsSpan(y * 256, 16).SequenceEqual(checkerPx.AsSpan(y * 16, 16));
                Check(same, "Render: Textur mit Sampler");
                Console.WriteLine("csharp_test: Render-Pipelines – Vertex/Index-Puffer, Uniform, Culling, Textur mit Sampler, fehlende Bindung gemeldet");
            }
            // Gruppen, Push-Konstanten, Fence, Mip-Stufen, Views wie in tests/features/gfx2_test.c
            {
                using var gsh = gpu.CreateShader(new ShaderSource { Msl = "#include <metal_stdlib>\nusing namespace metal;\nstruct C { float4 color; };\nstruct Tint { float4 color; };\nstruct M { float mul; float p0; float p1; float p2; };\nstruct VOut { float4 pos [[position]]; };\nvertex VOut tri(uint i [[vertex_id]]) {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    VOut o; o.pos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0); return o;\n}\nstruct FOut { float4 c0 [[color(0)]]; float4 c1 [[color(1)]]; };\nfragment FOut mrt(constant C& c [[buffer(30)]], constant Tint& t [[buffer(0)]]) {\n    FOut o; o.c0 = c.color; o.c1 = t.color; return o;\n}\nconstant float2 kPos[4] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, 1) };\nvertex VOut rect(uint i [[vertex_id]]) { VOut o; o.pos = float4(kPos[i], 0.5, 1.0); return o; }\nfragment float4 solid(constant C& c [[buffer(30)]]) { return c.color; }\nkernel void scale(device const float* addv [[buffer(0)]], device float* data [[buffer(1)]],\n                  constant M& m [[buffer(30)]], uint id [[thread_position_in_grid]]) {\n    data[id] = data[id] * m.mul + addv[id];\n}\n", Wgsl = "struct M { mul: f32, p0: f32, p1: f32, p2: f32 };\n@group(0) @binding(0) var<storage, read> addv: array<f32>;\n@group(1) @binding(1) var<storage, read_write> data: array<f32>;\n@group(3) @binding(0) var<uniform> m: M;\n@compute @workgroup_size(64) fn scale(@builtin(global_invocation_id) id: vec3<u32>) {\n    if (id.x < arrayLength(&data)) { data[id.x] = data[id.x] * m.mul + addv[id.x]; }\n}\n", Hlsl = "StructuredBuffer<float> addv : register(t0, space0);\nRWStructuredBuffer<float> data : register(u1, space1);\ncbuffer M : register(b0, space3) { float mul; float p0; float p1; float p2; };\n[numthreads(NHAL_WORKGROUP_SIZE)] void scale(uint3 id : SV_DispatchThreadID) {\n    uint n, stride; data.GetDimensions(n, stride);\n    if (id.x < n) data[id.x] = data[id.x] * mul + addv[id.x];\n}\n", Glsl = "layout(set = 0, binding = 0) readonly buffer A { float addv[]; };\nlayout(set = 1, binding = 1) buffer D { float data[]; };\nlayout(push_constant) uniform M { float mul; float p0; float p1; float p2; } m;\nvoid scale() { uint i = gl_GlobalInvocationID.x; if (i < data.length()) data[i] = data[i] * m.mul + addv[i]; }\n" });
                GpuPipeline gpipe;
                using (var dl = gpu.CreateGroupLayout((1u, BindingKind.StorageBuffer, 4u)))
                    gpipe = gpu.CreateComputePipeline(gsh, "scale", new[] { (0u, BindingKind.ReadStorageBuffer) }, 16, 64, groups: new GpuGroupLayout?[] { null, dl });
                using var gpipeU = gpipe;
                using var gdata = gpu.CreateBuffer(Enumerable.Range(0, 256).Select(i => (float)i).ToArray(), BufferUsage.Storage | BufferUsage.CopySrc);
                using var gadd = gpu.CreateBuffer(Enumerable.Range(0, 256).Select(i => 0.5f * i).ToArray(), BufferUsage.Storage);
                using var gl2 = gpu.CreateGroupLayout((1u, BindingKind.StorageBuffer, 4u));
                using var grp = gpu.CreateGroup(gl2, new GroupEntry(1) { Buffer = gdata });
                try { gpu.CreateGroup(gl2).Dispose(); Check(false, "Gruppe ohne Eintrag"); }
                catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "Gruppe ohne Eintrag abgelehnt"); }
                using var fence = gpu.CreateFence();
                try { _ = fence.Reached; Check(false, "Fence nie abgeschickt"); } catch (NhalException) { }
                using (var c = gpu.BeginCommands())
                {
                    using (var p = c.BeginComputePass())
                    {
                        p.SetConstants(MemoryMarshal.AsBytes<float>(new float[] { 3, 0, 0, 0 }));
                        p.SetPipeline(gpipeU); p.SetBuffer(0, gadd); p.SetGroup(1, grp); p.Dispatch(4);
                    }
                    c.SignalFence(fence);
                    c.Submit();
                }
                Check(fence.Wait(ulong.MaxValue) && fence.Reached, "Fence erreicht");
                Check(gdata.ReadFloats().Select((v, i) => v == 3.5f * i).All(x => x), "Gruppe + Slot + Push-Konstanten");
                fence.Reset();
                using var mtex = gpu.CreateTexture(new TextureDesc(8, 8, Format.Rgba8Unorm, TextureUsage.Sampled | TextureUsage.RenderTarget | TextureUsage.CopySrc | TextureUsage.CopyDst) { MipLevels = 4 });
                mtex.WriteRgba(Enumerable.Range(0, 64).Select(i => i % 2 == 0 ? 0xFF0000FFu : 0xFFFF0000u).ToArray());
                using var mv1 = mtex.CreateView(new ViewDesc { BaseMip = 1 });
                using var mv3 = mtex.CreateView(new ViewDesc { BaseMip = 3 });
                using var mrb1 = gpu.CreateBuffer(256 * 4, BufferUsage.CopyDst | BufferUsage.CopySrc);
                using var mrb3 = gpu.CreateBuffer(256, BufferUsage.CopyDst | BufferUsage.CopySrc);
                using (var c = gpu.BeginCommands()) { c.GenerateMipmaps(mtex); c.CopyTextureToBuffer(mv1, mrb1, 0, 256); c.Submit(); }
                var m1 = mrb1.Read(0, 4);
                Check(Math.Abs(m1[0] - 128) <= 2 && m1[1] == 0 && Math.Abs(m1[2] - 128) <= 2 && m1[3] == 255 && mv1.Width == 4, $"Mip-Stufe 1: {string.Join(",", m1)}");
                mtex.WriteLevel(3, 0, BitConverter.GetBytes(0xFF00FF00u), 4);
                using (var c = gpu.BeginCommands()) { c.CopyTextureToBuffer(mv3, mrb3, 0, 256); c.Submit(); }
                Check(BitConverter.ToUInt32(mrb3.Read(0, 4)) == 0xFF00FF00u, "WriteLevel Stufe 3");
                Console.WriteLine("csharp_test: Gruppen, Push-Konstanten, Fence, Mip-Stufen erzeugt, Views, WriteLevel");
            }
            // MRT, Abfragen, Indirect, Drehsinn, Gruppen-Pool, Stencil, gemappter Puffer wie in tests/features/gfx2_test.c
            {
                var ainfo = gpu.Info;
                using var ash = gpu.CreateShader(new ShaderSource { Msl = "#include <metal_stdlib>\nusing namespace metal;\nstruct C { float4 color; };\nstruct Tint { float4 color; };\nstruct M { float mul; float p0; float p1; float p2; };\nstruct VOut { float4 pos [[position]]; };\nvertex VOut tri(uint i [[vertex_id]]) {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    VOut o; o.pos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0); return o;\n}\nstruct FOut { float4 c0 [[color(0)]]; float4 c1 [[color(1)]]; };\nfragment FOut mrt(constant C& c [[buffer(30)]], constant Tint& t [[buffer(0)]]) {\n    FOut o; o.c0 = c.color; o.c1 = t.color; return o;\n}\nconstant float2 kPos[4] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, 1) };\nvertex VOut rect(uint i [[vertex_id]]) { VOut o; o.pos = float4(kPos[i], 0.5, 1.0); return o; }\nfragment float4 solid(constant C& c [[buffer(30)]]) { return c.color; }\nkernel void scale(device const float* addv [[buffer(0)]], device float* data [[buffer(1)]],\n                  constant M& m [[buffer(30)]], uint id [[thread_position_in_grid]]) {\n    data[id] = data[id] * m.mul + addv[id];\n}\n", Wgsl = "struct C { color: vec4<f32> };\nstruct Tint { color: vec4<f32> };\n@group(3) @binding(0) var<uniform> c: C;\n@group(0) @binding(0) var<uniform> tint: Tint;\n@vertex fn tri(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {\n    let x = f32((i << 1u) & 2u); let y = f32(i & 2u);\n    return vec4<f32>(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0);\n}\nstruct FOut { @location(0) c0: vec4<f32>, @location(1) c1: vec4<f32> };\n@fragment fn mrt() -> FOut { var o: FOut; o.c0 = c.color; o.c1 = tint.color; return o; }\n@vertex fn rect(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {\n    var p = array<vec2<f32>, 4>(vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, -1.0), vec2<f32>(1.0, 1.0),\n                                vec2<f32>(-1.0, 1.0));\n    return vec4<f32>(p[i], 0.5, 1.0);\n}\n@fragment fn solid() -> @location(0) vec4<f32> { return c.color; }\n", Hlsl = "cbuffer C : register(b0, space3) { float4 color; };\ncbuffer Tint : register(b0, space0) { float4 tint; };\nfloat4 tri(uint i : SV_VertexID) : SV_Position {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    return float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0);\n}\nstruct FOut { float4 c0 : SV_Target0; float4 c1 : SV_Target1; };\nFOut mrt() { FOut o; o.c0 = color; o.c1 = tint; return o; }\nstatic const float2 kPos[4] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, 1) };\nfloat4 rect(uint i : SV_VertexID) : SV_Position { return float4(kPos[i], 0.5, 1.0); }\nfloat4 solid() : SV_Target { return color; }\n", Glsl = "layout(push_constant) uniform C { vec4 color; } c;\n#ifdef NHAL_ENTRY_tri\nvoid tri() {\n    float x = float((gl_VertexIndex << 1) & 2); float y = float(gl_VertexIndex & 2);\n    gl_Position = vec4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0);\n}\n#endif\n#ifdef NHAL_ENTRY_mrt\nlayout(set = 0, binding = 0) uniform Tint { vec4 color; } tint;\nlayout(location = 0) out vec4 c0;\nlayout(location = 1) out vec4 c1;\nvoid mrt() { c0 = c.color; c1 = tint.color; }\n#endif\n#ifdef NHAL_ENTRY_rect\nconst vec2 kPos[4] = vec2[](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));\nvoid rect() { gl_Position = vec4(kPos[gl_VertexIndex], 0.5, 1.0); }\n#endif\n#ifdef NHAL_ENTRY_solid\nlayout(location = 0) out vec4 o;\nvoid solid() { o = c.color; }\n#endif\n" });
                using var tintL = gpu.CreateGroupLayout((0u, BindingKind.UniformBuffer, 2u));
                var tintV = new float[64]; tintV[1] = 0.5f; tintV[3] = 1;
                using var tintB = gpu.CreateBuffer(tintV, BufferUsage.Uniform);
                using var argsB = gpu.CreateBuffer(48, BufferUsage.Indirect, MemoryMarshal.AsBytes<uint>(new uint[] { 3, 1, 0, 0, 6, 1, 0, 0, 0, 4, 1, 1 }));
                using var idxB = gpu.CreateBuffer(12, BufferUsage.Index, MemoryMarshal.AsBytes<ushort>(new ushort[] { 0, 3, 2, 0, 2, 1 }));
                using var qB = gpu.CreateBuffer(512, BufferUsage.QueryResolve | BufferUsage.CopySrc);
                using var arb0 = gpu.CreateBuffer(256 * 64, BufferUsage.CopyDst | BufferUsage.CopySrc);
                using var arb1 = gpu.CreateBuffer(256 * 64, BufferUsage.CopyDst | BufferUsage.CopySrc);
                using var arbi = gpu.CreateBuffer(256 * 16, BufferUsage.CopyDst | BufferUsage.CopySrc);
                using var ms0 = gpu.CreateTexture(64, 64, Format.Rgba8Unorm, TextureUsage.RenderTarget, 4);
                using var ms1 = gpu.CreateTexture(64, 64, Format.Rgba8Unorm, TextureUsage.RenderTarget, 4);
                using var msd = gpu.CreateTexture(64, 64, Format.Depth32Float, TextureUsage.RenderTarget, 4);
                using var res0 = gpu.CreateTexture(64, 64, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                using var res1 = gpu.CreateTexture(64, 64, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                using var asmall = gpu.CreateTexture(16, 16, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                using var gpool = gpu.CreateGroupPool(4);
                using var occ = gpu.CreateQuerySet(QueryKind.Occlusion, 2);
                using var tsq = ainfo.TimestampQueries ? gpu.CreateQuerySet(QueryKind.Timestamp, 2) : null;
                using var mrt = gpu.CreateRenderPipeline(ash, new RenderPipelineDesc
                {
                    VertexEntry = "tri", FragmentEntry = "mrt", Groups = new GpuGroupLayout?[] { tintL }, ConstantsSize = 16,
                    Colors = new[] { new ColorTarget(Format.Rgba8Unorm, Blend.None, 1 | 8), new ColorTarget(Format.Rgba8Unorm, Blend.Additive) },
                    DepthFormat = Format.Depth32Float, DepthCompare = Compare.LessEqual, SampleCount = 4,
                });
                using var solid = gpu.CreateRenderPipeline(ash, new RenderPipelineDesc { VertexEntry = "rect", FragmentEntry = "solid", ConstantsSize = 16, Cull = Cull.Back, FrontFaceCw = true });
                var tg = gpu.CreateGroup(gpool, tintL, new GroupEntry(0) { Buffer = tintB, Size = 16 });
                byte[] F(params float[] v) => MemoryMarshal.AsBytes<float>(v).ToArray();
                using (var c = gpu.BeginCommands())
                {
                    using (var p = c.BeginRenderPass(new RenderPassDesc(new[]
                    {
                        new ColorAttachment(ms0) { Resolve = res0, Clear = (0, 0, 0.5f, 1), Store = false },
                        new ColorAttachment(ms1) { Resolve = res1, Clear = (0.25f, 0, 0, 1), Store = false },
                    })
                    { Depth = new DepthAttachment(msd) { Store = false }, Occlusion = occ, Timestamps = tsq is null ? null : (tsq, 0u, 1u) }))
                    {
                        p.SetPipeline(mrt); p.SetConstants(F(1, 1, 1, 1)); p.SetGroup(0, tg);
                        p.SetScissor(0, 0, 32, 64);
                        p.BeginOcclusion(0); p.DrawIndirect(argsB); p.EndOcclusion();
                        p.SetScissor(0, 0, 0, 0);
                        p.BeginOcclusion(1); p.Draw(3); p.EndOcclusion();
                    }
                    c.CopyTextureToBuffer(res0, arb0, 0, 256);
                    c.CopyTextureToBuffer(res1, arb1, 0, 256);
                    c.ResolveQueries(occ, 0, 2, qB, 0);
                    if (tsq is not null) c.ResolveQueries(tsq, 0, 2, qB, 256);
                    c.Submit();
                }
                gpool.Reset();
                Check(!tg.IsAlive, "Pool-Gruppe nach Reset ungültig");
                using (var c = gpu.BeginCommands())
                {
                    using (var p = c.BeginRenderPass(asmall, (0, 0, 0, 0))) { p.SetPipeline(solid); p.SetConstants(F(0, 1, 0, 1)); p.SetIndexBuffer(idxB); p.DrawIndexedIndirect(argsB, 16); }
                    c.CopyTextureToBuffer(asmall, arbi, 0, 256);
                    c.Submit();
                }
                var c0 = arb0.Read(0, 256 * 64); var c1 = arb1.Read(0, 256 * 64); var ci = arbi.Read(0, 256 * 16);
                bool Near(byte[] v, int x, int y, int r, int g, int b, int al) { int o = y * 256 + x * 4; return Math.Abs(v[o] - r) <= 1 && Math.Abs(v[o + 1] - g) <= 1 && Math.Abs(v[o + 2] - b) <= 1 && Math.Abs(v[o + 3] - al) <= 1; }
                Check(Near(c0, 8, 32, 255, 0, 128, 255) && Near(c0, 56, 32, 0, 0, 128, 255), "MRT Schreibmaske und Scissor");
                Check(Near(c1, 8, 32, 64, 128, 0, 255) && Near(c1, 56, 32, 64, 0, 0, 255), "MRT additiv");
                Check(Near(ci, 8, 8, 0, 255, 0, 255) && Near(ci, 0, 0, 0, 255, 0, 255), "Indirect indexiert im Uhrzeigersinn");
                var q = qB.Read(0, 512);
                Check(BitConverter.ToUInt64(q, 0) > 0 && BitConverter.ToUInt64(q, 8) == 0, "Occlusion");
                if (tsq is not null) Check(BitConverter.ToUInt64(q, 264) >= BitConverter.ToUInt64(q, 256), "Zeitstempel");
                // Stencil: linke Hälfte schreibt 1, zweiter Draw nur dort.
                using var ds = gpu.CreateTexture(16, 16, Format.Depth24Stencil8, TextureUsage.RenderTarget);
                var always = new StencilFace(Compare.Always, PassOp: StencilOp.Replace);
                var equal = new StencilFace(Compare.Equal);
                using var stW = gpu.CreateRenderPipeline(ash, new RenderPipelineDesc { VertexEntry = "tri", FragmentEntry = "solid", ConstantsSize = 16, DepthFormat = Format.Depth24Stencil8, DepthCompare = Compare.Always, Stencil = new StencilState(always, always) });
                using var stT = gpu.CreateRenderPipeline(ash, new RenderPipelineDesc { VertexEntry = "tri", FragmentEntry = "solid", ConstantsSize = 16, DepthFormat = Format.Depth24Stencil8, DepthCompare = Compare.Always, DepthWrite = false, Stencil = new StencilState(equal, equal) });
                using (var c = gpu.BeginCommands())
                {
                    using (var p = c.BeginRenderPass(new RenderPassDesc(new[] { new ColorAttachment(asmall) { Clear = (0, 0, 0, 1) } }) { Depth = new DepthAttachment(ds) { ClearStencil = 0 } }))
                    {
                        p.SetPipeline(stW); p.SetStencilReference(1); p.SetScissor(0, 0, 8, 16); p.SetConstants(F(1, 0, 0, 1)); p.Draw(3);
                        p.SetScissor(0, 0, 16, 16); p.SetPipeline(stT); p.SetConstants(F(0, 0, 1, 1)); p.Draw(3);
                    }
                    c.CopyTextureToBuffer(asmall, arbi, 0, 256);
                    c.Submit();
                }
                var cs2 = arbi.Read(0, 256 * 16);
                Check(Near(cs2, 4, 8, 0, 0, 255, 255) && Near(cs2, 12, 8, 0, 0, 0, 255), "Stencil");
                if (ainfo.PersistentMapping)
                {
                    using var hb = gpu.CreateBuffer(64, BufferUsage.HostVisible | BufferUsage.CopySrc);
                    hb.WriteMapped(4, new byte[] { 1, 2, 3, 4 });
                    Check(hb.ReadMapped(4, 4).SequenceEqual(new byte[] { 1, 2, 3, 4 }), "gemappter Puffer");
                }
                try { arb0.WriteMapped(0, new byte[4]); Check(false, "Mapping ohne HostVisible"); } catch (NhalException e) { Check(e.Code == Code.Unsupported, "Mapping ohne HostVisible abgelehnt"); }
                using var cmpS = gpu.CreateSampler(new SamplerDesc { Linear = true, Compare = Compare.LessEqual });
                Console.WriteLine("csharp_test: MRT, Schreibmaske, additiv, MSAA-Resolve, Scissor, Occlusion, Zeitstempel, Indirect, Drehsinn, Gruppen-Pool, Stencil, Mapping, Vergleichs-Sampler");
            }
            using (var heap = gpu.CreateHeap(BufferUsage.Storage | BufferUsage.CopyDst | BufferUsage.CopySrc, 4096))
            {
                if (heap is null) Console.WriteLine("csharp_test: gfx.allocator nicht aktiv");
                else
                {
                    var ra = heap.Alloc(256, 256);
                    var rbR = heap.Alloc(100, 4);
                    Check(ra.Offset % 256 == 0 && (rbR.Offset >= ra.Offset + 256 || rbR.Offset + 100 <= ra.Offset), "Heap-Ausrichtung");
                    ra.Write(Enumerable.Repeat((byte)7, 256).ToArray());
                    rbR.Write(Enumerable.Repeat((byte)9, 100).ToArray());
                    using var hrb = gpu.CreateBuffer(512, BufferUsage.CopyDst | BufferUsage.CopySrc);
                    ulong hs;
                    using (var c = gpu.BeginCommands())
                    {
                        c.CopyBuffer(ra.Buffer, ra.Offset, hrb, 0, 256);
                        c.CopyBuffer(rbR.Buffer, rbR.Offset, hrb, 256, 100);
                        hs = c.Submit();
                    }
                    var hgot = hrb.Read(0, 356);
                    Check(hgot.Take(256).All(v => v == 7) && hgot.Skip(256).All(v => v == 9), "Heap-Bereiche kopiert");
                    Check(heap.Stats is { Blocks: 1, Allocations: 2 }, "Heap-Statistik");
                    heap.Free(ra);
                    heap.FreeAfter(rbR, hs + 1);
                    Check(heap.Stats is { Allocations: 1, PendingFrees: 1 }, "free und free_after");
                    using var ring = gpu.CreateRing(1024, BufferUsage.Uniform | BufferUsage.CopyDst | BufferUsage.CopySrc)!;
                    var q1 = ring.Alloc(512, 256)!;
                    Check(ring.Alloc(512, 256) is not null && ring.Alloc(256, 256) is null, "Ring voll");
                    q1.Write(Enumerable.Repeat((byte)1, 16).ToArray());
                    ulong rs;
                    using (var c = gpu.BeginCommands()) { c.CopyBuffer(q1.Buffer, q1.Offset, hrb, 0, 16); rs = c.Submit(); }
                    ring.EndFrame(rs);
                    gpu.Wait(rs, ulong.MaxValue);
                    Check(hrb.Read(0, 16).All(v => v == 1) && ring.Alloc(256, 256) is not null, "Ring nach end_frame frei");
                    Console.WriteLine("csharp_test: gfx.allocator – Heap (Ausrichtung, schreiben, kopieren, free, free_after, Statistik), Ring pro Frame");
                }
            }
            // gfx.mesh_shader wie in tests/features/mesh_test.c
            if (gpu.Mesh is not { } mesh) Console.WriteLine($"csharp_test: keine Mesh-Shader – {ctx.Query("gfx.mesh_shader")?.Reason ?? "nicht verfügbar"}");
            else
            {
                using var msh = gpu.CreateShader(new ShaderSource { Msl = "#include <metal_stdlib>\nusing namespace metal;\nstruct Payload { float4 color; };\nstruct VOut { float4 pos [[position]]; };\nstruct POut { float4 color; };\nusing Mesh = metal::mesh<VOut, POut, 4, 2, topology::triangle>;\nconstant float2 kPos[4] = { float2(-1, -1), float2(0, -1), float2(0, 1), float2(-1, 1) };\nconstant ushort kIdx[6] = { 0, 1, 2, 0, 2, 3 };\n[[object]] void obj(object_data Payload& payload [[payload]], mesh_grid_properties grid,\n                    constant float4& color [[buffer(0)]], uint tid [[thread_index_in_threadgroup]]) {\n    if (tid == 0) { payload.color = color; grid.set_threadgroups_per_grid(uint3(1, 1, 1)); }\n}\n[[mesh]] void msh(Mesh m, const object_data Payload& payload [[payload]],\n                  uint tid [[thread_index_in_threadgroup]]) {\n    if (tid < 4) { VOut v; v.pos = float4(kPos[tid], 0.0, 1.0); m.set_vertex(tid, v); }\n    if (tid < 6) m.set_index(tid, kIdx[tid]);\n    if (tid < 2) { POut p; p.color = payload.color; m.set_primitive(tid, p); }\n    if (tid == 0) m.set_primitive_count(2);\n}\nstruct FIn { VOut v; POut p; };\nfragment float4 frag(FIn in [[stage_in]]) { return in.p.color; }\n", Hlsl = "struct Payload { float4 color; };\n#ifdef NHAL_ENTRY_obj\ncbuffer U : register(b0) { float4 color; };\ngroupshared Payload payload;\n[numthreads(NHAL_WORKGROUP_SIZE)] void obj(uint t : SV_GroupIndex) {\n    if (t == 0) payload.color = color;\n    DispatchMesh(1, 1, 1, payload);\n}\n#endif\n#ifdef NHAL_ENTRY_msh\nstruct VOut { float4 pos : SV_Position; };\nstruct POut { float4 color : COLOR0; };\nstatic const float2 kPos[4] = { float2(-1, -1), float2(0, -1), float2(0, 1), float2(-1, 1) };\n[outputtopology(\"triangle\")] [numthreads(NHAL_WORKGROUP_SIZE)]\nvoid msh(uint t : SV_GroupIndex, in payload Payload p, out vertices VOut v[4], out indices uint3 tri[2],\n         out primitives POut prim[2]) {\n    SetMeshOutputCounts(4, 2);\n    if (t < 4) v[t].pos = float4(kPos[t], 0.0, 1.0);\n    if (t < 2) { tri[t] = t == 0 ? uint3(0, 1, 2) : uint3(0, 2, 3); prim[t].color = p.color; }\n}\n#endif\n#ifdef NHAL_ENTRY_frag\nfloat4 frag(float4 pos : SV_Position, float4 color : COLOR0) : SV_Target { return color; }\n#endif\n", Glsl = "#ifdef NHAL_STAGE_FRAGMENT\n#extension GL_EXT_mesh_shader : require\n#endif\nstruct Payload { vec4 color; };\n#ifdef NHAL_ENTRY_obj\nlayout(set = 0, binding = 0) uniform U { vec4 color; } u;\ntaskPayloadSharedEXT Payload payload;\nvoid obj() { if (gl_LocalInvocationIndex == 0u) payload.color = u.color; EmitMeshTasksEXT(1u, 1u, 1u); }\n#endif\n#ifdef NHAL_ENTRY_msh\nlayout(max_vertices = 4, max_primitives = 2, triangles) out;\ntaskPayloadSharedEXT Payload payload;\nlayout(location = 0) perprimitiveEXT out vec4 pcolor[];\nconst vec2 kPos[4] = vec2[](vec2(-1.0, -1.0), vec2(0.0, -1.0), vec2(0.0, 1.0), vec2(-1.0, 1.0));\nvoid msh() {\n    uint t = gl_LocalInvocationIndex;\n    SetMeshOutputsEXT(4u, 2u);\n    if (t < 4u) gl_MeshVerticesEXT[t].gl_Position = vec4(kPos[t], 0.0, 1.0);\n    if (t < 2u) {\n        gl_PrimitiveTriangleIndicesEXT[t] = t == 0u ? uvec3(0u, 1u, 2u) : uvec3(0u, 2u, 3u);\n        pcolor[t] = payload.color;\n    }\n}\n#endif\n#ifdef NHAL_ENTRY_frag\nlayout(location = 0) perprimitiveEXT in vec4 pcolor;\nlayout(location = 0) out vec4 o;\nvoid frag() { o = pcolor; }\n#endif\n" });
                var mdesc = new MeshPipelineDesc
                {
                    ObjectEntry = "obj", Bindings = new[] { (0u, BindingKind.UniformBuffer, ShaderStage.Object) },
                    Cull = Cull.Back, MeshThreads = (6, 1, 1), PayloadBytes = 16,
                };
                using var mpipe = mesh.CreatePipeline(msh, mdesc);
                try { mesh.CreatePipeline(msh, mdesc with { MeshThreads = (0, 1, 1) }).Dispose(); Check(false, "Mesh-Threads 0"); }
                catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "Mesh-Threads 0 abgelehnt"); }
                using var mtarget = gpu.CreateTexture(64, 64, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                var mgreen = new float[64]; mgreen[1] = 1; mgreen[3] = 1;
                using var mub = gpu.CreateBuffer(mgreen, BufferUsage.Uniform);
                using var mrb = gpu.CreateBuffer(256 * 64, BufferUsage.CopyDst | BufferUsage.CopySrc);
                using (var c = gpu.BeginCommands())
                {
                    using (var p = c.BeginRenderPass(mtarget, (0, 0, 0, 1))) { p.SetPipeline(mpipe); p.SetBuffer(0, mub, 0, 16); p.Draw(3); }
                    try { c.Submit(); Check(false, "Draw mit Mesh-Pipeline"); } catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "Draw mit Mesh-Pipeline abgelehnt"); }
                }
                using (var c = gpu.BeginCommands())
                {
                    using (var p = c.BeginRenderPass(mtarget, (0, 0, 0, 1))) { p.SetPipeline(mpipe); p.SetBuffer(0, mub, 0, 16); mesh.Draw(p, 1); }
                    c.CopyTextureToBuffer(mtarget, mrb, 0, 256);
                    c.Submit();
                }
                var mpx = mrb.Read(0, 256 * 64);
                Check(mpx.Skip(32 * 256 + 8 * 4).Take(4).SequenceEqual(new byte[] { 0, 255, 0, 255 }) &&
                      mpx.Skip(32 * 256 + 56 * 4).Take(4).SequenceEqual(new byte[] { 0, 0, 0, 255 }), "Mesh-Pixel");
                Console.WriteLine("csharp_test: gfx.mesh_shader – Object → Mesh → Fragment, Draw ohne Mesh-Weg abgelehnt");
            }
            // gfx.raytracing wie in tests/features/raytracing_test.c
            var rinfo = gpu.Info;
            if (gpu.Raytracing is not { } rt) Console.WriteLine($"csharp_test: kein Raytracing – {ctx.Query("gfx.raytracing")?.Reason ?? "nicht verfügbar"}");
            else if (rinfo.Backend == "vulkan" && rinfo.DeviceName.Contains("llvmpipe")) Console.WriteLine("csharp_test: Raytracing auf lavapipe übersprungen (Treiberfehler beim BLAS-Bau, wie im C-Test)");
            else
            {
                var rtri = new float[] { -0.4f, -0.4f, 0, 0.4f, -0.4f, 0, 0, 0.4f, 0 };
                using var rverts = gpu.CreateBuffer(rtri, BufferUsage.Vertex | BufferUsage.CopyDst);
                using var rout = gpu.CreateBuffer(32 * 32 * 4, BufferUsage.Storage | BufferUsage.CopySrc);
                try { rt.CreateBlas(rout, 3, 1).Dispose(); Check(false, "BLAS ohne Usage Vertex"); } catch (NhalException) { }
                try { rt.CreateTlas(70000).Dispose(); Check(false, "TLAS zu groß"); } catch (NhalException) { }
                using var blas = rt.CreateBlas(rverts, 3, 1, allowUpdate: true);
                using var tlas = rt.CreateTlas(4, allowUpdate: true);
                using var rsh = gpu.CreateShader(new ShaderSource { Msl = "#include <metal_stdlib>\nusing namespace metal;\nusing namespace raytracing;\nkernel void trace(instance_acceleration_structure as [[buffer(0)]], device uint* out [[buffer(1)]],\n                  uint2 id [[thread_position_in_grid]]) {\n    if (id.x >= 32 || id.y >= 32) return;\n    float2 p = (float2(id) + 0.5) / 16.0 - 1.0;\n    ray r(float3(p.x, -p.y, 1.0), float3(0.0, 0.0, -1.0), 0.0, 10.0);\n    intersector<triangle_data, instancing> isect;\n    intersection_result<triangle_data, instancing> res = isect.intersect(r, as);\n    out[id.y * 32 + id.x] = res.type == intersection_type::triangle ?\n        (res.instance_id + 1) | ((res.user_instance_id + 1) << 8) : 0;\n}\nkernel void trace_aabb(instance_acceleration_structure as [[buffer(0)]], device uint* out [[buffer(1)]],\n                       uint2 id [[thread_position_in_grid]]) {\n    if (id.x >= 32 || id.y >= 32) return;\n    float2 p = (float2(id) + 0.5) / 16.0 - 1.0;\n    ray r(float3(p.x, -p.y, 1.0), float3(0.0, 0.0, -1.0), 0.0, 10.0);\n    intersection_query<instancing> q(r, as);\n    while (q.next()) {\n        if (q.get_candidate_intersection_type() != intersection_type::bounding_box) continue;\n        float3 o = q.get_candidate_ray_origin(), d = q.get_candidate_ray_direction();\n        float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.09, disc = b * b - a * c;\n        if (disc < 0.0) continue;\n        float t = (-b - sqrt(disc)) / a;\n        if (t >= 0.0) q.commit_bounding_box_intersection(t);\n    }\n    out[id.y * 32 + id.x] = q.get_committed_intersection_type() == intersection_type::bounding_box ?\n        (q.get_committed_instance_id() + 1) | ((q.get_committed_user_instance_id() + 1) << 8) : 0;\n}\n", Hlsl = "RaytracingAccelerationStructure as : register(t0);\nRWStructuredBuffer<uint> outv : register(u1);\n[numthreads(NHAL_WORKGROUP_SIZE)] void trace(uint3 id : SV_DispatchThreadID) {\n    if (id.x >= 32 || id.y >= 32) return;\n    float2 p = (float2(id.xy) + 0.5) / 16.0 - 1.0;\n    RayDesc r; r.Origin = float3(p.x, -p.y, 1.0); r.Direction = float3(0.0, 0.0, -1.0); r.TMin = 0.0; r.TMax = 10.0;\n    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;\n    q.TraceRayInline(as, RAY_FLAG_NONE, 0xFF, r);\n    q.Proceed();\n    uint res = 0;\n    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)\n        res = (q.CommittedInstanceIndex() + 1) | ((q.CommittedInstanceID() + 1) << 8);\n    outv[id.y * 32 + id.x] = res;\n}\n[numthreads(NHAL_WORKGROUP_SIZE)] void trace_aabb(uint3 id : SV_DispatchThreadID) {\n    if (id.x >= 32 || id.y >= 32) return;\n    float2 p = (float2(id.xy) + 0.5) / 16.0 - 1.0;\n    RayDesc r; r.Origin = float3(p.x, -p.y, 1.0); r.Direction = float3(0.0, 0.0, -1.0); r.TMin = 0.0; r.TMax = 10.0;\n    RayQuery<RAY_FLAG_NONE> q;\n    q.TraceRayInline(as, RAY_FLAG_NONE, 0xFF, r);\n    while (q.Proceed()) {\n        if (q.CandidateType() != CANDIDATE_PROCEDURAL_PRIMITIVE) continue;\n        float3 o = q.CandidateObjectRayOrigin(), d = q.CandidateObjectRayDirection();\n        float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.09, disc = b * b - a * c;\n        if (disc < 0.0) continue;\n        float t = (-b - sqrt(disc)) / a;\n        if (t >= q.RayTMin() && t <= q.CommittedRayT()) q.CommitProceduralPrimitiveHit(t);\n    }\n    uint res = 0;\n    if (q.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT)\n        res = (q.CommittedInstanceIndex() + 1) | ((q.CommittedInstanceID() + 1) << 8);\n    outv[id.y * 32 + id.x] = res;\n}\n", Glsl = "#extension GL_EXT_ray_query : require\nlayout(set = 0, binding = 0) uniform accelerationStructureEXT as;\nlayout(set = 0, binding = 1) buffer O { uint outv[]; };\nvoid trace() {\n    uvec2 id = gl_GlobalInvocationID.xy;\n    if (id.x >= 32u || id.y >= 32u) return;\n    vec2 p = (vec2(id) + 0.5) / 16.0 - 1.0;\n    rayQueryEXT rq;\n    rayQueryInitializeEXT(rq, as, gl_RayFlagsOpaqueEXT, 0xFFu, vec3(p.x, -p.y, 1.0), 0.0, vec3(0.0, 0.0, -1.0), 10.0);\n    while (rayQueryProceedEXT(rq)) {}\n    uint r = 0u;\n    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionTriangleEXT)\n        r = (uint(rayQueryGetIntersectionInstanceIdEXT(rq, true)) + 1u) |\n            ((uint(rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true)) + 1u) << 8);\n    outv[id.y * 32u + id.x] = r;\n}\nvoid trace_aabb() {\n    uvec2 id = gl_GlobalInvocationID.xy;\n    if (id.x >= 32u || id.y >= 32u) return;\n    vec2 p = (vec2(id) + 0.5) / 16.0 - 1.0;\n    rayQueryEXT rq;\n    rayQueryInitializeEXT(rq, as, gl_RayFlagsNoneEXT, 0xFFu, vec3(p.x, -p.y, 1.0), 0.0, vec3(0.0, 0.0, -1.0), 10.0);\n    while (rayQueryProceedEXT(rq)) {\n        if (rayQueryGetIntersectionTypeEXT(rq, false) != gl_RayQueryCandidateIntersectionAABBEXT) continue;\n        vec3 o = rayQueryGetIntersectionObjectRayOriginEXT(rq, false);\n        vec3 d = rayQueryGetIntersectionObjectRayDirectionEXT(rq, false);\n        float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.09, disc = b * b - a * c;\n        if (disc < 0.0) continue;\n        float t = (-b - sqrt(disc)) / a;\n        if (t >= 0.0) rayQueryGenerateIntersectionEXT(rq, t);\n    }\n    uint r = 0u;\n    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionGeneratedEXT)\n        r = (uint(rayQueryGetIntersectionInstanceIdEXT(rq, true)) + 1u) |\n            ((uint(rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true)) + 1u) << 8);\n    outv[id.y * 32u + id.x] = r;\n}\n" });
                using var rpipe = gpu.CreateComputePipeline(rsh, "trace", new[] { (0u, BindingKind.AccelerationStructure), (1u, BindingKind.StorageBuffer) }, 0, 8, 8);
                uint[] Trace(GpuCommands c)
                {
                    using (var p = c.BeginComputePass()) { p.SetPipeline(rpipe); rt.SetTlas(p, 0, tlas); p.SetBuffer(1, rout); p.Dispatch(4, 4, 1); }
                    c.Submit();
                    return MemoryMarshal.Cast<byte, uint>(rout.Read(0, 32 * 32 * 4)).ToArray();
                }
                uint Hit(uint index, uint id) => (index + 1) | ((id + 1) << 8);
                var left = new AccelInstance(blas, AccelInstance.Translation(-0.5f, 0, 0));
                var right = new AccelInstance(blas, AccelInstance.Translation(0.5f, 0, 0));
                using (var c = gpu.BeginCommands())
                {
                    rt.BuildTlas(c, tlas, new[] { left });
                    try { c.Submit(); Check(false, "TLAS vor BLAS"); } catch (NhalException) { }
                }
                uint[] rv;
                using (var c = gpu.BeginCommands()) { rt.BuildBlas(c, blas); rt.BuildTlas(c, tlas, new[] { left, right }); rv = Trace(c); }
                Check(rv[19 * 32 + 8] == Hit(0, 0) && rv[19 * 32 + 23] == Hit(1, 1) && rv[0] == 0, "Ray Queries");
                int nl = rv.Count(x => x == Hit(0, 0)), nr = rv.Count(x => x == Hit(1, 1));
                Check(nl > 0 && nl == nr, "links und rechts gleich viele Treffer");
                var ids = new uint[] { 7, 9 };
                using (var c = gpu.BeginCommands()) { rt.BuildTlas(c, tlas, new[] { left, right }, ids); rv = Trace(c); }
                Check(rv[19 * 32 + 8] == Hit(0, 7) && rv[19 * 32 + 23] == Hit(1, 9), "eigene IDs");
                var swappedI = new[] { left with { Transform = AccelInstance.Translation(0.5f, 0, 0) }, right with { Transform = AccelInstance.Translation(-0.5f, 0, 0) } };
                using (var c = gpu.BeginCommands()) { rt.BuildTlas(c, tlas, swappedI, ids, refit: true); rv = Trace(c); }
                Check(rv[19 * 32 + 8] == Hit(1, 9) && rv[19 * 32 + 23] == Hit(0, 7), "TLAS-Refit tauscht");
                for (int k = 1; k < 9; k += 3) rtri[k] += 0.6f;
                rverts.Write(0, MemoryMarshal.AsBytes<float>(rtri));
                using (var c = gpu.BeginCommands()) { rt.RefitBlas(c, blas); rt.BuildTlas(c, tlas, swappedI, ids, refit: true); rv = Trace(c); }
                Check(rv[19 * 32 + 8] == 0 && rv[7 * 32 + 8] == Hit(1, 9) && rv[7 * 32 + 23] == Hit(0, 7), "BLAS-Refit verschiebt");
                Console.WriteLine($"csharp_test: gfx.raytracing – BLAS, TLAS, Ray Queries (links {nl}, rechts {nr} Pixel), eigene IDs, TLAS- und BLAS-Refit");
            }
            // Slang-Ausgaben aus ./nhal shader --files-out (tests/features/slang/files) über ShaderSource.FromFiles
            {
                var sdir = Directory.GetCurrentDirectory();
                while (sdir is not null && !Directory.Exists(Path.Combine(sdir, "tests", "features", "slang", "files"))) sdir = Path.GetDirectoryName(sdir);
                if (sdir is null) { Check(false, "tests/features/slang/files nicht gefunden"); }
                else
                {
                    var sf = Path.Combine(sdir, "tests", "features", "slang", "files");
                    try { ShaderSource.FromFiles(sf, "fehlt"); Check(false, "FromFiles ohne Dateien"); } catch (FileNotFoundException) { }
                    using var ssh = gpu.CreateShader(ShaderSource.FromFiles(sf, "scale"));
                    using var sdl = gpu.CreateGroupLayout((1u, BindingKind.StorageBuffer, 4u));
                    using var spipe = gpu.CreateComputePipeline(ssh, "scale", new[] { (0u, BindingKind.ReadStorageBuffer) }, 16, 64, groups: new GpuGroupLayout?[] { null, sdl });
                    using var sdata = gpu.CreateBuffer(Enumerable.Range(0, 256).Select(i => (float)i).ToArray(), BufferUsage.Storage | BufferUsage.CopySrc);
                    using var sadd = gpu.CreateBuffer(Enumerable.Range(0, 256).Select(i => 0.5f * i).ToArray(), BufferUsage.Storage);
                    using var sg = gpu.CreateGroup(sdl, new GroupEntry(1) { Buffer = sdata });
                    using var srs = gpu.CreateShader(ShaderSource.FromFiles(sf, "render"));
                    using var stl = gpu.CreateGroupLayout((0u, BindingKind.UniformBuffer, 2u));
                    var stv = new float[64]; stv[1] = 0.5f; stv[3] = 1;
                    using var stint = gpu.CreateBuffer(stv, BufferUsage.Uniform);
                    using var stg = gpu.CreateGroup(stl, new GroupEntry(0) { Buffer = stint, Size = 16 });
                    using var smrt = gpu.CreateRenderPipeline(srs, new RenderPipelineDesc
                    {
                        VertexEntry = "tri", FragmentEntry = "mrt", Groups = new GpuGroupLayout?[] { stl }, ConstantsSize = 16,
                        Colors = new[] { new ColorTarget(Format.Rgba8Unorm), new ColorTarget(Format.Rgba8Unorm) },
                    });
                    using var st0 = gpu.CreateTexture(16, 16, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                    using var st1 = gpu.CreateTexture(16, 16, Format.Rgba8Unorm, TextureUsage.RenderTarget | TextureUsage.CopySrc);
                    using var sb0 = gpu.CreateBuffer(256 * 16, BufferUsage.CopyDst | BufferUsage.CopySrc);
                    using var sb1 = gpu.CreateBuffer(256 * 16, BufferUsage.CopyDst | BufferUsage.CopySrc);
                    byte[] SF(params float[] v) => MemoryMarshal.AsBytes<float>(v).ToArray();
                    using (var c = gpu.BeginCommands())
                    {
                        using (var p = c.BeginComputePass()) { p.SetPipeline(spipe); p.SetConstants(SF(3, 0, 0, 0)); p.SetBuffer(0, sadd); p.SetGroup(1, sg); p.Dispatch(4, 1, 1); }
                        using (var p = c.BeginRenderPass(new RenderPassDesc(new[] { new ColorAttachment(st0) { Clear = (0, 0, 0, 1) }, new ColorAttachment(st1) { Clear = (0, 0, 0, 1) } })))
                        { p.SetPipeline(smrt); p.SetConstants(SF(1, 1, 1, 1)); p.SetGroup(0, stg); p.Draw(3); }
                        c.CopyTextureToBuffer(st0, sb0, 0, 256);
                        c.CopyTextureToBuffer(st1, sb1, 0, 256);
                        c.Submit();
                    }
                    var sout = sdata.ReadFloats();
                    Check(sout.Select((v, i) => v == 3.5f * i).All(x => x), "Slang-Compute");
                    var sp0 = sb0.Read(0, 256 * 16).Skip(8 * 256 + 32).Take(4).ToArray();
                    var sp1 = sb1.Read(0, 256 * 16).Skip(8 * 256 + 32).Take(4).ToArray();
                    Check(sp0.SequenceEqual(new byte[] { 255, 255, 255, 255 }) && sp1[0] == 0 && Math.Abs(sp1[1] - 128) <= 1 && sp1[2] == 0 && sp1[3] == 255, "Slang-Render");
                    Console.WriteLine("csharp_test: Slang-Dateien (ShaderSource.FromFiles) – Compute und Render mit zwei Farbzielen richtig");
                }
            }
            if (ctx.Windows is { } swins)
            {
                using var swin = swins.Create("NHAL – Oberfläche", 32, 16, WindowFlags.Hidden);
                swin.SetTextInputRect(4, 2, 1, 12); /* Kandidatenfenster der Eingabemethode */
                GpuSurface? surf = null;
                try { surf = gpu.CreateSurface(swin); }
                catch (NhalException e) { Console.WriteLine($"csharp_test: Oberfläche übersprungen – {e.Reason}"); }
                if (surf is not null)
                {
                    using (surf)
                    {
                        surf.Configure(32, 16);
                        Check(surf.Format is Format.Bgra8Unorm or Format.Rgba8Unorm, "Oberflächenformat");
                        using var srb = gpu.CreateBuffer(256 * 16, BufferUsage.CopyDst | BufferUsage.CopySrc);
                        var frame = surf.Acquire();
                        if (frame is null) Console.WriteLine("csharp_test: Oberfläche hat gerade keine Textur frei");
                        else
                        {
                            using (var c = gpu.BeginCommands())
                            {
                                c.BeginRenderPass(frame, (0, 1, 0, 1)).Dispose();
                                c.CopyTextureToBuffer(frame, srb, 0, 256);
                                c.Submit();
                            }
                            surf.Present();
                            var sp = srb.Read(16, 4);
                            Check(sp[0] == 0 && sp[1] == 255 && sp[2] == 0 && sp[3] == 255, "Oberfläche grün");
                            Console.WriteLine($"csharp_test: Oberfläche ({surf.Format}) eines NHAL-Fensters – löschen, zurücklesen, zeigen");
                        }
                    }
                }
            }
            if (gpu.Address is { } ga)
            {
                using var b1 = gpu.CreateBuffer(256, BufferUsage.Storage);
                using var b2 = gpu.CreateBuffer(256, BufferUsage.Storage);
                Check(ga.Of(b1) != 0 && ga.Of(b2) != 0 && ga.Of(b1) != ga.Of(b2), "gfx.buffer_address");
                Console.WriteLine($"csharp_test: gfx.buffer_address – zwei Adressen; gfx.atomics64 {(gpu.Atomics64 ? "aktiv" : "fehlt")}");
            }
            var gi = gpu.Info;
            Check(gi.MaxColorTargets is >= 4 and <= 8 && gi.MaxSamplersPerStage >= 16, "gfx info Grenzen");
            var need = FormatSupportFlags.Sampled | FormatSupportFlags.RenderTarget | FormatSupportFlags.Blend;
            Check((gpu.FormatSupport(Format.R16Float) & need) == need && (gpu.FormatSupport(Format.Rg16Float) & need) == need, "format_support 16 Bit");
            Console.WriteLine($"csharp_test: gfx.device – {gi.Backend} ({gi.DeviceName}): Puffer, Shader, Compute-Pipeline, Dispatch, Kopie, Zurücklesen");
        }
    }
    if (ctx.Shell is { } sh)
    {
        Check(Directory.Exists(sh.ProgramDir) && !sh.ProgramDir.EndsWith('/'), "program_dir");
        Check(Directory.Exists(sh.ResourceDir), "resource_dir");
        var data = sh.UserDataDir("nhal-cs-test");
        Check(Directory.Exists(data), "user_data_dir angelegt");
        try { Directory.Delete(data); } catch (IOException) { }
        try { sh.UserDataDir("a/b"); Check(false, "Name mit Schrägstrich"); }
        catch (NhalException e) { Check(e.Code == Code.InvalidArgument, "Name mit Schrägstrich liefert InvalidArgument"); }
        Console.WriteLine("csharp_test: sys.shell – Programm-, Ressourcen- und Nutzerdaten-Ordner");
    }
}
using (var again = new Context(Request.Need("time.monotonic", 1))) { Check(again.Clock is not null, "neuer Kontext nach Dispose"); }

Console.WriteLine(failures == 0 ? "csharp_test: alles in Ordnung" : $"csharp_test: {failures} Prüfung(en) fehlgeschlagen");
return failures == 0 ? 0 : 1;

/* net.tls-Server gegen den eigenen Client: Zertifikat über das openssl-Werkzeug, Handshake, Echo. */
void TlsServer(Tls tls)
{
    if (!tls.HasServer) { Console.WriteLine("csharp_test: net.tls – Server fehlt in diesem Backend"); return; }
    var dir = Path.Combine(Path.GetTempPath(), "nhal-cs-tls-" + Environment.ProcessId);
    Directory.CreateDirectory(dir);
    try
    {
        string conf = Path.Combine(dir, "req.cnf"), cert = Path.Combine(dir, "cert.pem"), key = Path.Combine(dir, "key.pem");
        File.WriteAllText(conf, "[req]\ndistinguished_name=dn\nx509_extensions=ext\nprompt=no\n[dn]\nCN=localhost\n" +
            "[ext]\nsubjectAltName=DNS:localhost\nbasicConstraints=critical,CA:TRUE\n" +
            "keyUsage=critical,digitalSignature,keyEncipherment,keyCertSign\nextendedKeyUsage=serverAuth\n");
        bool made;
        try
        {
            var psi = new System.Diagnostics.ProcessStartInfo("openssl")
            { RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false };
            foreach (var a in new[] { "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes", "-sha256",
                                      "-days", "2", "-keyout", key, "-out", cert, "-config", conf })
                psi.ArgumentList.Add(a);
            using var p = System.Diagnostics.Process.Start(psi)!;
            p.StandardOutput.ReadToEnd();
            p.StandardError.ReadToEnd();
            p.WaitForExit();
            made = p.ExitCode == 0 && File.Exists(cert);
        }
        catch (System.ComponentModel.Win32Exception) { made = false; }
        if (!made) { Console.WriteLine("csharp_test: net.tls – kein openssl-Werkzeug, Server-Durchlauf übersprungen"); return; }

        var any = new Address(Family.V4, new byte[] { 127, 0, 0, 1 }, 0);
        try { tls.Listen(any, cert, Path.Combine(dir, "gibt-es-nicht.pem")).Dispose(); Check(false, "fehlender Schlüssel"); }
        catch (NhalException e) { Check(e.Code == Code.NotFound, "fehlender Schlüssel liefert NotFound"); }
        using var l = tls.Listen(any, cert, key);
        var port = l.Address.Port;
        Check(port != 0, "Port vom System");
        try { l.Accept().Connection.Dispose(); Check(false, "niemand wartet"); }
        catch (NhalException e) { Check(e.Code == Code.Busy, "niemand wartet liefert Busy"); }
        using var c = tls.Connect("127.0.0.1", port, cert, "localhost");
        l.Wait(5_000_000_000);
        var (srv, peer) = l.Accept();
        using var s = srv;
        Check(peer.Bytes[0] == 127, "Gegenstelle 127.0.0.1");
        static Code St(TlsStream t) { try { t.State(); return Code.Ok; } catch (NhalException e) { return e.Code; } }
        Code cs = St(c), ss = St(s);
        for (int i = 0; i < 2000 && (cs == Code.Busy || ss == Code.Busy); ++i)
        {
            try { c.Wait(true, true, 1_000_000); } catch (NhalException) { }
            try { s.Wait(true, true, 1_000_000); } catch (NhalException) { }
            cs = St(c);
            ss = St(s);
        }
        Check(cs == Code.Ok && ss == Code.Ok, "Handshake auf beiden Seiten");
        Check(c.Version >= 12 && c.Version == s.Version, "gleiche TLS-Version");
        Check(c.Send("hallo"u8) == 5, "senden");
        var got = new List<byte>();
        var buf = new byte[16];
        for (int i = 0; i < 2000 && got.Count < 5; ++i)
        {
            try { got.AddRange(buf.AsSpan(0, s.Recv(buf)).ToArray()); }
            catch (NhalException e) when (e.Code == Code.Busy) { try { s.Wait(true, false, 1_000_000); } catch (NhalException) { } }
        }
        Check(System.Text.Encoding.ASCII.GetString(got.ToArray()) == "hallo", "Echo kommt an");
        Console.WriteLine($"csharp_test: net.tls – eigener Server, TLS 1.{c.Version % 10} mit dem eigenen Client, Echo geprüft");
    }
    finally { try { Directory.Delete(dir, true); } catch (IOException) { } }
}
