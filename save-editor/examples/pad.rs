//! Prints what the window would get from a game controller: pad SECONDS. tests/virtual_pad.py plays a controller for it.
use ffx_save_editor::pad::Pad;
use std::time::{Duration, Instant};

fn main() {
    let seconds: u64 = std::env::args().nth(1).and_then(|s| s.parse().ok()).unwrap_or(10);
    let pad = Pad::new(Default::default());
    println!("ready");
    let end = Instant::now() + Duration::from_secs(seconds);
    while Instant::now() < end {
        let p = pad.take(true);
        let k = p.keys;
        let names = [
            (k.up, "up"),
            (k.down, "down"),
            (k.side < 0, "left"),
            (k.side > 0, "right"),
            (k.enter, "enter"),
            (k.escape, "escape"),
            (k.page < 0, "previous page"),
            (k.page > 0, "next page"),
            (p.save, "save"),
            (p.undo, "undo"),
        ];
        for (_, name) in names.iter().filter(|n| n.0) {
            println!("{name}");
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}
