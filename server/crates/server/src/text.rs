//! Rules for text that users enter and others see.

const MAX_NAME_CHARS: usize = 32;
const MAX_REASON_CHARS: usize = 200;

/// Names end up in terminals and user lists, so anything that could alter how
/// surrounding text is displayed is refused.
pub fn valid_name(name: &str) -> bool {
    !name.is_empty()
        && name.trim() == name
        && name.chars().count() <= MAX_NAME_CHARS
        && !name.chars().any(invisible)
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

fn invisible(c: char) -> bool {
    c.is_control()
        || matches!(c, '\u{200B}'..='\u{200F}' | '\u{2028}'..='\u{202E}'
            | '\u{2060}'..='\u{206F}' | '\u{FEFF}')
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names() {
        for good in ["Mick", "Jörg 2", "日本"] {
            assert!(valid_name(good), "{good}");
        }
        for bad in ["", " a", "a\nb", "\u{1b}[31mred", "evil\u{202E}txt", &"x".repeat(33)] {
            assert!(!valid_name(bad), "{bad:?}");
        }
    }

    #[test]
    fn reasons() {
        assert_eq!(clean_reason(" too\u{1b} loud\n"), "too loud");
        assert_eq!(clean_reason(&"x".repeat(999)).len(), MAX_REASON_CHARS);
    }
}
