//! A game controller moves the cursor like the arrow keys. It is read on a thread of its own, which wakes the window.

use crate::look::Keys;
use eframe::egui;
use gilrs::{Axis, Button, Event, EventType, Gilrs};
use std::sync::mpsc::{channel, Receiver};
use std::time::{Duration, Instant};

/// Save is asked for with Start; everything else is a key that also exists on the keyboard.
#[derive(Default, Clone, Copy)]
pub struct Pressed {
    pub keys: Keys,
    pub save: bool,
    pub undo: bool,
}

pub struct Pad(Receiver<Pressed>);

const FIRST_REPEAT: Duration = Duration::from_millis(350);
const REPEAT: Duration = Duration::from_millis(70);

fn keys_of(button: Button) -> Pressed {
    let mut p = Pressed::default();
    match button {
        Button::DPadUp => p.keys.up = true,
        Button::DPadDown => p.keys.down = true,
        Button::DPadLeft => p.keys.side = -1,
        Button::DPadRight => p.keys.side = 1,
        Button::South => p.keys.enter = true,
        Button::East => p.keys.escape = true,
        Button::LeftTrigger => p.keys.page = -1,
        Button::RightTrigger => p.keys.page = 1,
        Button::West => p.undo = true,
        Button::Start => p.save = true,
        _ => {}
    }
    p
}

/// The stick as a button of the cross
fn stick(axis: Axis, value: f32) -> Option<Button> {
    match axis {
        Axis::LeftStickX if value < -0.6 => Some(Button::DPadLeft),
        Axis::LeftStickX if value > 0.6 => Some(Button::DPadRight),
        Axis::LeftStickY if value < -0.6 => Some(Button::DPadDown),
        Axis::LeftStickY if value > 0.6 => Some(Button::DPadUp),
        _ => None,
    }
}

fn is_direction(b: Button) -> bool {
    matches!(b, Button::DPadUp | Button::DPadDown | Button::DPadLeft | Button::DPadRight)
}

impl Pad {
    pub fn new(ctx: egui::Context) -> Self {
        let (send, receive) = channel();
        std::thread::spawn(move || {
            let Ok(mut gilrs) = Gilrs::new() else {
                return;
            };
            let mut held: Option<(Button, Instant)> = None;
            loop {
                let wait = held.map_or(Duration::from_secs(3600), |(_, at)| at.saturating_duration_since(Instant::now()));
                let mut out = None;
                match gilrs.next_event_blocking(Some(wait.max(Duration::from_millis(1)))) {
                    Some(Event { event: EventType::ButtonPressed(b, _), .. }) => {
                        out = Some(b);
                        held = is_direction(b).then(|| (b, Instant::now() + FIRST_REPEAT)).or(held);
                    }
                    Some(Event { event: EventType::ButtonReleased(b, _), .. }) => held = held.filter(|h| h.0 != b),
                    Some(Event { event: EventType::AxisChanged(axis, value, _), .. })
                        if matches!(axis, Axis::LeftStickX | Axis::LeftStickY) =>
                    {
                        let now = stick(axis, value);
                        if now.is_none() || held.map(|h| h.0) != now {
                            held = now.map(|b| (b, Instant::now() + FIRST_REPEAT));
                            out = now;
                        }
                    }
                    Some(Event { event: EventType::Disconnected, .. }) => held = None,
                    _ => {}
                }
                if let Some((b, at)) = held.filter(|h| h.1 <= Instant::now()) {
                    out = Some(b);
                    held = Some((b, at.max(Instant::now()) + REPEAT));
                }
                if let Some(b) = out {
                    if send.send(keys_of(b)).is_err() {
                        return;
                    }
                    ctx.request_repaint();
                }
            }
        });
        Self(receive)
    }

    /// What was pressed since the last call. A window without the focus ignores it: the player may be in the game.
    pub fn take(&self, focused: bool) -> Pressed {
        let mut all = Pressed::default();
        for p in self.0.try_iter().filter(|_| focused) {
            all.keys = all.keys.with(p.keys);
            all.save |= p.save;
            all.undo |= p.undo;
        }
        all
    }
}
