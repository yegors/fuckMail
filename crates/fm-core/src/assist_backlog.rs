//! The local model's one queue. Nothing is stored for it: the queue is every
//! eligible received email without a saved result, in two classes, newest
//! first within each. **New** is mail dated from the account's history cutoff
//! (all mail when there is none). **Catch up** is older mail down to the
//! account's Catch up bound. New mail therefore goes ahead of a running Catch
//! up. Explicit requests are handled by the engine before either class.
use crate::local_model::{catch_up_key, history_cutoff_key, MAX_ATTEMPTS};
use crate::{err, Result, Store};
use fm_assist::ollama::Account;
use rusqlite::{params, OptionalExtension};
use serde_json::{json, Value};
use std::{cell::RefCell, collections::HashMap};

#[derive(Clone, PartialEq)]
pub(crate) struct ProgressKey {
    generation: u64,
    policy: Value,
    configured: bool,
    cutoff: Option<i64>,
    catch_up: Option<i64>,
}
/// Only small result rows are cached; never message bodies or queued jobs.
/// Each row keeps when it was counted, for callers that accept a recent count.
pub(crate) type ProgressCache = RefCell<HashMap<String, (ProgressKey, Value, std::time::Instant)>>;

/// Received mail the local model can analyse: with text, or with a subject
/// that carries the whole message, as a reminder sent to oneself does.
const ELIGIBLE: &str = "m.account=?1 AND NOT m.sent AND NOT m.trashed AND length(m.source_hash)=64
    AND (length(trim(m.body))>0 OR (length(trim(m.subject))>0 AND m.subject<>'(no subject)'))
    AND NOT EXISTS(SELECT 1 FROM google_message_state g WHERE g.account=m.account AND g.message_id=m.id
        AND (g.deleted=1 OR EXISTS(SELECT 1 FROM json_each(g.provider_labels_json) l WHERE l.value='DRAFT')))";
