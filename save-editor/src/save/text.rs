//! Final Fantasy X PS2 / HD Remaster custom 1-byte Latin text codec.
//! Verified against retail PAL/International saves:
//!   '0'..'9' => 0x30..=0x39
//!   ' '      => 0x3A
//!   '!'      => 0x3B, '"' => 0x3C, '#' => 0x3D, '$' => 0x3E, '%' => 0x3F
//!   '&'      => 0x40, '\'' => 0x41, '(' => 0x42, ')' => 0x43, '*' => 0x44
//!   '+'      => 0x45, ',' => 0x46, '-' => 0x47, '.' => 0x48, '/' => 0x49
//!   ':'      => 0x4A, ';' => 0x4B, '<' => 0x4C, '=' => 0x4D, '>' => 0x4E, '?' => 0x4F
//!   'A'..'Z' => 0x50..=0x69
//!   'a'..'z' => 0x70..=0x89
//!   0x00     => NUL terminator

pub fn decode_ffx_string(bytes: &[u8]) -> String {
    let mut out = String::new();
    for &b in bytes {
        if b == 0x00 {
            break;
        }
        let ch = match b {
            0x30..=0x39 => (b'0' + (b - 0x30)) as char,
            0x3A => ' ',
            0x3B => '!',
            0x3C => '"',
            0x3D => '#',
            0x3E => '$',
            0x3F => '%',
            0x40 => '&',
            0x41 => '\'',
            0x42 => '(',
            0x43 => ')',
            0x44 => '*',
            0x45 => '+',
            0x46 => ',',
            0x47 => '-',
            0x48 => '.',
            0x49 => '/',
            0x4A => ':',
            0x4B => ';',
            0x4C => '<',
            0x4D => '=',
            0x4E => '>',
            0x4F => '?',
            0x50..=0x69 => (b'A' + (b - 0x50)) as char,
            0x6A => '[',
            0x6B => '\\',
            0x6C => ']',
            0x6D => '^',
            0x6E => '_',
            0x6F => '`',
            0x70..=0x89 => (b'a' + (b - 0x70)) as char,
            0x8A => '{',
            0x8B => '|',
            0x8C => '}',
            0x8D => '~',
            _ => '?',
        };
        out.push(ch);
    }
    out
}

pub fn encode_ffx_string(s: &str, max_len: usize) -> Vec<u8> {
    let mut out = Vec::with_capacity(max_len);
    for ch in s.chars() {
        if out.len() + 1 >= max_len {
            break;
        }
        let b = match ch {
            '0'..='9' => 0x30 + (ch as u8 - b'0'),
            ' ' => 0x3A,
            '!' => 0x3B,
            '"' => 0x3C,
            '#' => 0x3D,
            '$' => 0x3E,
            '%' => 0x3F,
            '&' => 0x40,
            '\'' => 0x41,
            '(' => 0x42,
            ')' => 0x43,
            '*' => 0x44,
            '+' => 0x45,
            ',' => 0x46,
            '-' => 0x47,
            '.' => 0x48,
            '/' => 0x49,
            ':' => 0x4A,
            ';' => 0x4B,
            '<' => 0x4C,
            '=' => 0x4D,
            '>' => 0x4E,
            '?' => 0x4F,
            'A'..='Z' => 0x50 + (ch as u8 - b'A'),
            '[' => 0x6A,
            '\\' => 0x6B,
            ']' => 0x6C,
            '^' => 0x6D,
            '_' => 0x6E,
            '`' => 0x6F,
            'a'..='z' => 0x70 + (ch as u8 - b'a'),
            '{' => 0x8A,
            '|' => 0x8B,
            '}' => 0x8C,
            '~' => 0x8D,
            _ => 0x3A,
        };
        out.push(b);
    }
    out.push(0x00);
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tidus_roundtrip_matches_retail_bytes() {
        let retail = [0x63u8, 0x78, 0x73, 0x84, 0x82, 0x00];
        assert_eq!(decode_ffx_string(&retail), "Tidus");
        assert_eq!(encode_ffx_string("Tidus", 32), retail);
    }

    #[test]
    fn yuna_auron_wakka_decode() {
        assert_eq!(decode_ffx_string(&[0x68, 0x84, 0x7d, 0x70, 0x00]), "Yuna");
        assert_eq!(
            decode_ffx_string(&[0x50, 0x84, 0x81, 0x7e, 0x7d, 0x00]),
            "Auron"
        );
        assert_eq!(
            decode_ffx_string(&[0x66, 0x70, 0x7a, 0x7a, 0x70, 0x00]),
            "Wakka"
        );
    }
}
