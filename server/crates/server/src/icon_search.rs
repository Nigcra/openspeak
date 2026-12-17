//! Finds pictures for channels at services that need neither an account nor a key: symbols at
//! Iconify, games in the Steam store, and pictures at Wikimedia Commons.
//!
//! The web interface asks for them through the server, as its page may load nothing from
//! elsewhere. The server only ever fetches from these services, over HTTPS and without following
//! redirects: otherwise, whoever manages a channel could look around in the server's network.

use std::collections::HashMap;
use std::sync::{Mutex, OnceLock, PoisonError};
use std::time::{Duration, Instant};

use futures_util::future::join_all;
use openspeak_protocol::{AccountId, ErrorCode};
use reqwest::{Client, Url};
use serde::Serialize;
use serde_json::Value;
use tracing::warn;

use crate::access::Rate;
use crate::hub::allow;
use crate::refusal::{Refusal, refuse};

/// Says no more than needed about the server.
const USER_AGENT: &str = "Mozilla/5.0 (compatible; icon search)";
const TIMEOUT: Duration = Duration::from_secs(10);
const MAX_ANSWER: usize = 2 * 1024 * 1024;
const MAX_PICTURE: usize = 4 * 1024 * 1024;
const MAX_QUERY: usize = 100;
const MAX_SYMBOLS: usize = 48;
/// How many of Iconify's sets are asked for symbols.
const MAX_SETS: usize = 10;
/// The services are free and must not be flooded, by each account.
const SEARCH_RATE: Rate = Rate { count: 30, seconds: 60 };
const PICTURE_RATE: Rate = Rate { count: 1200, seconds: 60 };
const TOO_MANY: Refusal =
    refuse(ErrorCode::TooManyAttempts, "too many searches in a short time, wait a minute");