const DATE_MS: &str = "((julianday(m.sent_at)-2440587.5)*86400000.0)";
fn exhausted() -> String {
    format!("EXISTS(SELECT 1 FROM local_model_failures f WHERE f.account=m.account AND f.message_id=m.id AND f.attempts>={MAX_ATTEMPTS})")
}
/// A message is done when every enabled result is saved. With both off, any
/// saved result counts, so progress still shows past work.
fn done_rule(policy: &Account) -> String {
    let result = |task: &str| {
        format!("EXISTS(SELECT 1 FROM local_model_results r WHERE r.account=m.account AND r.conversation_id=m.conversation_id AND r.target=m.id AND r.task='{task}')")
    };
    let mut tasks = Vec::new();
    if policy.summaries {
        tasks.push(result("summary"));
    }
    if policy.classification {
        tasks.push(result("classification"));
    }
    if tasks.is_empty() {
        "EXISTS(SELECT 1 FROM local_model_results r WHERE r.account=m.account AND r.target=m.id)"
            .into()
    } else {
        tasks.join(" AND ")
    }
}
#[derive(Clone)]
struct Bounds {
    cutoff: Option<i64>,
    catch_up: Option<i64>,
}
/// Mail dated at or after `ms`. Besides the exact test, a text bound a
/// second wider lets SQLite read only that range of `messages_order`
/// instead of every message of the account.
fn since(ms: i64) -> String {
    match iso(ms - 1000) {
        Some(at) => format!("m.sent_at>='{at}' AND {DATE_MS}>={ms}"),
        None => format!("{DATE_MS}>={ms}"),
    }
}
/// Mail dated before `ms`, bounded the same way.
fn before(ms: i64) -> String {
    match iso(ms + 1000) {
        Some(at) => format!("m.sent_at<'{at}' AND {DATE_MS}<{ms}"),
        None => format!("{DATE_MS}<{ms}"),
    }
}
/// `ms` in the stored `sent_at` format.
fn iso(ms: i64) -> Option<String> {
    chrono::DateTime::from_timestamp_millis(ms)
        .map(|at| at.format("%Y-%m-%dT%H:%M:%S%.3fZ").to_string())
}
impl Bounds {
    fn new_class(&self) -> String {
        self.cutoff.map_or("1".into(), since)
    }
    /// None when this account has nothing in the Catch up class.
    fn catch_up_class(&self) -> Option<String> {
        let (cutoff, from) = (self.cutoff?, self.catch_up?);
        (from < cutoff).then(|| format!("{} AND {}", before(cutoff), since(from)))
    }
    /// Everything the queue reaches for this account.
    fn queued(&self) -> String {
        match (self.cutoff, self.catch_up) {
            (None, _) => "1".into(),
            (Some(cutoff), Some(from)) => since(from.min(cutoff)),
            (Some(cutoff), None) => since(cutoff),
        }
    }
}
/// One account's row in a [`ProgressPlan`].
#[derive(Clone)]
struct PlannedRow {
    id: String,
    policy: Account,
    configured: bool,
    bounds: Bounds,
    key: ProgressKey,
    /// Whether `last` answers this request as it is.
    fresh: bool,
    /// The latest counts made for this account, if any.
    last: Option<Value>,
}
/// Progress rows for one request: those answered by earlier counts and those
/// that need counting. Made by [`Store::local_model_progress_plan`].
#[derive(Clone)]
pub struct ProgressPlan {
    rows: Vec<PlannedRow>,
    cacheable: bool,
}
impl ProgressPlan {
    /// Whether any row lacks counts that answer this request.
    pub fn needs_count(&self) -> bool {
        self.rows.iter().any(|row| !row.fresh)
    }
    /// The reply as far as counts allow. A row whose counts are out of date
    /// keeps them with its current settings; one never counted is left out
    /// until its first count finishes.
    pub fn assemble(self) -> Value {
        let rows: Vec<Value> = self
            .rows
            .into_iter()
            .filter_map(|row| {
                let mut value = row.last?;
                if !row.fresh {
                    policy_fields(&mut value, &row.policy, row.configured, &row.bounds);
                }
                // Raw counts that policy_fields reads stay out of the reply.
                let fields = value.as_object_mut()?;
                fields.remove("queued_found");
                fields.remove("catching_up_found");
                Some(value)
            })
            .collect();
        json!({"accounts":rows})
    }
}
/// Counts made for the rows of a [`ProgressPlan`] that needed them.
pub struct ProgressCounts(HashMap<String, Value>);
/// A read-only connection to the profile's store for progress counts. They
/// read every message, which can take seconds on a large mailbox; here they
/// run beside the writer instead of holding it.
pub struct ProgressReader {
    db: rusqlite::Connection,
}
impl ProgressReader {
    /// Opens the store in `profile` for reading only.
    pub fn open(profile: &std::path::Path) -> Result<Self> {
        let db = rusqlite::Connection::open_with_flags(
            profile.join("store.sqlite3"),
            rusqlite::OpenFlags::SQLITE_OPEN_READ_ONLY | rusqlite::OpenFlags::SQLITE_OPEN_NO_MUTEX,
        )?;
        db.busy_timeout(std::time::Duration::from_secs(2))?;
        db.execute_batch("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; PRAGMA mmap_size=1073741824; PRAGMA cache_size=-16384;")?;
        Ok(Self { db })
    }
    /// Counts every row of `plan` that needs it.
    pub fn count(&self, plan: &ProgressPlan) -> Result<ProgressCounts> {
        count_progress(&self.db, plan)
    }
    /// A handle that stops a count in progress from another thread.
    pub fn interrupter(&self) -> ProgressInterrupt {
        ProgressInterrupt(self.db.get_interrupt_handle())
    }
}
/// Stops a [`ProgressReader`]'s count in progress; the count fails.
pub struct ProgressInterrupt(rusqlite::InterruptHandle);
impl ProgressInterrupt {
    pub fn interrupt(&self) {
        self.0.interrupt();
    }
}
fn count_progress(db: &rusqlite::Connection, plan: &ProgressPlan) -> Result<ProgressCounts> {
    let mut counts = HashMap::new();
    for row in plan.rows.iter().filter(|row| !row.fresh) {
        counts.insert(row.id.clone(), count_row(db, row)?);
    }
    Ok(ProgressCounts(counts))
}
/// One account's counts. Reads every message of the account.
fn count_row(db: &rusqlite::Connection, row: &PlannedRow) -> Result<Value> {
    let local: i64 = db.query_row(
        "SELECT count(*) FROM messages m WHERE m.account=?1 AND NOT EXISTS(SELECT 1 FROM google_message_state g WHERE g.account=m.account AND g.message_id=m.id AND g.deleted=1)",
        [&row.id],
        |r| r.get(0),
    )?;
    let catch_up = row.bounds.catch_up_class().unwrap_or_else(|| "0".into());
    let (eligible, done, failed, queued, catching_up): (i64, i64, i64, i64, i64) = db.query_row(
        &format!("SELECT count(*),COALESCE(SUM(done),0),COALESCE(SUM(NOT done AND failed),0),COALESCE(SUM(NOT done AND NOT failed AND queued),0),COALESCE(SUM(NOT done AND NOT failed AND catch_up),0)
            FROM (SELECT {} AS done,{} AS failed,{} AS queued,{catch_up} AS catch_up FROM messages m WHERE {ELIGIBLE})",
            done_rule(&row.policy), exhausted(), row.bounds.queued()),
        [&row.id],
        |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)),
    )?;
    let mut value = json!({"account":row.id,"local":local,"eligible":eligible,"done":done,"queued_found":queued,
        "failed":failed,"catching_up_found":catching_up > 0});
    policy_fields(&mut value, &row.policy, row.configured, &row.bounds);
    Ok(value)
}
/// The fields of a progress row that follow settings rather than counts.
fn policy_fields(value: &mut Value, policy: &Account, configured: bool, bounds: &Bounds) {
    let enabled = configured && (policy.summaries || policy.classification);
    let queued = if enabled {
        value["queued_found"].as_i64().unwrap_or(0)
    } else {
        0
    };
    let (eligible, done, failed) = (
        value["eligible"].as_i64().unwrap_or(0),
        value["done"].as_i64().unwrap_or(0),
        value["failed"].as_i64().unwrap_or(0),
    );
    let fields = json!({"queued":queued,"unprocessed":(eligible-done-queued-failed).max(0),
        "model_configured":configured,"enabled":enabled,
        "summaries":policy.summaries,"classification":policy.classification,
        "paused":policy.paused,"history_cutoff":bounds.cutoff,"catch_up_from":bounds.catch_up,
        "catching_up":enabled && value["catching_up_found"].as_bool().unwrap_or(false)});
    for (key, field) in fields.as_object().unwrap() {
        value[key] = field.clone();
    }
}
impl Store {
    fn meta_value(&self, key: &str) -> Result<Option<i64>> {
        Ok(self
            .db
            .query_row("SELECT value FROM meta WHERE key=?1", [key], |r| r.get(0))
            .optional()?)
    }
    fn bounds(&self, account: &str) -> Result<Bounds> {
        Ok(Bounds {
            cutoff: self.meta_value(&history_cutoff_key(account))?,
            catch_up: self.meta_value(&catch_up_key(account))?,
        })
    }
    /// The next emails for the model, up to `limit`, all from the first
    /// account and class with work (empty when the queue is empty). Accounts in
    /// `held` (paused in this session) are skipped; within each class accounts
    /// take turns, starting after `after`. `cursors` holds where earlier batches
    /// stopped (`{account, class, date, id}`), so mail already passed is not
    /// scanned again.
    pub fn local_model_next(
        &self,
        held: &[String],
        after: Option<&str>,
        limit: usize,
        cursors: &[Value],
    ) -> Result<Vec<Value>> {
        let settings = self.local_model_policy()?;
        if settings.model.is_none() {
            return Ok(vec![]);
        }
        let mut accounts: Vec<String> = self
            .db
            .prepare("SELECT id FROM accounts WHERE lifecycle_state='active' ORDER BY id")?
            .query_map([], |r| r.get(0))?
            .collect::<rusqlite::Result<_>>()?;
        accounts.retain(|a| {
            let policy = settings.accounts.get(a).cloned().unwrap_or_default();
            (policy.summaries || policy.classification) && !policy.paused && !held.contains(a)
        });
        if let Some(pos) = after.and_then(|a| accounts.iter().position(|x| x == a)) {
            accounts.rotate_left(pos + 1);
        }
        let mut classes = Vec::new();
        for account in &accounts {
            classes.push(("new", account.clone(), self.bounds(account)?.new_class()));
        }
        for account in &accounts {
            if let Some(rule) = self.bounds(account)?.catch_up_class() {
                classes.push(("catch_up", account.clone(), rule));
            }
        }
        for (class, account, rule) in classes {
            let policy = settings.accounts.get(&account).cloned().unwrap_or_default();
            let cursor = cursors
                .iter()
                .find(|c| c["class"] == class && c["account"] == account.as_str());
            let (after_date, after_id) = (
                cursor.and_then(|c| c["date"].as_str()),
                cursor.and_then(|c| c["id"].as_str()),
            );
            let sql = format!("SELECT m.id,m.conversation_id,m.sent_at FROM messages m WHERE {ELIGIBLE} AND NOT ({}) AND NOT {} AND {rule}
                AND (?2 IS NULL OR m.sent_at<?2 OR (m.sent_at=?2 AND m.id<?3)) ORDER BY m.sent_at DESC,m.id DESC LIMIT ?4", done_rule(&policy), exhausted());
            let rows = self
                .db
                .prepare(&sql)?
                .query_map(params![account, after_date, after_id, limit as i64], |r| {
                    Ok(json!({"account":account,"id":r.get::<_,String>(0)?,"conversation_id":r.get::<_,String>(1)?,"date":r.get::<_,String>(2)?,"class":class}))
                })?
                .collect::<rusqlite::Result<Vec<_>>>()?;
            if !rows.is_empty() {
                return Ok(rows);
            }
        }
        Ok(vec![])
    }
    /// Whether one email still needs the model: eligible, enabled, without its
    /// results and not failed out. Checked just before inference.
    pub fn local_model_pending(&self, account: &str, message: &str) -> Result<bool> {
        let settings = self.local_model_policy()?;
        let policy = settings.accounts.get(account).cloned().unwrap_or_default();
        if settings.model.is_none() || (!policy.summaries && !policy.classification) {
            return Ok(false);
        }
        Ok(self.db.query_row(
            &format!("SELECT EXISTS(SELECT 1 FROM messages m WHERE {ELIGIBLE} AND m.id=?2 AND NOT ({}) AND NOT {})", done_rule(&policy), exhausted()),
            params![account, message],
            |r| r.get(0),
        )?)
    }
    /// The newest stored message row: it grows when new mail is stored, which
    /// sends the queue back to its top.
    pub fn local_model_newest_row(&self) -> Result<i64> {
        Ok(self
            .db
            .query_row("SELECT COALESCE(MAX(rowid),0) FROM messages", [], |r| {
                r.get(0)
            })?)
    }
    /// Per-account counts for the Accounts view and account tabs. Unchanged
    /// mail/model state reuses its counts; policy and time bounds are rechecked.
    pub fn local_model_progress(&self, account: Option<&str>) -> Result<Value> {
        self.local_model_progress_within(account, None)
    }
    /// [`Store::local_model_progress`], but counts made less than `max_age`
    /// ago are reused while only mail has changed since. Counting reads every
    /// message, so a progress display polled during sync would otherwise hold
    /// the store for seconds at a time. Policy and bound changes still recount.
    pub fn local_model_progress_within(
        &self,
        account: Option<&str>,
        max_age: Option<std::time::Duration>,
    ) -> Result<Value> {
        let plan = self.local_model_progress_plan(account, max_age)?;
        if !plan.needs_count() {
            return Ok(plan.assemble());
        }
        let counts = count_progress(&self.db, &plan)?;
        Ok(self.local_model_progress_save(plan, counts))
    }
    /// Works out which progress rows can be answered from counts already made
    /// and which need counting. Cheap: settings, bounds and the cache only.
    /// Counting itself can run on a [`ProgressReader`], off the writer.
    pub fn local_model_progress_plan(
        &self,
        account: Option<&str>,
        max_age: Option<std::time::Duration>,
    ) -> Result<ProgressPlan> {
        let generation = self.mail_changes.model_progress_generation(&self.db);
        let cacheable = self.db.is_autocommit();
        if !cacheable {
            self.model_progress_cache.borrow_mut().clear();
        }
        let settings = self.local_model_policy()?;
        let accounts: Vec<String> = self
            .db
            .prepare("SELECT id FROM accounts WHERE lifecycle_state='active' AND (?1 IS NULL OR id=?1) ORDER BY id")?
            .query_map([account], |r| r.get(0))?
            .collect::<rusqlite::Result<_>>()?;
        let cache = self.model_progress_cache.borrow();
        let mut rows = Vec::new();
        for id in accounts {
            let policy = settings.accounts.get(&id).cloned().unwrap_or_default();
            let bounds = self.bounds(&id)?;
            let key = ProgressKey {
                generation,
                policy: serde_json::to_value(&policy)?,
                configured: settings.model.is_some(),
                cutoff: bounds.cutoff,
                catch_up: bounds.catch_up,
            };
            let recent = |old: &ProgressKey, at: &std::time::Instant| {
                max_age.is_some_and(|age| at.elapsed() < age)
                    && old.policy == key.policy
                    && old.configured == key.configured
                    && old.cutoff == key.cutoff
                    && old.catch_up == key.catch_up
            };
            let (fresh, last) = match cache.get(&id).filter(|_| cacheable) {
                Some((old, value, at)) if *old == key || recent(old, at) => {
                    (true, Some(value.clone()))
                }
                Some((_, value, _)) => (false, Some(value.clone())),
                None => (false, None),
            };
            rows.push(PlannedRow {
                id,
                policy,
                configured: settings.model.is_some(),
                bounds,
                key,
                fresh,
                last,
            });
        }
        Ok(ProgressPlan { rows, cacheable })
    }
    /// Keeps `counts` for later polls and answers `plan` with them.
    pub fn local_model_progress_save(&self, plan: ProgressPlan, counts: ProgressCounts) -> Value {
        let mut plan = plan;
        let now = std::time::Instant::now();
        let mut cache = self.model_progress_cache.borrow_mut();
        for row in &mut plan.rows {
            let Some(value) = counts.0.get(&row.id) else {
                continue;
            };
            if plan.cacheable {
                if cache.len() >= 256 && !cache.contains_key(&row.id) {
                    cache.clear();
                }
                cache.insert(row.id.clone(), (row.key.clone(), value.clone(), now));
            }
            row.fresh = true;
            row.last = Some(value.clone());
        }
        plan.assemble()
    }
    /// How many unprocessed emails each Catch up range would add.
    pub fn local_model_catch_up_counts(&self, account: &str) -> Result<Value> {
        self.require_active_account(account)?;
        let settings = self.local_model_policy()?;
        let policy = settings.accounts.get(account).cloned().unwrap_or_default();
        let enabled = settings.model.is_some() && (policy.summaries || policy.classification);
        let bounds = self.bounds(account)?;
        let now = chrono::Utc::now().timestamp_millis();
        let day = 86_400_000i64;
        // Mail already in the queue is not counted again.
        let outside = format!("NOT ({})", bounds.queued());
        let (week, month, year, all): (i64, i64, i64, i64) = self.db.query_row(
            &format!("SELECT COALESCE(SUM(d>=?2),0),COALESCE(SUM(d>=?3),0),COALESCE(SUM(d>=?4),0),count(*) FROM (SELECT {DATE_MS} AS d FROM messages m
                WHERE {ELIGIBLE} AND NOT ({}) AND NOT {} AND {outside} AND {DATE_MS}<=?5)", done_rule(&policy), exhausted()),
            params![account, now - 7 * day, now - 30 * day, now - 365 * day, now + 60_000],
            |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)),
        )?;
        Ok(
            json!({"account":account,"enabled":enabled,"ranges":{"week":week,"month":month,"year":year,"all":all}}),
        )
    }
    /// Widen the queue to older mail: `week`, `month`, `year` or `all`.
    /// The bound only moves further back; `stop` removes it.
    pub fn local_model_catch_up(&self, account: &str, range: &str) -> Result<Value> {
        self.require_active_account(account)?;
        let day = 86_400_000i64;
        let now = chrono::Utc::now().timestamp_millis();
        let from = match range {
            "week" => now - 7 * day,
            "month" => now - 30 * day,
            "year" => now - 365 * day,
            // Year 1: every readable date.
            "all" => -62_135_596_800_000,
            "stop" => {
                self.db
                    .execute("DELETE FROM meta WHERE key=?1", [catch_up_key(account)])?;
                return self.local_model_progress(Some(account));
            }
            _ => {
                return Err(err(
                    "invalid_request",
                    "Choose week, month, year, all or stop",
                ))
            }
        };
        self.db.execute(
            "INSERT INTO meta(key,value) VALUES(?1,?2) ON CONFLICT(key) DO UPDATE SET value=min(value,excluded.value)",
            params![catch_up_key(account), from],
        )?;
        self.local_model_progress(Some(account))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::local_model::set_history_analysis;
    use fm_assist::ollama::{self, Settings};
    const ACCOUNT: &str = "windscribe";
    fn store() -> (tempfile::TempDir, Store) {
        let dir = tempfile::tempdir().unwrap();
        let mut s = Store::open_synthetic(dir.path()).unwrap();
        let mut settings = Settings {
            model: Some(ollama::Model {
                name: "fixture".into(),
                digest: "a".repeat(64),
            }),
            ..Default::default()
        };
        // Only the one account under test; others would share the queue.
        let others: Vec<String> =
            s.db.prepare("SELECT id FROM accounts WHERE id<>?1")
                .unwrap()
                .query_map([ACCOUNT], |r| r.get(0))
                .unwrap()
                .collect::<rusqlite::Result<_>>()
                .unwrap();
        for other in others {
            settings.accounts.insert(
                other,
                Account {
                    summaries: false,
                    classification: false,
                    ..Default::default()
                },
            );
        }
        s.local_model_handle(
            "assist_settings_save",
            None,
            &json!({"expected_revision":0,"settings":settings}),
        )
        .unwrap();
        (dir, s)
    }
    fn finish(s: &Store, next: &Value) {
        let plan = s
            .local_model_prepare(
                ACCOUNT,
                next["conversation_id"].as_str().unwrap(),
                next["id"].as_str().unwrap(),
            )
            .unwrap();
        s.local_model_finish(
            &plan,
            json!({"summary":"You are asked to review.","sender_kind":"human","category_ids":[]}),
        )
        .unwrap();
    }
    fn set_date(s: &Store, id: &str, at: chrono::DateTime<chrono::Utc>) {
        s.db.execute(
            "UPDATE messages SET sent_at=?3 WHERE account=?1 AND id=?2",
            params![ACCOUNT, id, at.format("%Y-%m-%dT%H:%M:%S%.3fZ").to_string()],
        )
        .unwrap();
    }
    fn progress(s: &Store) -> Value {
        s.local_model_progress(Some(ACCOUNT)).unwrap()["accounts"][0].clone()
    }
    fn measured_progress(s: &mut Store) -> (Value, u64) {
        use std::sync::{
            atomic::{AtomicU64, Ordering},
            Arc,
        };
        let steps = Arc::new(AtomicU64::new(0));
        let observed = steps.clone();
        s.db.progress_handler(
            1,
            Some(move || {
                observed.fetch_add(1, Ordering::Relaxed);
                false
            }),
        )
        .unwrap();
        let value = progress(s);
        s.db.progress_handler(0, None::<fn() -> bool>).unwrap();
        (value, steps.load(Ordering::Relaxed))
    }

    #[test]
    fn progress_polls_reuse_counts_across_unrelated_writes() {
        let (_dir, mut s) = store();
        let (first, scanned) = measured_progress(&mut s);
        let (again, cached) = measured_progress(&mut s);
        assert_eq!(again, first);
        assert!(cached * 10 < scanned, "cached={cached}, scan={scanned}");
        s.db.execute("UPDATE calendar_publication SET revision=revision+1", [])
            .unwrap();
        s.db.execute("UPDATE meta SET value=value+1 WHERE key='revision'", [])
            .unwrap();
        let (again, after_unrelated) = measured_progress(&mut s);
        assert_eq!(again, first);
        assert!(after_unrelated * 10 < scanned);
        eprintln!(
            "progress SQL steps: full={scanned}, cached={cached}, unrelated={after_unrelated}"
        );
    }

    #[test]
    fn polling_progress_reuses_recent_counts_while_mail_changes() {
        let (_dir, mut s) = store();
        let minute = Some(std::time::Duration::from_secs(60));
        let within = |s: &Store, age| {
            s.local_model_progress_within(Some(ACCOUNT), age).unwrap()["accounts"][0].clone()
        };
        let first = within(&s, minute);
        let next = s.local_model_next(&[], None, 1, &[]).unwrap().remove(0);
        finish(&s, &next);
        // A poll that accepts a recent count skips the recount...
        let (_, recount) = measured_progress(&mut s);
        let first_done = first["done"].as_i64().unwrap();
        assert_eq!(
            within(&s, minute)["done"],
            first_done + 1,
            "the exact read above refreshed the cache"
        );
        finish(
            &s,
            &s.local_model_next(&[], None, 1, &[]).unwrap().remove(0),
        );
        assert_eq!(
            within(&s, minute)["done"],
            first_done + 1,
            "a recent count is reused"
        );
        // ...an exact read, or an expired allowance, recounts.
        assert_eq!(
            within(&s, Some(std::time::Duration::ZERO))["done"],
            first_done + 2
        );
        finish(
            &s,
            &s.local_model_next(&[], None, 1, &[]).unwrap().remove(0),
        );
        assert_eq!(progress(&s)["done"], first_done + 3);
        assert!(recount > 0);
        // A policy change always recounts.
        let mut settings = s.local_model_settings().unwrap();
        settings["settings"]["accounts"][ACCOUNT]["summaries"] = json!(false);
        settings["settings"]["accounts"][ACCOUNT]["classification"] = json!(false);
        s.local_model_handle(
            "assist_settings_save",
            None,
            &json!({"expected_revision":settings["revision"],"settings":settings["settings"]}),
        )
        .unwrap();
        assert_eq!(within(&s, minute)["enabled"], false);
    }

    #[test]
    fn progress_counts_on_a_reader_beside_the_writer() {
        let (dir, s) = store();
        let exact = progress(&s);
        s.model_progress_cache.borrow_mut().clear();
        let plan = s.local_model_progress_plan(Some(ACCOUNT), None).unwrap();
        assert!(plan.needs_count());
        assert_eq!(
            plan.clone().assemble()["accounts"],
            json!([]),
            "an account never counted waits for its first count"
        );
        let reader = ProgressReader::open(dir.path()).unwrap();
        let counts = reader.count(&plan).unwrap();
        let reply = s.local_model_progress_save(plan, counts);
        assert_eq!(
            reply["accounts"][0], exact,
            "the reader counts what the writer does"
        );
        assert!(!s
            .local_model_progress_plan(Some(ACCOUNT), None)
            .unwrap()
            .needs_count());
        // After more work the last counts answer, with current settings, until
        // the next count finishes.
        finish(
            &s,
            &s.local_model_next(&[], None, 1, &[]).unwrap().remove(0),
        );
        let plan = s.local_model_progress_plan(Some(ACCOUNT), None).unwrap();
        assert!(plan.needs_count());
        assert_eq!(
            plan.clone().assemble()["accounts"][0]["done"],
            exact["done"]
        );
        let counts = reader.count(&plan).unwrap();
        assert_eq!(
            s.local_model_progress_save(plan, counts)["accounts"][0]["done"],
            exact["done"].as_i64().unwrap() + 1
        );
        assert!(
            reader
                .db
                .execute("DELETE FROM local_model_results", [])
                .is_err(),
            "the reader cannot write"
        );
    }

    #[test]
    fn progress_refreshes_results_failures_bounds_policy_and_account_visibility() {
        let (_dir, mut s) = store();
        let first = progress(&s);
        let next = s.local_model_next(&[], None, 1, &[]).unwrap().remove(0);
        finish(&s, &next);
        assert_eq!(
            progress(&s)["done"].as_i64(),
            Some(first["done"].as_i64().unwrap() + 1)
        );
        // Unqualified DELETE can use SQLite's truncate optimization without row hooks.
        s.db.execute("DELETE FROM local_model_results", []).unwrap();
        assert_eq!(progress(&s)["done"], 0);
        s.db.execute(
            "INSERT INTO local_model_failures VALUES(?1,?2,?3,'test','test','2026-09-27')",
            params![ACCOUNT, next["id"].as_str().unwrap(), MAX_ATTEMPTS],
        )
        .unwrap();
        assert_eq!(progress(&s)["failed"], 1);
        s.db.execute(
            "INSERT INTO meta VALUES(?1,?2) ON CONFLICT(key) DO UPDATE SET value=excluded.value",
            params![history_cutoff_key(ACCOUNT), 4102444800000i64],
        )
        .unwrap();
        assert_eq!(progress(&s)["queued"], 0);
        s.db.execute(
            "INSERT INTO meta VALUES(?1,0) ON CONFLICT(key) DO UPDATE SET value=0",
            [catch_up_key(ACCOUNT)],
        )
        .unwrap();
        assert!(progress(&s)["queued"].as_i64().unwrap() > 0);
        let mut settings = s.local_model_settings().unwrap();
        settings["settings"]["accounts"][ACCOUNT]["summaries"] = json!(false);
        settings["settings"]["accounts"][ACCOUNT]["classification"] = json!(false);
        s.local_model_handle(
            "assist_settings_save",
            None,
            &json!({"expected_revision":settings["revision"],"settings":settings["settings"]}),
        )
        .unwrap();
        assert_eq!(progress(&s)["enabled"], false);
        assert_eq!(progress(&s)["queued"], 0);
        s.db.execute(
            "UPDATE accounts SET lifecycle_state='removed' WHERE id=?1",
            [ACCOUNT],
        )
        .unwrap();
        assert_eq!(
            s.local_model_progress(Some(ACCOUNT)).unwrap()["accounts"],
            json!([])
        );
    }

    #[test]
    fn progress_refreshes_provider_draft_and_deleted_state() {
        let (_dir, s) = store();
        let first = progress(&s);
        let next = s.local_model_next(&[], None, 1, &[]).unwrap().remove(0);
        let id = next["id"].as_str().unwrap();
        s.db.execute(
            "INSERT INTO google_message_state(account,message_id,remote_thread_id,history_id,provider_labels_json,deleted) VALUES(?1,?2,'test','1','[\"DRAFT\"]',0)
                ON CONFLICT(account,message_id) DO UPDATE SET provider_labels_json='[\"DRAFT\"]',deleted=0",
            params![ACCOUNT, id],
        )
        .unwrap();
        assert_eq!(progress(&s)["local"], first["local"]);
        assert_eq!(
            progress(&s)["eligible"].as_i64(),
            Some(first["eligible"].as_i64().unwrap() - 1)
        );
        s.db.execute(
            "UPDATE google_message_state SET provider_labels_json='[]',deleted=1 WHERE account=?1 AND message_id=?2",
            params![ACCOUNT, id],
        )
        .unwrap();
        assert_eq!(
            progress(&s)["local"].as_i64(),
            Some(first["local"].as_i64().unwrap() - 1)
        );
        s.db.execute(
            "UPDATE google_message_state SET deleted=0 WHERE account=?1 AND message_id=?2",
            params![ACCOUNT, id],
        )
        .unwrap();
        assert_eq!(progress(&s), first);
    }

    #[test]
    fn progress_cannot_retain_transaction_or_savepoint_results_after_rollback() {
        let (_dir, s) = store();
        let first = progress(&s);
        s.db.execute_batch("BEGIN; UPDATE messages SET trashed=1;")
            .unwrap();
        assert_eq!(progress(&s)["eligible"], 0);
        s.db.execute_batch("SAVEPOINT inner; UPDATE messages SET trashed=0;")
            .unwrap();
        assert!(progress(&s)["eligible"].as_i64().unwrap() > 0);
        s.db.execute_batch("ROLLBACK TO inner;").unwrap();
        assert_eq!(progress(&s)["eligible"], 0);
        s.db.execute_batch("ROLLBACK;").unwrap();
        assert_eq!(progress(&s), first);
        s.db.execute_batch("BEGIN; UPDATE messages SET trashed=1; COMMIT;")
            .unwrap();
        assert_eq!(progress(&s)["eligible"], 0);
    }
    #[test]
    fn the_queue_runs_newest_first_and_empties_once_everything_is_saved() {
        let (_dir, s) = store();
        let start = progress(&s);
        assert!(start["queued"].as_i64().unwrap() > 4);
        assert_eq!(start["queued"], start["eligible"]);
        let mut last: Option<String> = None;
        let mut seen = 0;
        while let Some(next) = s
            .local_model_next(&[], None, 1, &[])
            .unwrap()
            .into_iter()
            .next()
        {
            let date = next["date"].as_str().unwrap().to_owned();
            assert!(last.as_ref().is_none_or(|l| *l >= date), "newest first");
            assert_eq!(next["class"], "new");
            finish(&s, &next);
            last = Some(date);
            seen += 1;
            assert!(seen <= 1000);
        }
        let end = progress(&s);
        assert_eq!(end["queued"], 0);
        assert_eq!(end["done"], end["eligible"]);
        assert_eq!(seen, start["queued"].as_i64().unwrap());
    }
    #[test]
    fn mail_with_only_a_subject_is_queued_and_blank_mail_is_not() {
        let (_dir, s) = store();
        let ids: Vec<String> =
            s.db.prepare("SELECT m.id FROM messages m WHERE m.account=?1 AND NOT m.sent AND length(m.source_hash)=64 ORDER BY m.id LIMIT 2")
                .unwrap()
                .query_map([ACCOUNT], |r| r.get(0))
                .unwrap()
                .collect::<rusqlite::Result<_>>()
                .unwrap();
        let eligible = progress(&s)["eligible"].as_i64().unwrap();
        for (id, subject) in ids
            .iter()
            .zip(["Dont forget to milk the cow", "(no subject)"])
        {
            s.db.execute(
                "UPDATE messages SET body='',subject=?3 WHERE account=?1 AND id=?2",
                params![ACCOUNT, id, subject],
            )
            .unwrap();
        }
        assert!(s.local_model_pending(ACCOUNT, &ids[0]).unwrap());
        assert!(!s.local_model_pending(ACCOUNT, &ids[1]).unwrap());
        assert_eq!(progress(&s)["eligible"].as_i64().unwrap(), eligible - 1);
    }
    #[test]
    fn new_mail_goes_ahead_of_catch_up_and_catch_up_only_widens() {
        let (_dir, s) = store();
        set_history_analysis(&s.db, ACCOUNT, false).unwrap();
        let before = progress(&s);
        assert_eq!(before["queued"], 0, "fixture mail predates the cutoff");
        assert_eq!(before["unprocessed"], before["eligible"]);
        assert!(s
            .local_model_next(&[], None, 1, &[])
            .unwrap()
            .into_iter()
            .next()
            .is_none());
        let ids: Vec<String> =
            s.db.prepare("SELECT id FROM messages WHERE account=?1 AND NOT sent ORDER BY rowid")
                .unwrap()
                .query_map([ACCOUNT], |r| r.get(0))
                .unwrap()
                .collect::<rusqlite::Result<_>>()
                .unwrap();
        let now = chrono::Utc::now();
        set_date(&s, &ids[0], now - chrono::Duration::days(3));
        let counts = s.local_model_catch_up_counts(ACCOUNT).unwrap();
        assert_eq!(counts["ranges"]["week"], 1);
        assert_eq!(counts["ranges"]["all"], before["eligible"]);
        s.local_model_catch_up(ACCOUNT, "all").unwrap();
        let first = s
            .local_model_next(&[], None, 1, &[])
            .unwrap()
            .into_iter()
            .next()
            .unwrap();
        assert_eq!(first["id"], ids[0], "newest catch-up mail first");
        assert_eq!(first["class"], "catch_up");
        assert_eq!(progress(&s)["catching_up"], true);
        // Mail arriving now overtakes the running catch-up.
        set_date(&s, &ids[1], now + chrono::Duration::seconds(5));
        let next = s
            .local_model_next(&[], None, 1, &[])
            .unwrap()
            .into_iter()
            .next()
            .unwrap();
        assert_eq!(next["id"], ids[1]);
        assert_eq!(next["class"], "new");
        // A narrower range never shrinks the queue.
        s.local_model_catch_up(ACCOUNT, "week").unwrap();
        assert_eq!(progress(&s)["unprocessed"], 0);
        assert_eq!(
            s.local_model_catch_up_counts(ACCOUNT).unwrap()["ranges"]["all"],
            0
        );
        s.local_model_catch_up(ACCOUNT, "stop").unwrap();
        assert_eq!(progress(&s)["queued"], 1, "only the new message remains");
        assert!(s.local_model_catch_up(ACCOUNT, "decade").is_err());
    }
    #[test]
    fn paused_held_and_failing_mail_leave_the_queue() {
        let (_dir, mut s) = store();
        let first = s
            .local_model_next(&[], None, 1, &[])
            .unwrap()
            .into_iter()
            .next()
            .unwrap();
        assert!(s
            .local_model_next(&[ACCOUNT.into()], None, 1, &[])
            .unwrap()
            .into_iter()
            .next()
            .is_none());
        let id = first["id"].as_str().unwrap();
        assert_eq!(
            s.local_model_fail(ACCOUNT, id, "invalid_assistance_result", "Bad JSON")
                .unwrap(),
            1
        );
        assert_eq!(
            s.local_model_next(&[], None, 1, &[])
                .unwrap()
                .into_iter()
                .next()
                .unwrap()["id"],
            id,
            "one retry"
        );
        s.local_model_fail(ACCOUNT, id, "invalid_assistance_result", "Bad JSON")
            .unwrap();
        assert_ne!(
            s.local_model_next(&[], None, 1, &[])
                .unwrap()
                .into_iter()
                .next()
                .unwrap()["id"],
            id
        );
        assert_eq!(progress(&s)["failed"], 1);
        // An explicit request that succeeds clears the failure.
        finish(&s, &first);
        assert_eq!(progress(&s)["failed"], 0);
        let state = s.local_model_settings().unwrap();
        let mut settings: Settings = serde_json::from_value(state["settings"].clone()).unwrap();
        settings.accounts.entry(ACCOUNT.into()).or_default().paused = true;
        s.local_model_handle(
            "assist_settings_save",
            None,
            &json!({"expected_revision":state["revision"],"settings":settings}),
        )
        .unwrap();
        assert!(s
            .local_model_next(&[], None, 1, &[])
            .unwrap()
            .into_iter()
            .next()
            .is_none());
        let paused = progress(&s);
        assert_eq!(paused["paused"], true);
        assert!(
            paused["queued"].as_i64().unwrap() > 0,
            "paused mail stays queued"
        );
    }
    #[test]
    fn accounts_take_turns_within_a_class() {
        let (_dir, mut s) = store();
        let state = s.local_model_settings().unwrap();
        let mut settings: Settings = serde_json::from_value(state["settings"].clone()).unwrap();
        settings.accounts.clear();
        s.local_model_handle(
            "assist_settings_save",
            None,
            &json!({"expected_revision":state["revision"],"settings":settings}),
        )
        .unwrap();
        let first = s
            .local_model_next(&[], None, 1, &[])
            .unwrap()
            .into_iter()
            .next()
            .unwrap();
        let account = first["account"].as_str().unwrap();
        let second = s
            .local_model_next(&[], Some(account), 1, &[])
            .unwrap()
            .into_iter()
            .next()
            .unwrap();
        assert_ne!(second["account"], account);
    }
    #[test]
    fn batches_continue_where_they_stopped_and_pending_is_checked_per_email() {
        let (_dir, s) = store();
        let first = s.local_model_next(&[], None, 3, &[]).unwrap();
        assert_eq!(first.len(), 3);
        let more = s
            .local_model_next(&[], None, 3, &[first[2].clone()])
            .unwrap();
        assert_eq!(more.len(), 3);
        let all = s.local_model_next(&[], None, 6, &[]).unwrap();
        let ids = |rows: &[Value]| rows.iter().map(|r| r["id"].clone()).collect::<Vec<_>>();
        assert_eq!(
            ids(&all),
            [ids(&first), ids(&more)].concat(),
            "a continued batch is the same order"
        );
        let id = first[0]["id"].as_str().unwrap();
        assert!(s.local_model_pending(ACCOUNT, id).unwrap());
        finish(&s, &first[0]);
        assert!(!s.local_model_pending(ACCOUNT, id).unwrap());
        let before = s.local_model_newest_row().unwrap();
        s.db.execute("INSERT INTO messages(account,id,conversation_id,remote_id,sender_name,sender_email,recipient,subject,body,sent_at,unread,starred,inbox,sent,source_hash) SELECT account,'queue-new',conversation_id,'queue-new',sender_name,sender_email,recipient,subject,body,sent_at,unread,starred,inbox,sent,source_hash FROM messages WHERE account=?1 AND id=?2",params![ACCOUNT,id]).unwrap();
        assert!(s.local_model_newest_row().unwrap() > before);
    }
}
