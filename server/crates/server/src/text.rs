//! Rules for text that users enter and others see.

use unicode_normalization::UnicodeNormalization;

const MAX_NAME_CHARS: usize = 32;
const MAX_REASON_CHARS: usize = 200;
const MAX_MESSAGE_CHARS: usize = 2000;
const MAX_FILE_NAME_CHARS: usize = 255;

/// Names end up in terminals and user lists, so anything that could alter how
/// surrounding text is displayed is refused.
pub fn valid_name(name: &str) -> bool {
    !name.is_empty()
        && name.trim() == name
        && name.chars().count() <= MAX_NAME_CHARS
        && !name.chars().any(|c| invisible(c) || blank(c))
}

/// Names are the same if they only differ in case or in how their characters are drawn.
pub fn name_key(name: &str) -> String {
    name.trim()
        .chars()
        .filter(|c| !matches!(c, '\u{FE00}'..='\u{FE0F}'))
        .flat_map(char::to_lowercase)
        // The same letter can be one character, or a plain one and its accent.
        .nfc()
        .collect()
}

pub fn clean_reason(reason: &str) -> String {
    reason
        .chars()
        .filter(|c| !invisible(*c))
        .take(MAX_REASON_CHARS)
        .collect::<String>()
        .trim()
        .into()
}

/// Text messages may have several lines, and emoji that consist of joined characters.
/// `None` if nothing is left or if it is too long.
pub fn clean_message(text: &str) -> Option<String> {
    let text: String = text
        .chars()
        .filter(|c| matches!(c, '\n' | '\t' | '\u{200C}'..='\u{200F}') || !invisible(*c))
        .collect();
    let text = text.trim();
    (!text.is_empty() && text.chars().count() <= MAX_MESSAGE_CHARS).then(|| text.to_owned())
}

/// A file name without folders. `None` if nothing is left or if it is too long. Receivers
/// still have to make it safe for their own system.
pub fn clean_file_name(name: &str) -> Option<String> {
    let name: String = name
        .chars()
        .filter(|c| !invisible(*c))
        .map(|c| if matches!(c, '/' | '\\') { '_' } else { c })
        .collect();
    let name = name.trim().trim_start_matches('.').trim();
    (!name.is_empty() && name.chars().count() <= MAX_FILE_NAME_CHARS).then(|| name.to_owned())
}

fn invisible(c: char) -> bool {
    c.is_control()
        || matches!(c, '\u{200B}'..='\u{200F}' | '\u{2028}'..='\u{202E}'
            | '\u{2060}'..='\u{206F}' | '\u{FEFF}')
}

/// Characters that show nothing, with which a name could look like another or like none. Texts
/// may have them: some emoji and languages need them.
fn blank(c: char) -> bool {
    matches!(c, '\u{AD}' | '\u{34F}' | '\u{61C}' | '\u{115F}' | '\u{1160}' | '\u{17B4}' | '\u{17B5}'
        | '\u{180B}'..='\u{180F}' | '\u{2800}' | '\u{3164}' | '\u{FFA0}' | '\u{FFF0}'..='\u{FFFB}'
        | '\u{1BCA0}'..='\u{1BCA3}' | '\u{1D173}'..='\u{1D17A}' | '\u{E0000}'..='\u{E0FFF}')
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names() {
        for good in ["Mick", "Jörg 2", "日本", "\u{2764}\u{FE0F}"] {
            assert!(valid_name(good), "{good}");
        }
        for bad in ["", " a", "a\nb", "\u{1b}[31mred", "evil\u{202E}txt", &"x".repeat(33)] {
            assert!(!valid_name(bad), "{bad:?}");
        }
        for bad in ["Ad\u{AD}min", "\u{3164}", "Admin\u{E0041}", "\u{2800}"] {
            assert!(!valid_name(bad), "{bad:?}");
        }
    }

    #[test]
    fn names_that_look_the_same_are_the_same() {
        assert_eq!(name_key(" Admin\u{FE0F} "), "admin");
        assert_ne!(name_key("Admin"), name_key("Adnin"));
        assert_eq!(name_key("J\u{FC}rgen"), name_key("JU\u{308}RGEN"));
    }

    #[test]
    fn file_names() {
        assert_eq!(clean_file_name("../etc/passwd").unwrap(), "_etc_passwd");
        assert_eq!(clean_file_name("bericht\u{202E}fdp.exe").unwrap(), "berichtfdp.exe");
        assert_eq!(clean_file_name("C:\\x\\y.txt").unwrap(), "C:_x_y.txt");
        for bad in ["", " ", "..", &"x".repeat(256)] {
            assert!(clean_file_name(bad).is_none(), "{bad:?}");
        }
    }

    #[test]
    fn messages() {
        assert_eq!(clean_message(" a\r\nb\u{1b}[31m\u{202E} ").unwrap(), "a\nb[31m");
        let family = "\u{1F469}\u{200D}\u{1F467}";
        assert_eq!(clean_message(family).unwrap(), family);
        assert_eq!(clean_message(&"ü".repeat(2000)).unwrap().chars().count(), 2000);
        for bad in ["", " \n ", "\u{202E}", &"x".repeat(2001)] {
            assert_eq!(clean_message(bad), None, "{bad:?}");
        }
    }

    #[test]
    fn reasons() {
        assert_eq!(clean_reason(" too\u{1b} loud\n"), "too loud");
        assert_eq!(clean_reason(&"x".repeat(999)).len(), MAX_REASON_CHARS);
    }
}