const NO_PICTURE: Refusal =
    refuse(ErrorCode::Unavailable, "this picture cannot be loaded, choose another one");

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Found {
    pub title: String,
    /// For [`IconSearch::picture`].
    pub url: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Symbol {
    pub title: String,
    /// The drawing itself.
    pub svg: String,
}

/// `None` for a service that does not answer.
#[derive(Debug, Serialize)]
pub struct Findings {
    pub symbols: Option<Vec<Symbol>>,
    pub games: Option<Vec<Found>>,
    pub pictures: Option<Vec<Found>>,
}

#[derive(Default)]
pub struct IconSearch {
    client: OnceLock<Option<Client>>,
    /// When the searches and pictures of each account are paid off.
    paid: Mutex<HashMap<AccountId, (Instant, Instant)>>,
}

impl IconSearch {
    pub async fn search(&self, account: AccountId, query: &str) -> Result<Findings, Refusal> {
        let query = query.trim();
        if query.is_empty() || query.chars().count() > MAX_QUERY {
            return Err(refuse(ErrorCode::InvalidRequest, "search for 1 to 100 characters"));
        }
        if !self.pay(account, |(searches, _)| allow(searches, SEARCH_RATE)) {
            return Err(TOO_MANY);
        }
        let on_commons = format!("{query} filetype:bitmap|drawing");
        let games = [("term", query), ("l", "english"), ("cc", "US")];
        let pictures = [
            ("action", "query"),
            ("format", "json"),
            ("generator", "search"),
            ("gsrsearch", &on_commons),
            ("gsrnamespace", "6"),
            ("gsrlimit", "24"),
            ("prop", "imageinfo"),
            ("iiprop", "url"),
            ("iiurlwidth", "250"),
        ];
        let (symbols, games, pictures) = tokio::join!(
            self.ask_iconify(query),
            self.ask("https://store.steampowered.com/api/storesearch/", &games),
            self.ask_commons(&pictures),
        );
        Ok(Findings {
            symbols,
            games: games.map(|a| steam(&a)),
            pictures: pictures.map(|a| wikimedia(&a)),
        })
    }

    /// A picture that was found, with its type.
    pub async fn picture(
        &self,
        account: AccountId,
        url: &str,
    ) -> Result<(&'static str, Vec<u8>), Refusal> {
        let url = Url::parse(url).ok().filter(known).ok_or(refuse(
            ErrorCode::InvalidRequest,
            "only pictures from the search can be loaded",
        ))?;
        if !self.pay(account, |(_, pictures)| allow(pictures, PICTURE_RATE)) {
            return Err(TOO_MANY);
        }
        let (kind, bytes) = self.fetch(url, MAX_PICTURE).await.ok_or(NO_PICTURE)?;
        Ok((picture_type(&kind).ok_or(NO_PICTURE)?, bytes))
    }

    fn pay(&self, account: AccountId, pay: impl Fn(&mut (Instant, Instant)) -> bool) -> bool {
        let mut paid = self.paid.lock().unwrap_or_else(PoisonError::into_inner);
        let now = Instant::now();
        paid.retain(|_, (searches, pictures)| *searches > now || *pictures > now);
        pay(paid.entry(account).or_insert((now, now)))
    }

    /// Asks for all symbols of a set at once: Iconify refuses whoever loads them one by one.
    async fn ask_iconify(&self, query: &str) -> Option<Vec<Symbol>> {
        let parameters = [("query", query), ("limit", "96")];
        let names =
            iconify_names(&self.ask("https://api.iconify.design/search", &parameters).await?);
        let sets: Vec<_> = names.iter().map(|(set, _)| set).fold(vec![], |mut sets, set| {
            if !sets.contains(&set) && sets.len() < MAX_SETS {
                sets.push(set);
            }
            sets
        });
        let load = |set: String| {
            let wanted: Vec<_> =
                names.iter().filter(|(s, _)| *s == set).map(|(_, name)| name.as_str()).collect();
            let wanted = wanted.join(",");
            async move {
                let url = format!("https://api.iconify.design/{set}.json");
                let answer = self.ask(&url, &[("icons", &wanted)]).await?;
                Some((set, answer))
            }
        };
        let answers = join_all(sets.into_iter().cloned().map(load)).await;
        let sets: HashMap<_, _> = answers.into_iter().flatten().collect();
        if sets.is_empty() && !names.is_empty() {
            return None;
        }
        let symbol = |(set, name): &(String, String)| iconify_symbol(sets.get(set)?, name);
        Some(names.iter().filter_map(symbol).take(MAX_SYMBOLS).collect())
    }

    /// Its search is too busy now and then, which is over a moment later. It says so in an
    /// answer that is a success otherwise.
    async fn ask_commons(&self, parameters: &[(&str, &str)]) -> Option<Value> {
        for pause in [Duration::ZERO, Duration::from_secs(1), Duration::from_secs(2)] {
            tokio::time::sleep(pause).await;
            let answer = self.ask("https://commons.wikimedia.org/w/api.php", parameters).await?;
            match answer["error"]["code"].as_str() {
                None => return Some(answer),
                Some(code) => warn!("icon search: Wikimedia Commons refuses: {code}"),
            }
        }
        None
    }

    async fn ask(&self, url: &str, parameters: &[(&str, &str)]) -> Option<Value> {
        let url = Url::parse_with_params(url, parameters).ok()?;
        let host = url.host_str().unwrap_or_default().to_owned();
        let (_, bytes) = self.fetch(url, MAX_ANSWER).await?;
        serde_json::from_slice(&bytes)
            .inspect_err(|e| warn!("icon search: {host} answers something else: {e}"))
            .ok()
    }

    /// The type and the content, if it is there and not larger than `limit`.
    async fn fetch(&self, url: Url, limit: usize) -> Option<(String, Vec<u8>)> {
        let host = url.host_str().unwrap_or_default().to_owned();
        // The address holds what was searched for, which is nobody's business in the log.
        let failed = |e: reqwest::Error| warn!("icon search: {host}: {:?}", e.without_url());
        let mut answer = self.client()?.get(url).send().await.map_err(failed).ok()?;
        if !answer.status().is_success() {
            warn!("icon search: {host} answers {}", answer.status());
            return None;
        }
        let kind = answer.headers().get("content-type")?.to_str().ok()?.to_owned();
        let mut bytes = Vec::new();
        while let Some(chunk) = answer.chunk().await.map_err(failed).ok()? {
            if bytes.len() + chunk.len() > limit {
                warn!("icon search: {host} sends more than {limit} bytes");
                return None;
            }
            bytes.extend_from_slice(&chunk);
        }
        Some((kind, bytes))
    }

    /// Made at the first search: most servers never need it.
    fn client(&self) -> Option<&Client> {
        let make = || {
            Client::builder()
                .user_agent(USER_AGENT)
                .timeout(TIMEOUT)
                .https_only(true)
                .redirect(reqwest::redirect::Policy::none())
                .build()
                .inspect_err(|e| warn!("icon search: {e}"))
                .ok()
        };
        self.client.get_or_init(make).as_ref()
    }
}

/// Whether one of the services keeps its pictures there.
fn known(url: &Url) -> bool {
    let host = url.host_str().unwrap_or_default();
    url.scheme() == "https"
        && url.port().is_none()
        && (host.ends_with(".steamstatic.com") || host.ends_with(".wikimedia.org"))
}

fn picture_type(content_type: &str) -> Option<&'static str> {
    let kind = content_type.split(';').next()?.trim();
    ["image/png", "image/jpeg", "image/webp", "image/gif", "image/svg+xml"]
        .into_iter()
        .find(|known| known.eq_ignore_ascii_case(kind))
}

