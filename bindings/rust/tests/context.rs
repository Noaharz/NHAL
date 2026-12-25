// Ein Test statt mehrerer: NHAL erlaubt nur einen aktiven Kontext, Cargo
// würde mehrere Tests parallel laufen lassen.
use nhal::{
    tag, proc_flags, stop_reasons, HttpRequest, NetHttp, NetPoll, SysLibrary, SysRandom, SysStopRequest, TimeCalendar, DateTime, AudioDecode, Container, IpcLocal, ProcSpawn, SpawnOptions, Stream, NetWebSocket, WsState, CoreDump, SysCrashReport, Priority, Task, ThreadScheduler, AudioInput, AudioMixer, AudioOutput, CaptureOptions, CaptureState, MicPermission, BusFilter, PlayOptions, Sound, Code, Context, Family, FsAsyncRead, FsAsyncWrite, FsFile, FsNworld, NetResolve, NetTcp, NetTls, NetUdp, OpenFlags,
    Request, SeekFrom,
    SysInfo, SysProcess, SysShell, Tensor, TensorBasic, TextTruetype, TimeMonotonic,
};

/* Kleine variable Testschrift: Glyphe A = Quadrat 500 breit, bei wght 900 um 300 breiter. */
static TEST_FONT: &[u8] = include_bytes!(concat!(env!("CARGO_MANIFEST_DIR"), "/../testdata/nhal_test.ttf"));

