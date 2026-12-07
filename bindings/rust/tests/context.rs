// Ein Test statt mehrerer: NHAL erlaubt nur einen aktiven Kontext, Cargo
// würde mehrere Tests parallel laufen lassen.
use nhal::{Code, Context, FsFile, NetTls, OpenFlags, Request, SeekFrom, SysInfo, Tensor, TensorBasic, TimeMonotonic};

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
        Request::optional::<FsFile>(),
        Request::optional::<TensorBasic>(),
        Request::optional::<NetTls>(),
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
    }
    drop(ctx);

    /* Nach dem Ende geht ein neuer Kontext. */
    assert!(Context::new(&[Request::required::<TimeMonotonic>()]).is_ok());
}
