//! The languages of the window. English is written in the code; other languages have a list of the same sentences.
//! Names from the game stay as they are on the disc.

mod pl;

use std::collections::{BTreeSet, HashMap};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Mutex, OnceLock};

pub const LANGUAGES: [&str; 2] = ["English", "Polski"];
const CODES: [&str; 2] = ["en", "pl"];

static CHOSEN: AtomicUsize = AtomicUsize::new(0);
/// Sentences without a translation, for `examples/drive.rs`
static MISSING: Mutex<BTreeSet<String>> = Mutex::new(BTreeSet::new());

fn polish() -> &'static HashMap<&'static str, &'static str> {
    static MAP: OnceLock<HashMap<&'static str, &'static str>> = OnceLock::new();
    MAP.get_or_init(|| pl::WORDS.iter().copied().collect())
}

pub fn language() -> usize {
    CHOSEN.load(Ordering::Relaxed)
}

pub fn set_language(i: usize) {
    CHOSEN.store(i.min(LANGUAGES.len() - 1), Ordering::Relaxed);
}

/// The language with this code, such as "pl" or "pl-PL"
pub fn from_code(code: &str) -> Option<usize> {
    CODES.iter().position(|c| code.to_ascii_lowercase().starts_with(c))
}

pub fn code() -> &'static str {
    CODES[language()]
}

/// A sentence of the window in the chosen language
pub fn tr(s: &str) -> &str {
    if language() == 0 || s.is_empty() {
        return s;
    }
    if let Some(&t) = polish().get(s) {
        return t;
    }
    if cfg!(debug_assertions) || std::env::var_os("FFX_SAVE_EDITOR_WORDS").is_some() {
        MISSING.lock().unwrap().insert(s.to_owned());
    }
    s
}

pub fn missing() -> Vec<String> {
    MISSING.lock().unwrap().iter().cloned().collect()
}

/// A translated sentence with its places `{}` filled in
pub fn say(sentence: &str, with: &[&dyn std::fmt::Display]) -> String {
    let mut parts = tr(sentence).split("{}");
    let mut out = parts.next().unwrap_or("").to_owned();
    let mut with = with.iter();
    for part in parts {
        if let Some(v) = with.next() {
            out += &v.to_string();
        }
        out += part;
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn translations_keep_the_places_to_fill() {
        for (a, b) in pl::WORDS {
            assert_eq!(a.matches("{}").count(), b.matches("{}").count(), "{a}");
        }
        assert_eq!(polish().len(), pl::WORDS.len(), "a sentence is there twice");
    }

    /// Finds the sentences in the code of the window, so that none is forgotten.
    #[test]
    fn everything_is_translated() {
        let mut lost = Vec::new();
        for code in [include_str!("gui.rs"), include_str!("grid_view.rs"), include_str!("library.rs")] {
            let code = code.split("#[cfg(test)]").next().unwrap();
            for line in code.lines().filter(|l| !l.trim_start().starts_with("//")) {
                for s in line.split('"').skip(1).step_by(2) {
                    let sentence = s.contains(' ') && s.chars().next().is_some_and(char::is_uppercase);
                    if sentence && !polish().contains_key(s) && !SAME.contains(&s) {
                        lost.push(s);
                    }
                }
            }
        }
        assert!(lost.is_empty(), "{lost:#?}");
    }

    const SAME: [&str; 9] = [
        "Library/Application Support",
        "Sphere Grid",
        "FFX Save Editor",
        "FFX HD Remaster",
        "FFX HD Remaster, {name}",
        "PCSX2, {name}",
        "Library/Application Support/PCSX2/memcards",
        "Documents/SQUARE ENIX/FINAL FANTASY X&X-2 HD Remaster/FINAL FANTASY X",
        "Failed to write {}",
    ];
}