#[test]
fn context_features_and_errors() {
    assert!(!nhal::platform().is_empty());
    assert_eq!(nhal::sys::feature_id("time.monotonic"), 0xf840_53ce); /* wie der Generator */

    /* Pflicht-Feature mit falscher Version: Fehler mit Grund und Feature. */
    let bad = Request { name: "time.monotonic", version: 99, required: true };
    let err = Context::new(&[bad]).err().expect("Version 99 darf es nicht geben");
    assert_eq!(err.feature.as_deref(), Some("time.monotonic"));
    assert!(!err.reason.is_empty());

    let ctx = Context::new(&[
        Request::required::<TimeMonotonic>(),
        Request::optional::<SysInfo>(),
        Request::optional::<SysProcess>(),
        Request::optional::<FsFile>(),
        Request::optional::<TensorBasic>(),
        Request::optional::<NetTls>(),
        Request::optional::<FsAsyncRead>(),
        Request::optional::<FsNworld>(),
        Request::optional::<TextTruetype>(),
        Request::optional::<NetResolve>(),
        Request::optional::<NetTcp>(),
        Request::optional::<SysShell>(),
        Request::optional::<NetUdp>(),
        Request::optional::<FsAsyncWrite>(),
        Request::optional::<AudioDecode>(),
        Request::optional::<IpcLocal>(),
        Request::optional::<ProcSpawn>(),
        Request::optional::<NetWebSocket>(),
        Request::optional::<SysCrashReport>(),
        Request::optional::<ThreadScheduler>(),
        Request::optional::<AudioMixer>(),
        Request::optional::<AudioOutput>(),
        Request::optional::<AudioInput>(),
        Request::optional::<SysRandom>(),
        Request::optional::<TimeCalendar>(),
        Request::optional::<SysStopRequest>(),
        Request::optional::<SysLibrary>(),
        Request::optional::<NetPoll>(),
        Request::optional::<NetHttp>(),
        Request { name: "gibt.es.nicht", version: 1, required: false },
    ])
    .expect("NHAL startet");

    /* Zweiter Kontext gleichzeitig: Busy. */
    let second = Context::new(&[Request::required::<TimeMonotonic>()]).err().expect("nur ein Kontext");
    assert_eq!(second.code, Code::Busy);

    let clock = ctx.clock().expect("time.monotonic aktiv");
    let a = clock.now_ns();
    std::thread::sleep(std::time::Duration::from_millis(5));
    let b = clock.now_ns();
    assert!(b > a && b - a >= 4_000_000, "Uhr läuft: {a} → {b}");
    assert!(clock.resolution_ns() > 0);

    let info = ctx.query("time.monotonic").expect("im Build");
    assert!(info.active && info.version == 1);

    if let Some(si) = ctx.system_info() {
        let si = si.expect("sys.info liefert Daten");
        assert!(!si.os_name.is_empty() && si.logical_cores >= 1 && si.memory_bytes > 0);
        println!("{} {} {}, {} Kerne", si.os_name, si.os_version, si.arch, si.logical_cores);
    }
    if let Some(rb) = ctx.resident_bytes() {
        let before = rb.expect("sys.process liefert eine Zahl");
        let mut block = vec![0u8; 64 << 20];
        for i in (0..block.len()).step_by(4096) {
            block[i] = 1;
        }
        let after = ctx.resident_bytes().unwrap().unwrap();
        assert!(before >= 256 << 10 && after > before + (32 << 20), "{before} → {after}");
        println!("sys.process: {} MiB → {} MiB", before >> 20, after >> 20);
        std::hint::black_box(&block);
    }
    if let Some(fs) = ctx.files() {
        let dir = std::env::temp_dir().join(format!("nhal-rust-{}", std::process::id()));
        let dir = dir.to_str().unwrap().to_string();
        fs.make_dir(&dir).expect("Ordner anlegen");
        let file = format!("{dir}/daten.bin");
        fs.write_all(&file, b"Hallo aus Rust").expect("schreiben");
        assert_eq!(fs.read_all(&file).unwrap(), b"Hallo aus Rust");
        let st = fs.stat(&file).unwrap();
        assert!(st.exists && !st.is_dir && st.size == 14);
        let mut f = fs.open(&file, OpenFlags::READ | OpenFlags::WRITE).unwrap();
        assert_eq!(f.seek(SeekFrom::Start(6)).unwrap(), 6);
        let mut buf = [0u8; 3];
        assert_eq!(f.read(&mut buf).unwrap(), 3);
        assert_eq!(&buf, b"aus");
        drop(f);
        let names: Vec<String> = fs.list_dir(&dir).unwrap().into_iter().map(|e| e.name).collect();
        assert_eq!(names, vec!["daten.bin".to_string()]);
        assert_eq!(fs.open(&format!("{dir}/fehlt"), OpenFlags::READ).err().unwrap().code, Code::NotFound);
        // Sicher speichern: Zwischendatei, dann rename ersetzt die alte.
        let neu = format!("{dir}/daten.bin.neu");
        fs.write_all(&neu, b"neuer Stand").expect("Zwischendatei");
        fs.rename(&neu, &file).expect("umbenennen");
        if fs.has_ext() {
            fs.sync_dir(&dir).expect("Ordner festschreiben");
            fs.set_mode(&file, 0o444).unwrap();
            assert_eq!(fs.mode(&file).unwrap() & 0o222, 0);
            fs.set_mode(&file, 0o644).unwrap();
            assert!(fs.mode(&file).unwrap() & 0o200 != 0);
            let link = format!("{dir}/verweis");
            match fs.make_link("daten.bin", &link) {
                Ok(()) => {
                    assert!(fs.is_link(&link).unwrap() && !fs.is_link(&file).unwrap());
                    assert_eq!(fs.read_link(&link).unwrap(), "daten.bin");
                    fs.remove(&link).unwrap();
                }
                Err(e) => assert_eq!(e.code, Code::Unavailable, "{e:?}"), /* Windows ohne Entwicklermodus */
            }
            let mut f = fs.open(&file, OpenFlags::READ | OpenFlags::WRITE).unwrap();
            f.lock(true, false).unwrap();
            f.unlock().unwrap();
            f.lock(false, true).unwrap();
            drop(f);
            println!("fs.file: sync_dir, Rechte, Link, Sperren");
        }
        assert_eq!(fs.read_all(&file).unwrap(), b"neuer Stand");
        assert!(!fs.stat(&neu).unwrap().exists);
        fs.remove(&file).unwrap();
        fs.remove(&dir).unwrap();
        assert!(!fs.stat(&dir).unwrap().exists);
        println!("fs.file: schreiben, lesen, seek, stat, list_dir, remove");
    }
    if let Some(t) = ctx.tensors() {
        let a = Tensor::new(&[2, 3], vec![1.0, 2.0, 3.0, 4.0, 5.0, 6.0]);
        let b = Tensor::new(&[3, 2], vec![1.0, 0.0, 0.0, 1.0, 1.0, 1.0]);
        let c = t.matmul(&a, &b, false, false).unwrap();
        assert_eq!(c, Tensor::new(&[2, 2], vec![4.0, 5.0, 10.0, 11.0]));
        let bias = Tensor::new(&[2], vec![-4.0, -6.0]);
        let r = t.relu(&t.add(&c, &bias).unwrap()).unwrap();
        assert_eq!(r.data, vec![0.0, 0.0, 6.0, 5.0]);
        let s = t.softmax(&Tensor::new(&[2], vec![0.0, 0.0])).unwrap();
        assert!((s.data[0] - 0.5).abs() < 1e-6);
        assert_eq!(t.sum_last(&a).unwrap(), Tensor::new(&[2], vec![6.0, 15.0]));
        assert_eq!(t.matmul(&a, &a, false, false).err().unwrap().code, Code::InvalidArgument);
        assert_eq!(t.sub(&c, &bias).unwrap().data, vec![8.0, 11.0, 14.0, 17.0]);
        assert_eq!(t.div(&c, &Tensor::new(&[1], vec![2.0])).unwrap().data, vec![2.0, 2.5, 5.0, 5.5]);
        let z = Tensor::new(&[3], vec![0.0, 1.0, -1.0]);
        assert_eq!(t.sigmoid(&z).unwrap().data[0], 0.5);
        let th = t.tanh(&z).unwrap();
        assert!((th.data[1] - 0.761_594_2).abs() < 1e-6 && th.data[2] == -th.data[1]);
        assert!((t.gelu(&z).unwrap().data[1] - 0.841_192).abs() < 1e-5);
        let ln = t.layer_norm(&Tensor::new(&[1, 4], vec![1.0, 2.0, 3.0, 4.0]), 0.0).unwrap();
        assert!((ln.data[0] + 1.341_640_8).abs() < 1e-5);
        assert_eq!(t.max_last(&a).unwrap(), Tensor::new(&[2], vec![3.0, 6.0]));
        assert_eq!(t.transpose(&a).unwrap(), Tensor::new(&[3, 2], vec![1.0, 4.0, 2.0, 5.0, 3.0, 6.0]));
        println!("compute.tensor_basic: matmul, add, relu, softmax, sum_last, sub, div, sigmoid, tanh, gelu, layer_norm, max_last, transpose");
    }
    if let Some(tls) = ctx.tls() {
        assert_eq!(tls.connect("", 443, None, None).err().unwrap().code, Code::InvalidArgument);
        assert_eq!(tls.connect("gibt-es-nicht.invalid", 443, None, None).err().unwrap().code, Code::NotFound);
        /* Port 1 auf dem eigenen Rechner: abgelehnt, sofort oder beim Aufbau. */
        match tls.connect("127.0.0.1", 1, None, Some("localhost")) {
            Err(e) => assert_eq!(e.code, Code::Unavailable),
            Ok(mut s) => {
                let mut st = s.state();
                for _ in 0..1000 {
                    if !matches!(&st, Err(e) if e.code == Code::Busy) {
                        break;
                    }
                    let _ = s.wait(false, true, 10_000_000);
                    st = s.state();
                }
                assert_eq!(st.err().unwrap().code, Code::Unavailable);
                assert_eq!(s.version(), 0);
            }
        }
        println!("net.tls: Fehlerwege (leerer Name, unbekannter Rechner, abgelehnter Port)");
        tls_server(&tls);
    }
    if let (Some(fs), Some(rd)) = (ctx.files(), ctx.reader()) {
        let path = std::env::temp_dir().join(format!("nhal-rust-{}.bin", std::process::id()));
        let path = path.to_str().unwrap().to_string();
        fs.write_all(&path, b"0123456789").unwrap();
        assert_eq!(rd.read(&path, 3, 4).unwrap(), b"3456");
        assert_eq!(rd.read(&path, 8, 10).unwrap(), b"89"); /* Datei endet vorher */
        assert_eq!(rd.read(&format!("{path}.fehlt"), 0, 4).err().unwrap().code, Code::NotFound);
        fs.remove(&path).unwrap();
        println!("fs.async_read: Bereiche lesen ({} I/O-Threads)", rd.io_threads());
    }
    if let (Some(w), Some(fs)) = (ctx.worlds(), ctx.files()) {
        let path = std::env::temp_dir().join(format!("nhal-rust-{}.nworld", std::process::id()));
        let path = path.to_str().unwrap().to_string();
        let mut wr = w.create(&path).unwrap();
        wr.add(Some("kachel/0_0"), 0, b"Gras").unwrap();
        wr.add(None, 42, b"ohne Namen").unwrap();
        wr.finish().unwrap();
        let mut world = w.open(&path).unwrap();
        let entries = world.entries();
        assert_eq!(entries.len(), 2);
        assert!(entries[0].key < entries[1].key);
        let k = w.key("kachel/0_0");
        assert_eq!(world.find(k).unwrap().name.as_deref(), Some("kachel/0_0"));
        assert_eq!(world.read(k).unwrap(), b"Gras");
        assert_eq!(world.read(42).unwrap(), b"ohne Namen");
        assert_eq!(world.find(7), None);
        assert_eq!(world.read(7).err().unwrap().code, Code::NotFound);
        assert_eq!(w.crc32c(b"123456789"), 0xE306_9283);
        drop(world);
        let mut bytes = fs.read_all(&path).unwrap();
        let at = entries.iter().find(|e| e.key == k).unwrap().offset as usize;
        bytes[at] ^= 1; /* ein Datenbyte verfälschen */
        fs.write_all(&path, &bytes).unwrap();
        let mut world = w.open(&path).unwrap();
        assert_eq!(world.read(k).err().unwrap().code, Code::Io);
        drop(world);
        fs.remove(&path).unwrap();
        println!("fs.nworld: schreiben, Index, lesen, Prüfsumme");
    }
    if let Some(fonts) = ctx.fonts() {
        assert_eq!(fonts.load(b"kein Font").err().unwrap().code, Code::InvalidArgument);
        let mut f = fonts.load(TEST_FONT).unwrap();
        let a = f.glyph_index('A');
        assert_eq!(a, 1);
        assert_eq!(f.glyph_index('Z'), 0);
        let s = f.scale_for_pixel_height(20.0);
        assert!((s - 0.02).abs() < 1e-6);
        assert!((f.metrics(s).ascent - 16.0).abs() < 1e-4);
        let (g, px) = f.rasterize(a, s).unwrap();
        assert_eq!((g.x0, g.y0, g.x1, g.y1), (0, -10, 10, 0));
        assert!((g.advance - 12.0).abs() < 1e-4 && px.iter().all(|&v| v == 255) && px.len() == 100);
        assert_eq!(f.shape("AZA").unwrap(), vec![(1, 0), (0, 1), (1, 2)]);
        let axes = f.axes();
        assert_eq!(axes.len(), 1);
        assert!(axes[0].tag == tag(b"wght") && axes[0].min == 100.0 && axes[0].max == 900.0);
        f.set_variation(&[(tag(b"wght"), 900.0)]).unwrap();
        let g = f.glyph_info(a, 1.0).unwrap();
        assert_eq!((g.x1, g.advance), (800, 900.0));
        f.set_variation(&[]).unwrap();
        assert_eq!(f.glyph_info(a, 1.0).unwrap().x1, 500);
        println!("text.truetype: laden, Maße, rastern, shape, Achsen und Variation");
    }
    if let (Some(res), Some(tcp)) = (ctx.resolver(), ctx.tcp()) {
        assert_eq!(res.resolve("gibt-es-nicht.invalid", 80, None).err().unwrap().code, Code::NotFound);
        let local = res.resolve("localhost", 0, Some(Family::V4)).unwrap();
        assert!(!local.is_empty() && local.iter().all(|a| a.family == Family::V4 && a.bytes[0] == 127));
        assert_eq!(tcp.parse(&tcp.format(&local[0])).unwrap(), local[0]); /* Text hin und zurück */
        assert_eq!(tcp.parse("kein Text").err().unwrap().code, Code::InvalidArgument);

        /* Server und Client auf dem eigenen Rechner, nicht blockierend mit wait. */
        let mut server = tcp.listen(&local[0], 0).unwrap();
        let bound = server.local_address().unwrap();
        assert!(bound.port != 0);
        assert_eq!(server.accept().err().unwrap().code, Code::Busy);
        let mut client = tcp.connect(&bound).unwrap();
        assert!(server.wait(true, false, 5_000_000_000).unwrap().readable);
        let (mut conn, peer) = server.accept().unwrap();
        assert_eq!(peer.port, client.local_address().unwrap().port);
        client.wait(false, true, 5_000_000_000).unwrap();
        client.connected().unwrap();
        client.set_nodelay(true).unwrap();
        assert_eq!(client.send(b"hallo nhal").unwrap(), 10);
        client.shutdown_send().unwrap();
        let mut got = Vec::new();
        let mut buf = [0u8; 64];
        for _ in 0..500 {
            match conn.recv(&mut buf) {
                Ok(n) => got.extend_from_slice(&buf[..n]),
                Err(e) if e.code == Code::Busy => {
                    let _ = conn.wait(true, false, 10_000_000);
                }
                Err(e) => {
                    assert_eq!(e.code, Code::Unavailable); /* Ende nach shutdown_send */
                    break;
                }
            }
        }
        assert_eq!(got, b"hallo nhal");
        assert_eq!(conn.peer_address().unwrap(), client.local_address().unwrap());
        println!("net.resolve, net.socket_tcp: localhost, Text, Server, Verbindung, senden, Ende");
    }
    if let (Some(res), Some(udp)) = (ctx.resolver(), ctx.udp()) {
        let local = res.resolve("localhost", 0, Some(Family::V4)).unwrap()[0];
        let mut a = udp.open(&local).unwrap();
        let mut b = udp.open(&local).unwrap();
        let (aa, ba) = (a.local_address().unwrap(), b.local_address().unwrap());
        assert!(aa.port != 0 && ba.port != 0 && aa.port != ba.port);
        assert_eq!(udp.parse(&udp.format(&ba)).unwrap(), ba);
        assert_eq!(b.recv_from(64).unwrap(), None); /* noch nichts da: kein Fehler */
        a.send_to(&ba, b"ping").unwrap();
        a.send_to(&ba, b"zu lang fuer vier").unwrap();
        assert!(b.wait(5000).unwrap());
        let d = b.recv_from(64).unwrap().unwrap();
        assert_eq!((d.data.as_slice(), d.truncated, d.from), (&b"ping"[..], false, aa));
        assert!(b.wait(5000).unwrap());
        let d = b.recv_from(4).unwrap().unwrap();
        assert_eq!((d.data.as_slice(), d.truncated), (&b"zu l"[..], true));
        println!("net.socket_udp: zwei Sockets, senden, warten, empfangen, abgeschnitten");
    }
    if let Some(rnd) = ctx.random() {
        let (mut a, mut b) = ([0u8; 32], [0u8; 32]);
        rnd.fill(&mut a).unwrap();
        rnd.fill(&mut b).unwrap();
        assert_ne!(a, b);
        assert!((0..100).all(|_| rnd.below(6).unwrap() < 6));
        assert_eq!(rnd.below(0).err().unwrap().code, Code::InvalidArgument);
        println!("sys.random: fill, below");
    }
    if let Some(cal) = ctx.calendar() {
        let d = cal.to_utc(1_798_761_599_000_000_000).unwrap(); /* 2026-12-31 23:59:59 UTC */
        assert_eq!((d.year, d.month, d.day, d.hour, d.minute, d.second, d.weekday, d.yearday), (2026, 12, 31, 23, 59, 59, 4, 365));
        let f = DateTime { year: 2026, month: 12, day: 31, hour: 23, minute: 59, second: 59, ..Default::default() };
        assert_eq!(cal.from_fields(&f).unwrap(), 1_798_761_599_000_000_000);
        let now = cal.now().unwrap();
        let local = cal.to_local(now).unwrap();
        assert_eq!(cal.from_fields(&local).unwrap(), now);
        println!("time.calendar: UTC, Felder, Ortszeit (Versatz {} s)", local.utc_offset_s);
    }
    if let Some(stop) = ctx.stop_requests() {
        let sup = stop.supported();
        assert!(sup & stop_reasons::INTERRUPT != 0);
        stop.enable(stop_reasons::INTERRUPT).unwrap();
        assert_eq!(stop.take().unwrap(), 0);
        assert_eq!(stop.wait(1_000_000).unwrap(), None);
        stop.disable(stop_reasons::INTERRUPT).unwrap();
        println!("sys.stop_request: unterstützt {sup:#x}, enable, take, wait, disable");
    }
    if let Some(libs) = ctx.libraries() {
        let name = libs.file_name("plugin").unwrap();
        assert!(name.contains("plugin") && name.len() > 6, "{name}");
        assert_eq!(libs.open("nhal-gibt-es-nicht-xyz").err().unwrap().code, Code::NotFound);
        println!("sys.library: Dateiname {name}, fehlende Bibliothek");
    }
    if let (Some(polls), Some(res), Some(tcp)) = (ctx.polls(), ctx.resolver(), ctx.tcp()) {
        let local = res.resolve("localhost", 0, Some(Family::V4)).unwrap()[0];
        let mut server = tcp.listen(&local, 0).unwrap();
        let mut poller = polls.create().unwrap();
        unsafe { poller.add_tcp(&server, true, false, 7).unwrap() };
        assert_eq!(poller.wait(4, 1_000_000).err().unwrap().code, Code::Busy);
        let _client = tcp.connect(&server.local_address().unwrap()).unwrap();
        let ev = poller.wait(4, 5_000_000_000).unwrap();
        assert!(ev.len() == 1 && ev[0].key == 7 && ev[0].readable, "{ev:?}");
        poller.remove_tcp(&server).unwrap();
        std::thread::scope(|sc| {
            let waker = poller.waker();
            sc.spawn(move || {
                std::thread::sleep(std::time::Duration::from_millis(20));
                waker.wake().unwrap();
            });
            assert!(poller.wait(4, 5_000_000_000).unwrap().is_empty()); /* geweckt */
        });
        println!("net.poll: Server lesbar, Zeit um, aus anderem Thread geweckt");
    }
    if let Some(http) = ctx.http() {
        /* Kleiner Server mit std::net in einem Thread. */
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let server = std::thread::spawn(move || {
            use std::io::{Read, Write};
            for _ in 0..3 { /* Weiterleitung, Ziel, zweite Anfrage */
                let (mut c, _) = listener.accept().unwrap();
                let mut req = Vec::new();
                let mut buf = [0u8; 1024];
                while !req.windows(4).any(|w| w == b"\r\n\r\n") {
                    let n = c.read(&mut buf).unwrap();
                    req.extend_from_slice(&buf[..n]);
                }
                let text = String::from_utf8_lossy(&req).to_string();
                let reply: &[u8] = if text.starts_with("GET /weiter ") {
                    b"HTTP/1.1 302 Found\r\nLocation: /ziel\r\nContent-Length: 0\r\n\r\n"
                } else {
                    b"HTTP/1.1 200 OK\r\nX-Test: ja\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhallo\r\n6\r\n rust!\r\n0\r\n\r\n"
                };
                c.write_all(reply).unwrap();
            }
        });
        let (code, body) = http.get(&format!("http://127.0.0.1:{port}/weiter"), 10_000_000_000).unwrap();
        assert_eq!((code, body.as_slice()), (200, &b"hallo rust!"[..]));
        let mut r = http.start(&HttpRequest { url: &format!("http://127.0.0.1:{port}/"), headers: &["X-A: 1"], ..Default::default() }).unwrap();
        assert_eq!(r.read_to_end(10_000_000_000).unwrap(), b"hallo rust!");
        assert_eq!(r.header("x-test").unwrap().as_deref(), Some("ja"));
        assert_eq!(r.header("fehlt").unwrap(), None);
        assert!(r.headers().unwrap().iter().any(|(n, v)| n == "x-test" && v == "ja"));
        server.join().unwrap();
        assert_eq!(http.start(&HttpRequest { url: "ftp://x/", ..Default::default() }).err().unwrap().code, Code::InvalidArgument);
        println!("net.http: Weiterleitung, chunked, Kopfzeilen, falsche URL");
    }
    if let Some(procs) = ctx.processes() {
        if procs.has_pty() && !cfg!(windows) {
            let opts = SpawnOptions { flags: proc_flags::PTY | proc_flags::SEARCH_PATH, pty_cols: 100, pty_rows: 30, ..Default::default() };
            let mut p = procs.spawn("sh", &["-c", "stty size"], &opts).unwrap();
            let out = p.read_to_end(Stream::Stdout, 10_000_000_000).unwrap();
            assert!(String::from_utf8_lossy(&out).contains("30 100"), "{:?}", String::from_utf8_lossy(&out));
            let _ = p.resize(120, 40);
            println!("proc.spawn: Pseudo-Terminal 100 × 30");
        }
    }
    if let (Some(wr), Some(fs)) = (ctx.writer(), ctx.files()) {
        let path = std::env::temp_dir().join(format!("nhal-rust-{}.w", std::process::id()));
        let path = path.to_str().unwrap().to_string();
        assert_eq!(wr.write(&path, 0, b"0123456789", true, true).unwrap(), 10);
        assert_eq!(wr.write(&path, 4, b"xy", false, false).unwrap(), 2);
        assert_eq!(fs.read_all(&path).unwrap(), b"0123xy6789");
        assert_eq!(wr.write(&format!("{path}.ordner/fehlt"), 0, b"a", true, false).err().unwrap().code, Code::NotFound);
        fs.remove(&path).unwrap();
        println!("fs.async_write: anlegen, kürzen, an Stelle schreiben ({} I/O-Thread)", wr.io_threads());
    }
    if let Some(dec) = ctx.decoder() {
        /* WAV, 16 Bit, Stereo, 8000 Hz, 5 Frames: links k * 4096, rechts -k * 4096 */
        let mut wav = Vec::new();
        let data_len = 5u32 * 4;
        wav.extend_from_slice(b"RIFF");
        wav.extend_from_slice(&(36 + data_len).to_le_bytes());
        wav.extend_from_slice(b"WAVEfmt ");
        wav.extend_from_slice(&16u32.to_le_bytes());
        wav.extend_from_slice(&1u16.to_le_bytes()); /* PCM */
        wav.extend_from_slice(&2u16.to_le_bytes());
        wav.extend_from_slice(&8000u32.to_le_bytes());
        wav.extend_from_slice(&(8000u32 * 4).to_le_bytes());
        wav.extend_from_slice(&4u16.to_le_bytes());
        wav.extend_from_slice(&16u16.to_le_bytes());
        wav.extend_from_slice(b"data");
        wav.extend_from_slice(&data_len.to_le_bytes());
        for k in 0..5i16 {
            wav.extend_from_slice(&(k * 4096).to_le_bytes());
            wav.extend_from_slice(&(-k * 4096).to_le_bytes());
        }
        let info = dec.probe(&wav).unwrap();
        assert_eq!((info.container, info.sample_rate, info.channels, info.bits_per_sample, info.frames), (Container::Wav, 8000, 2, 16, 5));
        let (_, pcm) = dec.decode(&wav).unwrap();
        assert_eq!(pcm.len(), 10);
        assert!((pcm[2] - 0.125).abs() < 1e-6 && (pcm[3] + 0.125).abs() < 1e-6);
        let bad = dec.probe(b"kein Audio").err().unwrap();
        assert!(matches!(bad.code, Code::Unsupported | Code::InvalidArgument), "{bad:?}");
        let mut st = dec.stream(&wav).unwrap();
        assert_eq!(st.read(2).unwrap(), pcm[..4].to_vec());
        assert_eq!(st.tell(), 2);
        st.seek(4).unwrap();
        assert_eq!(st.read(8).unwrap(), pcm[8..].to_vec());
        assert!(st.read(8).unwrap().is_empty()); /* Ende */
        println!("audio.decode: probe, decode, Strom mit read, tell und seek (WAV)");
    }
    if let Some(procs) = ctx.processes() {
        /* Die Shell des Systems: Argumente ohne Shell-Deutung, Exit-Code, Umgebung, Eingabe. */
        let (sh, flag) = if cfg!(windows) { ("cmd", "/c") } else { ("sh", "-c") };
        let script = if cfg!(windows) { "echo %NHAL_RUST_X%& exit 5" } else { "echo \"$NHAL_RUST_X\"; exit 5" };
        let opts = SpawnOptions {
            env: Some(&["NHAL_RUST_X=a b"]),
            flags: proc_flags::SEARCH_PATH | proc_flags::PIPE_STDOUT,
            ..Default::default()
        };
        let mut p = procs.spawn(sh, &[flag, script], &opts).unwrap();
        assert!(p.pid() != 0);
        let out = p.read_to_end(Stream::Stdout, 10_000_000_000).unwrap();
        assert_eq!(String::from_utf8_lossy(&out).trim_end(), "a b");
        assert!(p.wait(false, false, true, 10_000_000_000).unwrap().exited);
        assert_eq!(p.status().unwrap().unwrap().exit_code, 5);
        drop(p);
        let missing = procs.spawn("nhal-gibt-es-nicht", &[], &SpawnOptions { flags: proc_flags::SEARCH_PATH, ..Default::default() });
        assert_eq!(missing.err().unwrap().code, Code::NotFound);
        /* Läuft, bis es beendet wird. */
        let long = if cfg!(windows) { "ping -n 30 127.0.0.1 >NUL" } else { "sleep 30" };
        let mut p = procs.spawn(sh, &[flag, long], &SpawnOptions { flags: proc_flags::SEARCH_PATH, ..Default::default() }).unwrap();
        assert_eq!(p.status().unwrap(), None);
        p.terminate(true).unwrap();
        assert!(p.wait(false, false, true, 10_000_000_000).unwrap().exited);
        assert!(p.status().unwrap().is_some());
        println!("proc.spawn: Shell mit Umgebung und Exit-Code, fehlendes Programm, hart beendet");
    }
    if let Some(ipc) = ctx.ipc() {
        let name = format!("nhal-rust-{}", std::process::id());
        assert_eq!(ipc.connect(&name).err().unwrap().code, Code::NotFound);
        assert!(ipc.listen("kein/name").is_err());
        let mut server = ipc.listen(&name).unwrap();
        assert_eq!(ipc.listen(&name).err().unwrap().code, Code::Busy);
        assert_eq!(server.accept().err().unwrap().code, Code::Busy);
        let mut client = ipc.connect(&name).unwrap();
        assert!(server.wait(true, false, 5_000_000_000).unwrap().readable);
        let mut conn = server.accept().unwrap();
        let _ = client.wait(false, true, 5_000_000_000);
        assert_eq!(client.send(b"hallo").unwrap(), 5);
        drop(client);
        let (mut got, mut buf) = (Vec::new(), [0u8; 16]);
        for _ in 0..500 {
            match conn.recv(&mut buf) {
                Ok(n) => got.extend_from_slice(&buf[..n]),
                Err(e) if e.code == Code::Busy => {
                    let _ = conn.wait(true, false, 10_000_000);
                }
                Err(e) => {
                    assert_eq!(e.code, Code::Unavailable);
                    break;
                }
            }
        }
        assert_eq!(got, b"hallo");
        println!("ipc.local_socket: Name frei, belegt, verbinden, senden, Ende");
    }
    if let (Some(wsf), Some(res), Some(tcp)) = (ctx.websockets(), ctx.resolver(), ctx.tcp()) {
        assert!(wsf.connect("http://localhost/").is_err());
        /* Gegenstelle: eigener TCP-Server, der den Handshake liest und dann auflegt. */
        let local = res.resolve("localhost", 0, Some(Family::V4)).unwrap()[0];
        let mut server = tcp.listen(&local, 0).unwrap();
        let bound = server.local_address().unwrap();
        let mut ws = wsf.connect(&format!("ws://{}/pfad", tcp.format(&bound))).unwrap();
        assert!(ws.send_text("zu früh").is_err()); /* vor dem Handshake */
        let mut req = Vec::new();
        let mut conn = None;
        for _ in 0..500 {
            let _ = ws.wait(1);
            if conn.is_none() {
                if let Ok((c, _)) = server.accept() {
                    conn = Some(c);
                }
                continue;
            }
            let c = conn.as_mut().unwrap();
            let mut buf = [0u8; 512];
            match c.recv(&mut buf) {
                Ok(n) => req.extend_from_slice(&buf[..n]),
                Err(e) if e.code == Code::Busy => {}
                Err(e) => panic!("{e:?}"),
            }
            if req.windows(4).any(|w| w == b"\r\n\r\n") {
                break;
            }
        }
        let req = String::from_utf8_lossy(&req).to_ascii_lowercase();
        assert!(req.starts_with("get /pfad http/1.1\r\n") && req.contains("upgrade: websocket"), "{req}");
        drop(conn);
        for _ in 0..500 {
            if ws.state() == WsState::Closed {
                break;
            }
            let _ = ws.wait(10);
        }
        assert_eq!((ws.state(), ws.close_code()), (WsState::Closed, 1006));
        assert_eq!(ws.recv(64).err().unwrap().code, Code::Unavailable);
        println!("net.websocket: falsches Schema, Handshake-Anfrage, Abbruch ohne Close (1006)");
    }
    if let Some(cr) = ctx.crash_reports() {
        let dir = std::env::temp_dir().join(format!("nhal-rust-crash-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let dir_s = dir.to_str().unwrap();
        assert_eq!(cr.install(dir_s, "kein/name", None).err().unwrap().code, Code::InvalidArgument);
        cr.install(dir_s, "nhal-rust", Some("1.0")).unwrap();
        let report = cr.write_report("sollte nie passieren").unwrap();
        let body = std::fs::read_to_string(&report).unwrap();
        assert!(body.contains("sollte nie passieren") && body.contains("nhal-rust"), "{body}");
        assert_eq!(cr.previous().unwrap(), None); /* nur Berichte früherer Läufe */
        cr.set_core_dump(CoreDump::Off).unwrap();
        assert!(!cr.core_dump_info().unwrap().0);
        cr.set_core_dump(CoreDump::System).unwrap();
        cr.uninstall();
        std::fs::remove_dir_all(&dir).unwrap();
        println!("sys.crash_report: install, Bericht ohne Absturz, previous, Speicherabzug aus");
    }
    if let Some(sch) = ctx.scheduler() {
        use std::sync::{Arc, Mutex};
        let log = Arc::new(Mutex::new(Vec::new()));
        let (l1, l2, l3) = (log.clone(), log.clone(), log.clone());
        let a = sch.submit(Priority::Normal, &[], move || l1.lock().unwrap().push("a")).unwrap();
        let b = sch.submit(Priority::Low, &[a], move || l2.lock().unwrap().push("b")).unwrap();
        let c = sch.submit(Priority::High, &[a, b, Task::NONE], move || l3.lock().unwrap().push("c")).unwrap();
        sch.wait(c);
        assert!(sch.is_done(a) && sch.is_done(b) && sch.is_done(c) && sch.is_done(Task::NONE));
        assert_eq!(*log.lock().unwrap(), ["a", "b", "c"]); /* Reihenfolge durch Abhängigkeiten */
        let sum = Arc::new(std::sync::atomic::AtomicU64::new(0));
        for i in 1..=100u64 {
            let s = sum.clone();
            sch.submit(Priority::Normal, &[], move || {
                s.fetch_add(i, std::sync::atomic::Ordering::Relaxed);
            })
            .unwrap();
        }
        sch.submit(Priority::Normal, &[], || panic!("absichtlich")).unwrap();
        sch.wait_all();
        assert_eq!(sum.load(std::sync::atomic::Ordering::Relaxed), 5050);
        assert!(sch.capacity() >= 100);
        println!("thread.scheduler: Abhängigkeiten, 100 Aufgaben, Panic abgefangen ({} Worker)", sch.worker_count());
    }
    if let Some(mx) = ctx.mixers() {
        let m = mx.create(48000, 2, 0, 2).unwrap();
        let tone = Sound { samples: vec![1.0f32; 100].into(), channels: 1, sample_rate: 48000 };
        let v = m.play(&tone, &PlayOptions::default()).unwrap();
        assert!(m.playing(v) && m.voices_active() <= 1);
        m.bus_filter(1, BusFilter::Lowpass, 2000.0, 0.707).unwrap();
        m.bus_reverb(1, 0.5, 0.5, 0.0).unwrap();
        m.bus_volume(0, 1.0).unwrap();
        /* Render-Seite auf einem eigenen Thread, wie in einer Audioausgabe. */
        let mut r = m.renderer();
        let out = std::thread::spawn(move || {
            let mut buf = vec![0f32; 2 * 256];
            r.render(&mut buf);
            buf
        })
        .join()
        .unwrap();
        assert!(out.iter().any(|&x| x > 0.1), "Mischer liefert Signal");
        assert!(!m.playing(v), "Stimme nach 100 Frames fertig");
        let sv = m.stream_play(1, 48000, &PlayOptions::default()).unwrap();
        m.stream_queue(sv, vec![0.5; 32], 1).unwrap();
        m.stream_queue(sv, vec![0.5; 32], 1).unwrap();
        let mut r = m.renderer();
        let mut buf = vec![0f32; 2 * 128];
        r.render(&mut buf);
        assert_eq!(m.stream_played(sv), 2);
        m.stop(sv).unwrap();
        println!("audio.mixer: Stimme, Bus mit Filter und Hall, Rendern auf eigenem Thread, Strom mit zwei Puffern");
    }
    if let Some(ao) = ctx.audio_outputs() {
        let calls = std::sync::Arc::new(std::sync::atomic::AtomicU64::new(0));
        let c = calls.clone();
        match ao.open(0, 2, 0, move |out: &mut [f32], _ch| {
            out.fill(0.0); /* Stille */
            c.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        }) {
            Err(e) => {
                assert_eq!(e.code, Code::Unavailable, "{e:?}");
                println!("audio.output: kein Gerät – {}", e.reason);
            }
            Ok((mut st, fmt)) => {
                assert!(fmt.sample_rate > 0 && fmt.channels == 2);
                st.start().unwrap();
                for _ in 0..200 {
                    if st.frames_rendered() > 0 {
                        break;
                    }
                    std::thread::sleep(std::time::Duration::from_millis(10));
                }
                st.stop().unwrap();
                println!(
                    "audio.output: {} Hz, {} Kanäle, {} Frames gerendert, Zustand {:?}",
                    fmt.sample_rate,
                    fmt.channels,
                    st.frames_rendered(),
                    st.state()
                );
            }
        }
    }
    if let Some(mic) = ctx.audio_inputs() {
        /* Nur öffnen, nie aufnehmen oder fragen: Das Mikrofon soll beim Testen nicht ungefragt angehen. */
        let unknown = CaptureOptions { device: Some("gibt-es-nicht".into()), ..Default::default() };
        assert_eq!(mic.open(&unknown).err().unwrap().code, Code::NotFound);
        let list = mic.devices().unwrap_or_default();
        match mic.open(&CaptureOptions::default()) {
            Err(e) => {
                assert_eq!(e.code, Code::Unavailable, "{e:?}");
                println!("audio.input: {} Geräte, {}", list.len(), e.reason);
            }
            Ok((mut c, f)) => {
                assert!(f.channels == 1 && f.sample_rate >= 8000 && f.buffer_frames >= 1024);
                assert_eq!((c.state(), c.available(), c.dropped()), (CaptureState::Stopped, 0, 0));
                assert_eq!(c.read(&mut [0.0; 16]), 0);
                if mic.permission() == MicPermission::Pending {
                    assert_eq!(c.start().err().unwrap().code, Code::Busy);
                }
                println!("audio.input: {} Geräte, {} Hz Mono, Erlaubnis {:?}", list.len(), f.sample_rate, mic.permission());
            }
        }
    }
    if let Some(sh) = ctx.shell() {
        let dir = sh.program_dir().unwrap();
        assert!(std::path::Path::new(&dir).is_dir() && !dir.ends_with('/'));
        assert!(std::path::Path::new(&sh.resource_dir().unwrap()).is_dir());
        let data = sh.user_data_dir("nhal-rust-test").unwrap();
        assert!(std::path::Path::new(&data).is_dir());
        let _ = std::fs::remove_dir(&data);
        assert_eq!(sh.user_data_dir("a/b").err().unwrap().code, Code::InvalidArgument);
        println!("sys.shell: Programm-, Ressourcen- und Nutzerdaten-Ordner");
    }
    drop(ctx);

    /* Nach dem Ende geht ein neuer Kontext. */
    assert!(Context::new(&[Request::required::<TimeMonotonic>()]).is_ok());
}

/// Selbst signiertes EC-Zertifikat für localhost über das openssl-Werkzeug; None ohne Werkzeug.
fn test_cert() -> Option<(std::path::PathBuf, std::path::PathBuf)> {
    let dir = std::env::temp_dir().join(format!("nhal-rs-tls-{}", std::process::id()));
    std::fs::create_dir_all(&dir).ok()?;
    let conf = dir.join("req.cnf");
    std::fs::write(
        &conf,
        "[req]\ndistinguished_name=dn\nx509_extensions=ext\nprompt=no\n[dn]\nCN=localhost\n\
         [ext]\nsubjectAltName=DNS:localhost\nbasicConstraints=critical,CA:TRUE\n\
         keyUsage=critical,digitalSignature,keyEncipherment,keyCertSign\nextendedKeyUsage=serverAuth\n",
    )
    .ok()?;
    let (cert, key) = (dir.join("cert.pem"), dir.join("key.pem"));
    let ok = std::process::Command::new("openssl")
        .args(["req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes", "-sha256", "-days", "2"])
        .arg("-keyout").arg(&key).arg("-out").arg(&cert).arg("-config").arg(&conf)
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::null())
        .status()
        .map(|s| s.success())
        .unwrap_or(false);
    ok.then_some((cert, key))
}

/// net.tls-Server gegen den eigenen Client: Handshake, Echo, Fehlerwege.
fn tls_server(tls: &nhal::Tls) {
    if !tls.has_server() {
        println!("net.tls: Server fehlt in diesem Backend");
        return;
    }
    let Some((cert, key)) = test_cert() else {
        println!("net.tls: kein openssl-Werkzeug – Server-Durchlauf übersprungen");
        return;
    };
    let (cert, key) = (cert.to_str().unwrap(), key.to_str().unwrap());
    let any = nhal::Address::v4([127, 0, 0, 1], 0);
    assert_eq!(tls.listen(&any, 0, cert, "gibt-es-nicht.pem").err().unwrap().code, Code::NotFound);
    assert_eq!(tls.listen(&any, 0, key, cert).err().unwrap().code, Code::InvalidArgument);
    let mut l = tls.listen(&any, 0, cert, key).unwrap();
    let bound = l.address().unwrap();
    assert!(bound.port != 0);
    assert_eq!(l.accept().err().unwrap().code, Code::Busy);
    let mut c = tls.connect("127.0.0.1", bound.port, Some(cert), Some("localhost")).unwrap();
    l.wait(5_000_000_000).unwrap();
    let (mut s, peer) = l.accept().unwrap();
    assert_eq!(peer.bytes[..4], [127, 0, 0, 1]);
    let busy = |r: &Result<(), nhal::Error>| matches!(r, Err(e) if e.code == Code::Busy);
    let (mut cs, mut ss) = (c.state(), s.state());
    for _ in 0..2000 {
        if !busy(&cs) && !busy(&ss) {
            break;
        }
        let _ = c.wait(true, true, 1_000_000);
        let _ = s.wait(true, true, 1_000_000);
        cs = c.state();
        ss = s.state();
    }
    cs.unwrap();
    ss.unwrap();
    assert!(c.version() >= 12 && c.version() == s.version());
    assert_eq!(c.send(b"hallo").unwrap(), 5);
    let mut buf = [0u8; 16];
    let mut got = Vec::new();
    for _ in 0..2000 {
        match s.recv(&mut buf) {
            Ok(n) => got.extend_from_slice(&buf[..n]),
            Err(e) if e.code == Code::Busy => {
                let _ = s.wait(true, false, 1_000_000);
            }
            Err(e) => panic!("recv: {e:?}"),
        }
        if got.len() >= 5 {
            break;
        }
    }
    assert_eq!(got, b"hallo");
    println!("net.tls: eigener Server, TLS 1.{} mit dem eigenen Client, Echo geprüft", c.version() % 10);
    if let Some(dir) = std::path::Path::new(cert).parent() {
        let _ = std::fs::remove_dir_all(dir);
    }
}
