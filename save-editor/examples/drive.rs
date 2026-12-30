//! Runs the window by a script and writes pictures of it, to check the look and the keys without a person.
//!
//!     cargo run --release --example drive -- SCRIPT FOLDER [SAVE]
//!
//! One step per line: `key Tab`, `key Shift+ArrowUp`, `key Cmd+S`, `click X Y`, `move X Y`, `text WORDS`, `language CODE`, `wait N` (frames) and `shot NAME`
//! (NAME.ppm). `close` asks the window to close as a person would. Set FFX_SAVE_EDITOR_DATA to keep recent files and backups apart.

use eframe::egui::{self, Event, Key, Modifiers, PointerButton};
use ffx_save_editor::{gui::FfxSaveEditorApp, look, words};
use std::{collections::VecDeque, path::PathBuf};

struct Driver {
    app: FfxSaveEditorApp,
    steps: VecDeque<String>,
    folder: PathBuf,
    rest: u32,
    shot: Option<String>,
}

impl eframe::App for Driver {
    fn raw_input_hook(&mut self, ctx: &egui::Context, raw: &mut egui::RawInput) {
        for event in &raw.events {
            if let (Event::Screenshot { image, .. }, Some(name)) = (event, self.shot.take()) {
                let mut out = format!("P6 {} {} 255\n", image.width(), image.height()).into_bytes();
                out.extend(image.pixels.iter().flat_map(|c| [c.r(), c.g(), c.b()]));
                std::fs::write(self.folder.join(name + ".ppm"), out).unwrap();
            }
        }
        // The person's own mouse and keys stay out of it.
        raw.events.retain(|e| matches!(e, Event::Screenshot { .. }));
        raw.modifiers = Modifiers::NONE;
        ctx.request_repaint();
        if self.shot.is_some() {
            return;
        }
        if self.rest > 0 {
            self.rest -= 1;
            return;
        }
        let Some(step) = self.steps.pop_front() else {
            for sentence in words::missing() {
                println!("no translation: {sentence}");
            }
            std::process::exit(0);
        };
        self.rest = 4;
        let (what, with) = step.split_once(' ').unwrap_or((&step, ""));
        let point = || {
            let mut n = with.split_whitespace().map(|v| v.parse::<f32>().unwrap());
            egui::pos2(n.next().unwrap(), n.next().unwrap())
        };
        match what {
            "key" => {
                let (mut modifiers, mut name) = (Modifiers::NONE, with);
                while let Some((m, rest)) = name.split_once('+') {
                    modifiers |= if m == "Shift" { Modifiers::SHIFT } else { Modifiers::COMMAND | Modifiers::MAC_CMD };
                    name = rest;
                }
                let key = Key::from_name(name).unwrap_or_else(|| panic!("key {name}"));
                raw.modifiers = modifiers;
                for pressed in [true, false] {
                    raw.events.push(Event::Key { key, physical_key: None, pressed, repeat: false, modifiers });
                }
            }
            "move" => raw.events.push(Event::PointerMoved(point())),
            "click" => {
                let pos = point();
                raw.events.push(Event::PointerMoved(pos));
                for pressed in [true, false] {
                    raw.events.push(Event::PointerButton {
                        pos,
                        button: PointerButton::Primary,
                        pressed,
                        modifiers: Modifiers::NONE,
                    });
                }
            }
            "language" => words::set_language(words::from_code(with).unwrap()),
            "text" => raw.events.push(Event::Text(with.into())),
            "wait" => self.rest = with.parse().unwrap(),
            "close" => ctx.send_viewport_cmd(egui::ViewportCommand::Close),
            "shot" => {
                self.shot = Some(with.into());
                ctx.send_viewport_cmd(egui::ViewportCommand::Screenshot(Default::default()));
            }
            other => panic!("step {other}"),
        }
        self.app.raw_input_hook(ctx, raw);
    }

    fn update(&mut self, ctx: &egui::Context, frame: &mut eframe::Frame) {
        self.app.update(ctx, frame);
    }
}

fn main() -> eframe::Result {
    let args: Vec<String> = std::env::args().collect();
    let script = std::fs::read_to_string(&args[1]).expect("the script");
    let steps = script.lines().filter(|l| !l.is_empty() && !l.starts_with('#')).map(str::to_owned).collect();
    let folder = PathBuf::from(&args[2]);
    let save = args.get(3).map(PathBuf::from);
    let viewport = egui::ViewportBuilder::default().with_inner_size([1005.0, 760.0]).with_active(false);
    let options = eframe::NativeOptions { viewport, ..Default::default() };
    eframe::run_native(
        "FFX Save Editor (driven)",
        options,
        Box::new(move |cc| {
            look::setup(&cc.egui_ctx);
            Ok(Box::new(Driver { app: FfxSaveEditorApp::new(save), steps, folder, rest: 10, shot: None }))
        }),
    )
}
