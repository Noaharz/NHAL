// Ein Test statt mehrerer: NHAL erlaubt nur einen aktiven Kontext, Cargo
// würde mehrere Tests parallel laufen lassen.
use nhal::{Code, Context, Request, SysInfo, TimeMonotonic};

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
    drop(ctx);

    /* Nach dem Ende geht ein neuer Kontext. */
    assert!(Context::new(&[Request::required::<TimeMonotonic>()]).is_ok());
}
