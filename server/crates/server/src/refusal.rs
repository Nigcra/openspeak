use std::borrow::Cow;

use openspeak_protocol::ErrorCode;
use tracing::error;

/// Why something was not done, in a form that can be shown to the user.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Refusal {
    pub code: ErrorCode,
    pub message: Cow<'static, str>,
}

pub const fn refuse(code: ErrorCode, message: &'static str) -> Refusal {
    Refusal { code, message: Cow::Borrowed(message) }
}

pub const DENIED: Refusal = refuse(ErrorCode::PermissionDenied, "you are not allowed to do this");
pub const NOT_FOUND: Refusal = refuse(ErrorCode::NotFound, "this does not exist any more");
pub const NO_DATABASE: Refusal =
    refuse(ErrorCode::Unavailable, "this server runs without a database and has no accounts");

impl std::fmt::Display for Refusal {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.message)
    }
}

impl std::error::Error for Refusal {}

impl From<sqlx::Error> for Refusal {
    fn from(e: sqlx::Error) -> Self {
        if let sqlx::Error::Database(e) = &e {
            if e.is_unique_violation() {
                return refuse(ErrorCode::NameTaken, "this name is already in use");
            }
            if e.is_foreign_key_violation() {
                return NOT_FOUND;
            }
        }
        error!("database: {e}");
        refuse(ErrorCode::Unavailable, "the database does not answer")
    }
}
