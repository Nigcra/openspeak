#pragma once

namespace openspeak::app {

/// The colors of all windows. Stored as a number: new ones go to the end.
enum class Theme {
    Native,  ///< Whatever the system and Qt choose.
    Black,
    NightBlue,
    TealDark,
    TealLight,
};

/// Takes effect at once, also in open windows. Returns whether the theme is another one now.
bool applyTheme(Theme theme);

}  // namespace openspeak::app
