//! Accounts, groups, permissions, channels, bans and the audit log in PostgreSQL.
//!
//! Every change goes through [`Store::change`], which checks whether it is allowed and
//! writes the audit log in the same transaction. Nothing else writes to these tables.

use std::collections::BTreeMap;
use std::net::IpAddr;

use anyhow::Context;
use openspeak_protocol::{AccountId, ChannelId, ErrorCode, Permission};
use serde::Serialize;
use serde_json::Value;
use sqlx::postgres::{PgListener, PgPoolOptions};
use sqlx::{PgConnection, PgPool};

use crate::access::{Access, Account, Ban, GroupId, Rule, StoredChannel, Subject, ip_key};
use crate::refusal::{DENIED, NOT_FOUND, Refusal, refuse};
use crate::text::valid_name;

/// Sent after every change, so that a running server notices changes by another process.
const CHANGED: &str = "openspeak_changed";
/// Any constant; makes changes wait for each other.
const CHANGE_LOCK: i64 = 0x6f70_656e_7370_6b31;
/// How many channels can be inside each other.
const MAX_DEPTH: usize = 5;

#[derive(Clone)]
pub struct Store {
    pool: PgPool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Actor {
    /// Somebody with access to the server machine. May do everything.
    Console,
    Account(AccountId),
    Guest,
}

/// A change to the database. Serialized into the audit log, without password hashes.
#[derive(Debug, Serialize)]
#[serde(tag = "action", content = "details", rename_all = "snake_case")]
pub enum Change {
    CreateAccount {
        name: String,
        #[serde(skip)]
        password_hash: String,
        groups: Vec<GroupId>,
    },
    SetPassword {
        account_id: AccountId,
        #[serde(skip)]
        password_hash: String,
    },
    CreateBot {
        name: String,
        /// Of the key, which is shown only once.
        #[serde(skip)]
        key_hash: Vec<u8>,
        groups: Vec<GroupId>,
    },
    /// The old key stops working.
    RenewBotKey {
        account_id: AccountId,
        #[serde(skip)]
        key_hash: Vec<u8>,
    },
    SetDisabled {
        account_id: AccountId,
        disabled: bool,
    },
    DeleteAccount {
        account_id: AccountId,
    },
    SetMembership {
        account_id: AccountId,
        group_id: GroupId,
        member: bool,
    },
    CreateGroup {
        name: String,
    },
    RenameGroup {
        group_id: GroupId,
        name: String,
    },
    DeleteGroup {
        group_id: GroupId,
    },
    CreateChannel {
        name: String,
        parent_id: Option<ChannelId>,
    },
    RenameChannel {
        channel_id: ChannelId,
        name: String,
    },
    SetInherit {
        channel_id: ChannelId,
        inherit: bool,
    },
    /// Makes it the channel for users who are away, instead of the previous one.
    SetAfk {
        channel_id: ChannelId,
        afk: bool,
    },
    /// Makes it a subchannel of another one, or puts it on the top level.
    SetParent {
        channel_id: ChannelId,
        parent_id: Option<ChannelId>,
    },
    /// Includes everything inside.
    DeleteChannel {
        channel_id: ChannelId,
    },
    /// `allow: None` removes the rule.
    SetRule {
        subject: Subject,
        channel_id: Option<ChannelId>,
        permission: Permission,
        allow: Option<bool>,
    },
    Ban {
        name: String,
        account_id: Option<AccountId>,
        ip: Option<String>,
        reason: String,
        minutes: Option<u32>,
    },
    Unban {
        ban_id: u32,
    },
    /// Changes nothing in the database, but belongs into the audit log.
    Kick {
        name: String,
        account_id: Option<AccountId>,
        reason: String,
    },
}

#[derive(Debug, Serialize, sqlx::FromRow)]
pub struct AuditEntry {
    pub id: i64,
    /// Seconds since 1970.
    pub at: i64,
    pub actor_id: Option<i32>,
    pub actor: String,
    pub action: String,
    pub target: String,
    pub details: Value,
}

impl Store {
    /// Connects and brings the tables up to date. `first_channels` are created if there
    /// are no channels at all.
    pub async fn open(
        url: &str,
        first_channels: &[String],
        afk_channel: Option<&str>,
    ) -> anyhow::Result<Self> {
        let pool = PgPoolOptions::new()
            .max_connections(5)
            .acquire_timeout(std::time::Duration::from_secs(5))
            .connect(url)
            .await
            .context("cannot connect to the database")?;
        sqlx::migrate!().run(&pool).await.context("cannot update the database tables")?;

        let mut tx = pool.begin().await?;
        lock(&mut tx).await?;
        if load(&mut tx).await?.channels.is_empty() {
            let mut afk = afk_channel;
            for name in first_channels {
                // Only one of them, even if the name comes twice.
                let is_afk = afk == Some(name.as_str());
                if is_afk {
                    afk = None;
                }
                sqlx::query("INSERT INTO channel (name, afk) VALUES ($1, $2)")
                    .bind(name)
                    .bind(is_afk)
                    .execute(&mut *tx)
                    .await?;
            }
        }
        tx.commit().await?;
        Ok(Self { pool })
    }