/// Leaves out what could not be loaded afterwards.
fn found(title: &str, url: &str) -> Option<Found> {
    Url::parse(url).ok().filter(known)?;
    Some(Found { title: title.to_owned(), url: url.to_owned() })
}

/// Set and name of each symbol, the best first.
fn iconify_names(answer: &Value) -> Vec<(String, String)> {
    let plain = |s: &str| {
        !s.is_empty()
            && s.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-')
    };
    let icon = |name: &Value| {
        let (set, name) = name.as_str()?.split_once(':')?;
        (plain(set) && plain(name)).then(|| (set.to_owned(), name.to_owned()))
    };
    answer["icons"].as_array().into_iter().flatten().filter_map(icon).collect()
}

/// Draws a symbol from the data of its set.
fn iconify_symbol(set: &Value, name: &str) -> Option<Symbol> {
    let alias = &set["aliases"][name];
    // Some are another one turned or mirrored, which is among the results itself.
    if ["rotate", "hFlip", "vFlip"].iter().any(|change| !alias[change].is_null()) {
        return None;
    }
    let icon = &set["icons"][alias["parent"].as_str().unwrap_or(name)];
    let number = |key: &str, default: f64| {
        icon[key].as_f64().or_else(|| set[key].as_f64()).unwrap_or(default)
    };
    let (left, top) = (number("left", 0.0), number("top", 0.0));
    let (width, height) = (number("width", 16.0), number("height", 16.0));
    let body = icon["body"].as_str()?;
    Some(Symbol {
        title: name.replace('-', " "),
        svg: format!(
            r#"<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" viewBox="{left} {top} {width} {height}">{body}</svg>"#
        ),
    })
}

fn steam(answer: &Value) -> Vec<Found> {
    let game = |item: &Value| found(item["name"].as_str()?, item["tiny_image"].as_str()?);
    answer["items"].as_array().into_iter().flatten().filter_map(game).collect()
}

