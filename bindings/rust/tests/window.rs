//! window.basic über die Rust-Bindings. Läuft ohne Test-Harness im
//! Hauptthread, weil macOS Fenster nur dort erlaubt.

use nhal::{
    mods, window_flags, Code, Context, Event, EventKind, Key, KeyEvent, MouseButton, MouseEvent, PenEvent, PointerPhase,
    Request, WindowBasic,
};

fn main() {
    let ctx = Context::new(&[Request::optional::<WindowBasic>()]).expect("nhal_init");
    let Some(w) = ctx.windows() else {
        println!("window: window.basic nicht aktiv");
        return;
    };

    /* Synthetische Ereignisse: hin und zurück durch die Warteschlange. */
    let mouse = MouseEvent { x: 3.0, y: 4.0, dx: 0.0, dy: 0.0, button: MouseButton::Right, buttons: 2, clicks: 1, mods: 0 };
    let sent = vec![
        Event::new(0, EventKind::KeyDown(KeyEvent { key: Key::A, mods: mods::SHIFT, repeat: false, native: 0 })),
        Event::new(0, EventKind::TextInput("grüß".into())),
        Event::new(0, EventKind::MouseDown(mouse)),
        Event::new(0, EventKind::FileDrop { path: "/daten/a b.txt".into(), x: 1.0, y: 2.0, index: 0, count: 1 }),
        Event::new(
            0,
            EventKind::Pen(PenEvent {
                id: 7,
                phase: PointerPhase::Move,
                x: 5.0,
                y: 6.0,
                pressure: 0.5,
                tilt_x: 0.25,
                tilt_y: -0.25,
                eraser: true,
                contact: false,
                buttons: 1,
            }),
        ),
        Event::new(0, EventKind::Quit),
    ];
    for e in &sent {
        w.push_event(e).unwrap();
    }
    let bad = Event::new(0, EventKind::KeyDown(KeyEvent { key: Key(9999), mods: 0, repeat: false, native: 0 }));
    assert_eq!(w.push_event(&bad).err().unwrap().code, Code::InvalidArgument);
    let mut got = Vec::new();
    while let Some(e) = w.next_event() {
        if e.synthetic {
            got.push(Event { time: 0.0, ..e });
        }
    }
    assert_eq!(got, sent);
    println!("window: synthetische Ereignisse (Taste, Text, Maus, Drop, Stift, Quit) hin und zurück");

    let win = match w.create("NHAL – Rust", 320, 200, window_flags::RESIZABLE | window_flags::HIDDEN) {
        Ok(win) => win,
        Err(e) if e.code == Code::Unavailable => {
            println!("window: keine Fensteroberfläche – {}", e.reason);
            return;
        }
        Err(e) => panic!("{e:?}"),
    };
    let size = win.size().unwrap();
    assert!(size.width == 320 && size.height == 200 && size.scale >= 1.0, "{size:?}");
    win.set_title("NHAL – Titel").unwrap();

    /* Taste über den Weg der Plattform. */
    win.inject_key(Key::W, true, 0).unwrap();
    win.inject_key(Key::W, false, 0).unwrap();
    let mut down = false;
    for _ in 0..200 {
        w.wait_events(10);
        while let Some(e) = w.next_event() {
            if let EventKind::KeyDown(k) = e.kind {
                down |= k.key == Key::W && e.window == win.id() && !e.synthetic;
            }
        }
        if down {
            break;
        }
    }
    assert!(down, "KEY_DOWN W nach inject_key");

    win.set_size(400, 300).unwrap();
    let mut resized = false;
    for _ in 0..300 {
        w.wait_events(10);
        while let Some(e) = w.next_event() {
            if let EventKind::Resize(s) = e.kind {
                resized |= e.window == win.id() && s.width == 400 && s.height == 300 && s.pixel_width >= 400;
            }
        }
        if resized {
            break;
        }
    }
    assert!(resized, "RESIZE auf 400×300");

    let mut frames = 0;
    w.run(|| {
        frames += 1;
        frames < 3
    })
    .unwrap();
    assert_eq!(frames, 3);
    drop(win);
    println!("window: Fenster, Größe, Titel, inject_key, set_size mit RESIZE, run (3 Bilder)");
}