    pub async fn load(&self) -> Result<Access, sqlx::Error> {
        let mut tx = self.pool.begin().await?;
        // All queries see the same state.
        sqlx::query("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY")
            .execute(&mut *tx)
            .await?;
        load(&mut tx).await
    }

    /// Hears about changes, including those by other processes.
    pub async fn listen(&self) -> Result<PgListener, sqlx::Error> {
        let mut listener = PgListener::connect_with(&self.pool).await?;
        listener.listen(CHANGED).await?;
        Ok(listener)
    }

    pub async fn password_hash(&self, account: AccountId) -> Result<Option<String>, sqlx::Error> {
        sqlx::query_scalar("SELECT password_hash FROM account WHERE id = $1")
            .bind(account.cast_signed())
            .fetch_optional(&self.pool)
            .await
    }

    /// Newest first, starting before the entry `before`.
    pub async fn audit_log(
        &self,
        before: Option<i64>,
        limit: u32,
    ) -> Result<Vec<AuditEntry>, sqlx::Error> {
        sqlx::query_as(
            "SELECT id, extract(epoch FROM at)::BIGINT AS at, actor_id, actor, action, target, details
             FROM audit_log WHERE $1::BIGINT IS NULL OR id < $1 ORDER BY id DESC LIMIT $2",
        )
        .bind(before)
        .bind(i64::from(limit))
        .fetch_all(&self.pool)
        .await
    }