fn wikimedia(answer: &Value) -> Vec<Found> {
    // Missing if nothing was found. The order is in each page.
    let mut pages: Vec<_> =
        answer["query"]["pages"].as_object().into_iter().flat_map(|p| p.values()).collect();
    pages.sort_by_key(|p| p["index"].as_i64());
    let picture = |page: &&Value| {
        let title = page["title"].as_str()?;
        let title = title.split_once(':').map_or(title, |(_, name)| name);
        let title = title.rsplit_once('.').map_or(title, |(name, _)| name);
        found(title, page["imageinfo"][0]["thumburl"].as_str()?)
    };
    pages.iter().filter_map(picture).collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn pictures_only_come_from_the_services() {
        let may = |url| Url::parse(url).is_ok_and(|url| known(&url));
        assert!(may("https://shared.akamai.steamstatic.com/a/b.jpg?t=1"));
        assert!(may("https://thumb.wikimedia.org/a/250px-b.png"));
        for url in [
            "http://thumb.wikimedia.org/a.png",
            "https://thumb.wikimedia.org:8443/a.png",
            "https://thumb.wikimedia.org@192.168.0.1/",
            "https://127.0.0.1/steamstatic.com",
            "https://evil-steamstatic.com/a.jpg",
            "https://steamstatic.com.example.org/a.jpg",
            "file:///etc/passwd",
        ] {
            assert!(!may(url), "{url}");
        }
    }

    #[test]
    fn only_pictures_are_passed_on() {
        assert_eq!(picture_type("image/svg+xml; charset=utf-8"), Some("image/svg+xml"));
        assert_eq!(picture_type("IMAGE/PNG"), Some("image/png"));
        assert_eq!(picture_type("text/html"), None);
    }

    #[test]
    fn answers_of_the_services_are_understood() {
        let answer = json!({ "icons": ["mdi:sword-cross", "bad", "../x:y", "a:b?c", "a:"] });
        assert_eq!(iconify_names(&answer), [("mdi".to_owned(), "sword-cross".to_owned())]);
        let set = json!({
            "icons": { "sword": { "body": "<path/>", "width": 32 }, "axe": { "body": "<g/>" } },
            "aliases": { "blade": { "parent": "sword" }, "left": { "parent": "axe", "hFlip": true } },
            "height": 24,
        });
        let symbol = iconify_symbol(&set, "blade").unwrap();
        assert_eq!(symbol.title, "blade");
        assert!(symbol.svg.contains(r#"viewBox="0 0 32 24"><path/></svg>"#), "{}", symbol.svg);
        assert!(iconify_symbol(&set, "axe").unwrap().svg.contains(r#""0 0 16 24""#));
        assert_eq!(iconify_symbol(&set, "left"), None);
        assert_eq!(iconify_symbol(&set, "missing"), None);

        let image = "https://shared.akamai.steamstatic.com/apps/10/capsule_231x87.jpg?t=1";
        let answer = json!({ "total": 2, "items": [
            { "name": "Counter-Strike", "tiny_image": image },
            { "name": "Elsewhere", "tiny_image": "https://example.org/a.jpg" },
        ] });
        assert_eq!(steam(&answer), [Found { title: "Counter-Strike".into(), url: image.into() }]);

        let page = |index, title: &str, url: &str| {
            json!({ "index": index, "title": title,
            "imageinfo": [{ "thumburl": url }] })
        };
        let answer = json!({ "query": { "pages": {
            "1": page(2, "File:Second.jpg", "https://thumb.wikimedia.org/2.jpg"),
            "9": page(1, "File:First logo.svg", "https://thumb.wikimedia.org/1.png"),
        } } });
        let titles: Vec<_> = wikimedia(&answer).into_iter().map(|f| f.title).collect();
        assert_eq!(titles, ["First logo", "Second"]);

        // Nothing found, or something entirely different.
        for nothing in [json!({}), json!([]), json!({ "batchcomplete": "" })] {
            assert!(iconify_names(&nothing).is_empty());
            assert_eq!(iconify_symbol(&nothing, "sword"), None);
            assert!(steam(&nothing).is_empty());
            assert!(wikimedia(&nothing).is_empty());
        }
    }

    /// Needs the internet: `cargo test -- --ignored services`.
    #[tokio::test]
    #[ignore = "asks the real services"]
    async fn the_real_services_answer() {
        let search = IconSearch::default();
        let findings = search.search(1, "minecraft").await.unwrap();
        let symbols = findings.symbols.expect("the service answers");
        println!("{} symbols, the first: {}", symbols.len(), symbols[0].svg);
        for found in [findings.games, findings.pictures] {
            let found = found.expect("the service answers");
            let (kind, bytes) = search.picture(1, &found[0].url).await.unwrap();
            println!(
                "{} found, the first: {} ({kind}, {} bytes)",
                found.len(),
                found[0].title,
                bytes.len()
            );
        }
    }
}
