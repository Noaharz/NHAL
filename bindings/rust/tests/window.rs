//! window.basic über die Rust-Bindings. Läuft ohne Test-Harness im
//! Hauptthread, weil macOS Fenster nur dort erlaubt.

use nhal::{
    mods, window_flags, Code, Context, Event, EventKind, Key, KeyEvent, MouseButton, MouseEvent, PenEvent, PointerPhase,
    Request, WindowBasic, WindowState, InputState, InputGamepad, InputActions, Binding, WheelEvent,
};

fn main() {
    let ctx = Context::new(&[
        Request::optional::<WindowBasic>(),
        Request::optional::<InputState>(),
        Request::optional::<InputGamepad>(),
        Request::optional::<InputActions>(),
    ])
    .expect("nhal_init");
    input(&ctx);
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

    /* Zustand: versteckt gilt der Wunsch bis show(true). */
    win.set_state(WindowState::Maximized).unwrap();
    assert_eq!(win.state(), WindowState::Maximized);
    win.set_state(WindowState::Normal).unwrap();
    assert_eq!(win.state(), WindowState::Normal);
    /* Tastennamen: feste Namen und ein Zeichen aus dem Layout. */
    assert_eq!(w.key_name(Key::F5).unwrap(), "F5");
    assert_eq!(w.key_name(Key::ENTER).unwrap(), "Enter");
    let a = w.key_name(Key::A).unwrap();
    assert!(!a.is_empty() && a.chars().count() == 1, "{a:?}");
    assert_eq!(w.key_name(Key::UNKNOWN).err().unwrap().code, Code::InvalidArgument);
    println!("window: Zustand (versteckt gemerkt), Tastennamen (A = {a}, Y = {})", w.key_name(Key::Y).unwrap());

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

/// input.state, input.actions und input.gamepad mit selbst gebauten Ereignissen.
fn input(ctx: &Context) {
    let Some(st) = ctx.input() else {
        println!("input: input.state nicht aktiv");
        return;
    };
    let key = |k: Key| EventKind::KeyDown(KeyEvent { key: k, mods: 0, repeat: false, native: 0 });
    let click = MouseEvent { x: 10.0, y: 20.0, dx: 0.0, dy: 0.0, button: MouseButton::Left, buttons: 1, clicks: 2, mods: 0 };
    st.begin_frame();
    for k in [
        key(Key::SPACE),
        EventKind::MouseDown(click),
        EventKind::TextInput("hi".into()),
        EventKind::MouseWheel(WheelEvent { dx: 0.0, dy: 1.5, precise: false, mods: 0, x: 10.0, y: 20.0 }),
    ] {
        st.feed(&Event::new(1, k)).unwrap();
    }
    assert!(st.key_pressed(Key::SPACE) && st.key_down(Key::SPACE) && !st.key_down(Key::A));
    assert!(st.mouse_pressed(MouseButton::Left) && st.mouse_clicks(MouseButton::Left) == 2);
    assert_eq!((st.mouse_position(), st.wheel(), st.text()), ((10.0, 20.0), (0.0, 1.5), "hi".to_string()));
    st.begin_frame();
    assert!(st.key_down(Key::SPACE) && !st.key_pressed(Key::SPACE) && st.text().is_empty()); /* Flanken nur einen Frame */
    st.feed(&Event::new(1, EventKind::KeyUp(KeyEvent { key: Key::SPACE, mods: 0, repeat: false, native: 0 }))).unwrap();
    assert!(st.key_released(Key::SPACE) && !st.key_down(Key::SPACE));
    st.reset();
    println!("input.state: Tasten, Maus mit Doppelklick, Rad, Text, Flanken über zwei Frames");

    let pads = ctx.gamepads();
    if let Some(g) = &pads {
        g.poll();
        assert!(g.state(0).is_some() && g.state(99).is_none());
        assert_eq!(g.rumble(99, 1.0, 1.0, 100).unwrap_err().code, nhal::Code::InvalidArgument);
        if let Some(free) = (0..8).find(|&i| !g.state(i).unwrap().connected) {
            assert!(!g.features(free).rumble);
            assert_eq!(g.rumble(free, 0.5, 0.5, 100).unwrap_err().code, nhal::Code::NotFound);
            assert_eq!(g.trigger_resistance(free, true, 0.0, 0.5).unwrap_err().code, nhal::Code::NotFound);
        }
        println!("input.gamepad: {} verbunden, Plätze geprüft", g.connected_count());
    }
    let Some(act) = ctx.actions() else { return };
    act.load_default().unwrap();
    let jump = act.find("jump").unwrap();
    let move_x = act.find("move_x").unwrap();
    assert!(act.find("gibt-es-nicht").is_none());
    let boost = act.define("boost").unwrap();
    assert_eq!(act.define("boost").unwrap(), boost);
    act.bind(boost, Binding::Key(Key::B), 0.5, 0.0).unwrap();
    act.bind(boost, Binding::MouseWheelY, 1.0, 0.0).unwrap();
    assert_eq!(act.name(boost).as_deref(), Some("boost"));
    st.begin_frame();
    st.feed(&Event::new(1, key(Key::SPACE))).unwrap();
    st.feed(&Event::new(1, key(Key::D))).unwrap();
    st.feed(&Event::new(1, key(Key::B))).unwrap();
    act.update(&st, pads.as_ref(), 0);
    assert!(act.pressed(jump) && act.down(jump));
    assert_eq!((act.value(move_x), act.value(boost)), (1.0, 0.5));
    assert!(act.down(boost) && act.count() >= 9);
    println!("input.actions: Standardbelegung, eigene Aktion mit Taste und Rad, Werte und Flanken");
}