    /// Returns the id of what was created, if anything, and the new state.
    pub async fn change(
        &self,
        actor: Actor,
        change: &Change,
    ) -> Result<(Option<u32>, Access), Refusal> {
        let mut tx = self.pool.begin().await?;
        // From here on nobody else can change anything, so what is checked stays true.
        lock(&mut tx).await?;
        let before = load(&mut tx).await?;
        check(change, &before)?;
        if !allowed(actor, change, &before) {
            return Err(DENIED);
        }
        let id = apply(&mut tx, change).await?;
        let after = load(&mut tx).await?;
        if before.has_administrator() && !after.has_administrator() {
            return Err(refuse(
                ErrorCode::InvalidRequest,
                "afterwards nobody could manage permissions any more",
            ));
        }
        record(&mut tx, actor, change, &before).await?;
        sqlx::query("SELECT pg_notify($1, '')").bind(CHANGED).execute(&mut *tx).await?;
        tx.commit().await?;
        Ok((id, after))
    }
}

async fn lock(db: &mut PgConnection) -> Result<(), sqlx::Error> {
    sqlx::query("SELECT pg_advisory_xact_lock($1)").bind(CHANGE_LOCK).execute(db).await?;
    Ok(())
}

async fn load(db: &mut PgConnection) -> Result<Access, sqlx::Error> {
    let channels: Vec<(i32, String, bool, Option<i32>, bool)> =
        sqlx::query_as("SELECT id, name, inherit, parent_id, afk FROM channel")
            .fetch_all(&mut *db)
            .await?;
    let groups: Vec<(i32, String)> =
        sqlx::query_as("SELECT id, name FROM user_group").fetch_all(&mut *db).await?;
    type AccountRow = (i32, String, bool, i32, Vec<i32>, bool, Option<Vec<u8>>);
    let accounts: Vec<AccountRow> = sqlx::query_as(
        "SELECT id, name, disabled, password_version,
            ARRAY(SELECT group_id FROM membership WHERE account_id = account.id), bot, key_hash
         FROM account",
    )
    .fetch_all(&mut *db)
    .await?;
    type RuleRow = (Option<i32>, Option<i32>, Option<i32>, String, bool);
    let rules: Vec<RuleRow> = sqlx::query_as(
        "SELECT group_id, account_id, channel_id, permission, allow FROM permission_rule
         ORDER BY group_id NULLS FIRST, account_id NULLS FIRST, channel_id NULLS FIRST, permission",
    )
    .fetch_all(&mut *db)
    .await?;
    type BanRow = (i32, String, Option<i32>, Option<String>, String, Option<i64>);
    let bans: Vec<BanRow> = sqlx::query_as(
        "SELECT id, name, account_id, ip, reason, extract(epoch FROM expires_at)::BIGINT
         FROM ban WHERE expires_at IS NULL OR expires_at > now() ORDER BY id",
    )
    .fetch_all(&mut *db)
    .await?;

    Ok(Access {
        channels: channels
            .into_iter()
            .map(|(id, name, inherit, parent, afk)| {
                let parent = parent.map(i32::cast_unsigned);
                (id.cast_unsigned(), StoredChannel { name, inherit, parent, afk })
            })
            .collect(),
        groups: groups.into_iter().map(|(id, name)| (id.cast_unsigned(), name)).collect(),
        accounts: accounts
            .into_iter()
            .map(|(id, name, disabled, password_version, groups, bot, key_hash)| {
                let groups = groups.into_iter().map(i32::cast_unsigned).collect();
                let account = Account { name, disabled, password_version, groups, bot, key_hash };
                (id.cast_unsigned(), account)
            })
            .collect::<BTreeMap<_, _>>(),
        rules: rules
            .into_iter()
            .map(|(group, account, channel, permission, allow)| {
                Ok(Rule {
                    subject: match (group, account) {
                        (Some(id), _) => Subject::Group(id.cast_unsigned()),
                        (_, Some(id)) => Subject::Account(id.cast_unsigned()),
                        _ => Subject::Everyone,
                    },
                    channel_id: channel.map(i32::cast_unsigned),
                    // Not skipped if unknown: it might be one that denies something.
                    permission: serde_json::from_value(Value::String(permission))
                        .map_err(|e| sqlx::Error::Decode(e.into()))?,
                    allow,
                })
            })
            .collect::<Result<_, sqlx::Error>>()?,
        bans: bans
            .into_iter()
            .map(|(id, name, account, ip, reason, expires_at)| Ban {
                id: id.cast_unsigned(),
                name,
                account_id: account.map(i32::cast_unsigned),
                ip,
                reason,
                expires_at,
            })
            .collect(),
    })
}

/// Whether the change makes sense at all, whoever wants it.
fn check(change: &Change, access: &Access) -> Result<(), Refusal> {
    let invalid = |message| Err(refuse(ErrorCode::InvalidRequest, message));
    match change {
        Change::CreateAccount { name, .. }
        | Change::CreateBot { name, .. }
        | Change::CreateGroup { name }
        | Change::RenameGroup { name, .. }
        | Change::CreateChannel { name, .. }
        | Change::RenameChannel { name, .. }
            if !valid_name(name) =>
        {
            invalid("names have 1 to 32 printable characters")
        }
        Change::SetPassword { account_id, .. }
            if access.accounts.get(account_id).is_some_and(|a| a.bot) =>
        {
            invalid("bots log in with a key, not with a password")
        }
        Change::RenewBotKey { account_id, .. }
            if access.accounts.get(account_id).is_some_and(|a| !a.bot) =>
        {
            invalid("only bots have keys")
        }
        Change::DeleteChannel { channel_id }
            if access.channels.keys().next() == Some(channel_id) =>
        {
            invalid("users arrive in the first channel, so it cannot be deleted")
        }
        Change::CreateChannel { parent_id: Some(parent), .. } => nest(access, *parent, 1),
        Change::SetAfk { channel_id, afk: true }
            if access.channels.keys().next() == Some(channel_id) =>
        {
            invalid("users arrive in the first channel, so it cannot be the AFK channel")
        }
        Change::SetAfk { channel_id, .. } if !access.channels.contains_key(channel_id) => {
            Err(NOT_FOUND)
        }
        Change::SetParent { channel_id, .. }
            if access.channels.keys().next() == Some(channel_id) =>
        {
            invalid("users arrive in the first channel, so it stays on the top level")
        }
        Change::SetParent { channel_id, parent_id: Some(parent) } => {
            if access.path(*parent).contains(channel_id) {
                return invalid("a channel cannot be inside itself");
            }
            let depth = |id: &ChannelId| access.path(*id).len();
            let inside = access.subtree(*channel_id);
            let levels = inside.iter().map(depth).max().unwrap_or(0) + 1 - depth(channel_id);
            nest(access, *parent, levels)
        }
        Change::SetRule { channel_id: Some(_), permission, .. } if !permission.per_channel() => {
            invalid("this permission applies to the whole server, not to a channel")
        }
        _ => Ok(()),
    }
}

/// Whether `levels` more levels of channels fit into `parent`.
fn nest(access: &Access, parent: ChannelId, levels: usize) -> Result<(), Refusal> {
    if !access.channels.contains_key(&parent) {
        return Err(NOT_FOUND);
    }
    if access.path(parent).len() + levels > MAX_DEPTH {
        let message = "channels can be at most 5 levels deep";
        return Err(refuse(ErrorCode::InvalidRequest, message));
    }
    Ok(())
}

fn allowed(actor: Actor, change: &Change, access: &Access) -> bool {
    use Permission::{Ban, Kick, ManageAccounts, ManageChannels, ManagePermissions};
    let account = match actor {
        Actor::Console => return true,
        Actor::Account(id) => Some(id),
        Actor::Guest => None,
    };
    let can = |permission| access.can(account, permission, None);
    let outranks = |target| match account {
        Some(actor) => access.outranks(actor, target),
        None => target.is_none(),
    };
    match change {
        Change::CreateAccount { groups, .. } | Change::CreateBot { groups, .. } => {
            can(ManageAccounts) && (groups.is_empty() || can(ManagePermissions))
        }
        Change::SetPassword { account_id, .. } => account.is_some_and(|actor| {
            actor == *account_id
                || can(ManageAccounts) && access.may_impersonate(actor, *account_id)
        }),
        Change::SetDisabled { account_id, .. }
        | Change::DeleteAccount { account_id }
        | Change::RenewBotKey { account_id, .. } => {
            can(ManageAccounts) && outranks(Some(*account_id))
        }
        Change::CreateChannel { parent_id, .. } => access.can(account, ManageChannels, *parent_id),
        Change::RenameChannel { channel_id, .. } => {
            access.can(account, ManageChannels, Some(*channel_id))
        }
        // The previous one changes as well.
        Change::SetAfk { channel_id, afk } => {
            let previous = access.afk_channel().filter(|_| *afk);
            [Some(*channel_id), previous]
                .into_iter()
                .flatten()
                .all(|id| access.can(account, ManageChannels, Some(id)))
        }
        Change::DeleteChannel { channel_id } => {
            // Something private inside may be none of their business.
            let inside = access.subtree(*channel_id);
            let may = |id| access.can(account, ManageChannels, Some(id));
            may(*channel_id) && inside.into_iter().all(may)
        }
        Change::SetMembership { .. }
        | Change::CreateGroup { .. }
        | Change::RenameGroup { .. }
        | Change::DeleteGroup { .. }
        | Change::SetInherit { .. }
        // Changes who can get in, as other permissions apply afterwards.
        | Change::SetParent { .. }
        | Change::SetRule { .. } => can(ManagePermissions),
        Change::Ban { account_id, .. } => can(Ban) && outranks(*account_id),
        Change::Unban { .. } => can(Ban),
        Change::Kick { account_id, .. } => can(Kick) && outranks(*account_id),
    }
}

async fn apply(db: &mut PgConnection, change: &Change) -> Result<Option<u32>, Refusal> {
    let created = |id: i32| Ok(Some(id.cast_unsigned()));
    let query = match change {
        Change::CreateAccount { name, password_hash, groups } => {
            let id: i32 = sqlx::query_scalar(
                "INSERT INTO account (name, name_key, password_hash) VALUES ($1, $2, $3)
                 RETURNING id",
            )
            .bind(name)
            .bind(name.to_lowercase())
            .bind(password_hash)
            .fetch_one(&mut *db)
            .await?;
            for group in groups {
                sqlx::query("INSERT INTO membership (account_id, group_id) VALUES ($1, $2)")
                    .bind(id)
                    .bind(group.cast_signed())
                    .execute(&mut *db)
                    .await?;
            }
            return created(id);
        }
        Change::CreateBot { name, key_hash, groups } => {
            // "!" is no valid hash, so no password matches.
            let id: i32 = sqlx::query_scalar(
                "INSERT INTO account (name, name_key, password_hash, bot, key_hash)
                 VALUES ($1, $2, '!', true, $3) RETURNING id",
            )
            .bind(name)
            .bind(name.to_lowercase())
            .bind(key_hash)
            .fetch_one(&mut *db)
            .await?;
            for group in groups {
                sqlx::query("INSERT INTO membership (account_id, group_id) VALUES ($1, $2)")
                    .bind(id)
                    .bind(group.cast_signed())
                    .execute(&mut *db)
                    .await?;
            }
            return created(id);
        }
        Change::CreateGroup { name } => {
            let id = sqlx::query_scalar(
                "INSERT INTO user_group (name, name_key) VALUES ($1, $2) RETURNING id",
            )
            .bind(name)
            .bind(name.to_lowercase())
            .fetch_one(db)
            .await?;
            return created(id);
        }
        Change::CreateChannel { name, parent_id } => {
            let id = sqlx::query_scalar(
                "INSERT INTO channel (name, parent_id) VALUES ($1, $2) RETURNING id",
            )
            .bind(name)
            .bind(parent_id.map(u32::cast_signed))
            .fetch_one(db)
            .await?;
            return created(id);
        }
        Change::Ban { name, account_id, ip, reason, minutes } => {
            let id = sqlx::query_scalar(
                "INSERT INTO ban (name, account_id, ip, reason, expires_at)
                 VALUES ($1, $2, $3, $4, now() + $5 * INTERVAL '1 minute') RETURNING id",
            )
            .bind(name)
            .bind(account_id.map(u32::cast_signed))
            .bind(ip)
            .bind(reason)
            .bind(minutes.map(f64::from))
            .fetch_one(db)
            .await?;
            return created(id);
        }
        Change::Kick { .. } => return Ok(None),

        Change::SetPassword { account_id, password_hash } => {
            sqlx::query("UPDATE account SET password_hash = $2, password_version = password_version + 1 WHERE id = $1")
                .bind(account_id.cast_signed())
                .bind(password_hash)
        }
        Change::RenewBotKey { account_id, key_hash } => {
            sqlx::query("UPDATE account SET key_hash = $2 WHERE id = $1 AND bot")
                .bind(account_id.cast_signed())
                .bind(key_hash)
        }
        Change::SetDisabled { account_id, disabled } => {
            sqlx::query("UPDATE account SET disabled = $2 WHERE id = $1")
                .bind(account_id.cast_signed())
                .bind(disabled)
        }
        Change::DeleteAccount { account_id } => {
            sqlx::query("DELETE FROM account WHERE id = $1").bind(account_id.cast_signed())
        }
        // Updating counts as a changed row even if the account is in the group already.
        Change::SetMembership { account_id, group_id, member: true } => sqlx::query(
            "INSERT INTO membership (account_id, group_id) VALUES ($1, $2)
             ON CONFLICT (account_id, group_id) DO UPDATE SET group_id = excluded.group_id",
        )
        .bind(account_id.cast_signed())
        .bind(group_id.cast_signed()),
        Change::SetMembership { account_id, group_id, member: false } => {
            sqlx::query("DELETE FROM membership WHERE account_id = $1 AND group_id = $2")
                .bind(account_id.cast_signed())
                .bind(group_id.cast_signed())
        }
        Change::RenameGroup { group_id, name } => {
            sqlx::query("UPDATE user_group SET name = $2, name_key = $3 WHERE id = $1")
                .bind(group_id.cast_signed())
                .bind(name)
                .bind(name.to_lowercase())
        }
        Change::DeleteGroup { group_id } => {
            sqlx::query("DELETE FROM user_group WHERE id = $1").bind(group_id.cast_signed())
        }
        Change::RenameChannel { channel_id, name } => {
            sqlx::query("UPDATE channel SET name = $2 WHERE id = $1")
                .bind(channel_id.cast_signed())
                .bind(name)
        }
        Change::SetInherit { channel_id, inherit } => {
            sqlx::query("UPDATE channel SET inherit = $2 WHERE id = $1")
                .bind(channel_id.cast_signed())
                .bind(inherit)
        }
        Change::SetAfk { channel_id, afk } => {
            // Apart, as the unique index is checked row by row.
            if *afk {
                sqlx::query("UPDATE channel SET afk = false WHERE afk AND id <> $1")
                    .bind(channel_id.cast_signed())
                    .execute(&mut *db)
                    .await?;
            }
            sqlx::query("UPDATE channel SET afk = $2 WHERE id = $1")
                .bind(channel_id.cast_signed())
                .bind(*afk)
        }
        Change::SetParent { channel_id, parent_id } => {
            sqlx::query("UPDATE channel SET parent_id = $2 WHERE id = $1")
                .bind(channel_id.cast_signed())
                .bind(parent_id.map(u32::cast_signed))
        }
        Change::DeleteChannel { channel_id } => {
            sqlx::query("DELETE FROM channel WHERE id = $1").bind(channel_id.cast_signed())
        }
        Change::Unban { ban_id } => {
            sqlx::query("DELETE FROM ban WHERE id = $1").bind(ban_id.cast_signed())
        }
        Change::SetRule { subject, channel_id, permission, allow } => {
            let (group, account) = match subject {
                Subject::Everyone => (None, None),
                Subject::Group(id) => (Some(id.cast_signed()), None),
                Subject::Account(id) => (None, Some(id.cast_signed())),
            };
            let query = match allow {
                Some(_) => sqlx::query(
                    "INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
                     VALUES ($1, $2, $3, $4, $5)
                     ON CONFLICT (group_id, account_id, channel_id, permission)
                     DO UPDATE SET allow = excluded.allow",
                ),
                None => sqlx::query(
                    "DELETE FROM permission_rule
                     WHERE group_id IS NOT DISTINCT FROM $1 AND account_id IS NOT DISTINCT FROM $2
                         AND channel_id IS NOT DISTINCT FROM $3 AND permission = $4
                         AND $5::BOOLEAN IS NULL",
                ),
            };
            query
                .bind(group)
                .bind(account)
                .bind(channel_id.map(u32::cast_signed))
                .bind(word(permission))
                .bind(allow)
        }
    };
    if query.execute(db).await?.rows_affected() == 0 {
        return Err(NOT_FOUND);
    }
    Ok(None)
}

async fn record(
    db: &mut PgConnection,
    actor: Actor,
    change: &Change,
    access: &Access,
) -> Result<(), sqlx::Error> {
    let (actor_id, actor) = match actor {
        Actor::Console => (None, "server console".to_owned()),
        Actor::Guest => (None, "guest".to_owned()),
        Actor::Account(id) => (Some(id.cast_signed()), account_name(access, id)),
    };
    let entry = serde_json::to_value(change).unwrap_or_default();
    sqlx::query(
        "INSERT INTO audit_log (actor_id, actor, action, target, details)
         VALUES ($1, $2, $3, $4, $5)",
    )
    .bind(actor_id)
    .bind(actor)
    .bind(entry["action"].as_str())
    .bind(target(change, access))
    .bind(&entry["details"])
    .execute(db)
    .await?;
    Ok(())
}

/// Names of what is changed, as they were before the change.
fn target(change: &Change, access: &Access) -> String {
    let group = |id: &GroupId| access.groups.get(id).cloned().unwrap_or_default();
    let channel =
        |id: &ChannelId| access.channels.get(id).map(|c| c.name.clone()).unwrap_or_default();
    match change {
        Change::CreateAccount { name, .. }
        | Change::CreateBot { name, .. }
        | Change::CreateGroup { name }
        | Change::CreateChannel { name, .. }
        | Change::Ban { name, .. }
        | Change::Kick { name, .. } => name.clone(),
        Change::SetPassword { account_id, .. }
        | Change::RenewBotKey { account_id, .. }
        | Change::SetDisabled { account_id, .. }
        | Change::DeleteAccount { account_id } => account_name(access, *account_id),
        Change::SetMembership { account_id, group_id, .. } => {
            format!("{}, {}", account_name(access, *account_id), group(group_id))
        }
        Change::RenameGroup { group_id, .. } | Change::DeleteGroup { group_id } => group(group_id),
        Change::RenameChannel { channel_id, .. }
        | Change::SetInherit { channel_id, .. }
        | Change::SetAfk { channel_id, .. }
        | Change::SetParent { channel_id, .. } => channel(channel_id),
        Change::DeleteChannel { channel_id } => {
            let names: Vec<_> = access.subtree(*channel_id).iter().map(channel).collect();
            names.join(", ")
        }
        Change::SetRule { subject, channel_id, .. } => {
            let subject = match subject {
                Subject::Everyone => "everyone".to_owned(),
                Subject::Group(id) => group(id),
                Subject::Account(id) => account_name(access, *id),
            };
            match channel_id {
                Some(id) => format!("{subject}, {}", channel(id)),
                None => subject,
            }
        }
        Change::Unban { ban_id } => {
            access.bans.iter().find(|b| b.id == *ban_id).map(|b| b.name.clone()).unwrap_or_default()
        }
    }
}

fn account_name(access: &Access, id: AccountId) -> String {
    access.accounts.get(&id).map(|a| a.name.clone()).unwrap_or_default()
}

/// The name of a permission in the protocol and the database.
fn word(permission: &Permission) -> String {
    match serde_json::to_value(permission) {
        Ok(Value::String(word)) => word,
        _ => unreachable!("permissions serialize as strings"),
    }
}

impl Change {
    /// Bans an account, and its address for guests, or only the address of a guest.
    pub fn ban(
        name: String,
        account_id: Option<AccountId>,
        ip: Option<IpAddr>,
        reason: String,
        minutes: Option<u32>,
    ) -> Self {
        Self::Ban { name, account_id, ip: ip.map(ip_key), reason, minutes }
    }
}
