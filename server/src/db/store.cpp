#include "db/store.h"

#include <algorithm>
#include <cmath>

#include "util/log.h"

namespace tqtr {
namespace {

// Append-only. Each entry moves the schema from version i to i+1 (PRAGMA user_version).
const char* const kMigrations[] = {
    R"SQL(
CREATE TABLE users (
  email TEXT PRIMARY KEY,
  created_at INTEGER NOT NULL
);
CREATE TABLE credentials (
  user_email TEXT PRIMARY KEY REFERENCES users(email) ON DELETE CASCADE,
  client_id TEXT NOT NULL,
  client_secret_enc TEXT NOT NULL,
  account_seq INTEGER,
  access_token_enc TEXT,
  token_expires_at INTEGER,
  updated_at INTEGER NOT NULL
);
CREATE TABLE settings (
  user_email TEXT PRIMARY KEY REFERENCES users(email) ON DELETE CASCADE,
  confirm_orders INTEGER NOT NULL DEFAULT 1,
  telegram_chat_id TEXT,
  kill_switch INTEGER NOT NULL DEFAULT 0,
  kill_switch_at INTEGER,
  last_sync_at INTEGER,
  ui_json TEXT NOT NULL DEFAULT '{}'
);
CREATE TABLE orders (
  user_email TEXT NOT NULL REFERENCES users(email) ON DELETE CASCADE,
  order_id TEXT NOT NULL,
  client_order_id TEXT,
  symbol TEXT NOT NULL,
  side TEXT NOT NULL,
  order_type TEXT NOT NULL,
  status TEXT NOT NULL,
  price REAL,
  quantity REAL NOT NULL,
  filled_quantity REAL NOT NULL DEFAULT 0,
  average_filled_price REAL,
  ordered_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  PRIMARY KEY (user_email, order_id)
);
CREATE TABLE fills (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  user_email TEXT NOT NULL REFERENCES users(email) ON DELETE CASCADE,
  order_id TEXT NOT NULL,
  symbol TEXT NOT NULL,
  side TEXT NOT NULL,
  cum_quantity_micro INTEGER NOT NULL,
  quantity REAL NOT NULL,
  amount REAL NOT NULL,
  price REAL NOT NULL,
  commission REAL NOT NULL DEFAULT 0,
  tax REAL NOT NULL DEFAULT 0,
  filled_at INTEGER NOT NULL,
  source TEXT NOT NULL,
  UNIQUE (user_email, order_id, cum_quantity_micro)
);
CREATE INDEX fills_user_symbol_time ON fills(user_email, symbol, filled_at);
CREATE TABLE drawings (
  user_email TEXT NOT NULL REFERENCES users(email) ON DELETE CASCADE,
  symbol TEXT NOT NULL,
  data TEXT NOT NULL,
  updated_at INTEGER NOT NULL,
  PRIMARY KEY (user_email, symbol)
);
)SQL",
    // first_quantity: ordered quantity of the first order in a chain of modifies.
    // carries_fills = 1: Toss reports the replaced order's fills again under order_id.
    // The updates make the next sync read the whole history and the account again, because v1 recorded fills without
    // costs that were reported late and could store a non-BROKERAGE account.
    R"SQL(
CREATE TABLE order_replacements (
  user_email TEXT NOT NULL REFERENCES users(email) ON DELETE CASCADE,
  order_id TEXT NOT NULL,
  replaces_order_id TEXT NOT NULL,
  requested_at INTEGER NOT NULL,
  first_quantity REAL NOT NULL,
  carries_fills INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (user_email, order_id)
);
UPDATE settings SET last_sync_at = NULL;
UPDATE credentials SET account_seq = NULL;
)SQL",
    // No table changes. Up to v2 only TQQQ orders were synced, so the next sync has to read the whole history of QQQ and
    // SQQQ. Reading TQQQ's again records nothing twice.
    R"SQL(
UPDATE settings SET last_sync_at = NULL;
)SQL",
};

constexpr int kSchemaVersion = static_cast<int>(sizeof(kMigrations) / sizeof(kMigrations[0]));

int64_t to_micro(double q) { return std::llround(q * 1e6); }

// Row of a SELECT over order_id, client_order_id, symbol, side, order_type, status, price, quantity,
// filled_quantity, average_filled_price, ordered_at.
OrderRecord read_order(const Statement& st) {
    OrderRecord o;
    o.order_id = st.text(0);
    o.client_order_id = st.opt_text(1);
    o.symbol = st.text(2);
    o.side = st.text(3);
    o.order_type = st.text(4);
    o.status = st.text(5);
    o.price = st.opt_real(6);
    o.quantity = st.real(7);
    o.filled_quantity = st.real(8);
    o.average_filled_price = st.opt_real(9);
    o.ordered_at = st.int64(10);
    return o;
}

// A fill this long before the modify was requested cannot belong to the replacement order. The margin covers clock
// skew and Toss's second-precision timestamps.
constexpr int64_t kCarryProofMarginMs = 5000;

// What the fills table already covers of an order's cumulative execution, in the terms Toss reports it.
struct RecordedFills {
    int64_t micro = 0;
    double amount = 0;
    double commission = 0;
    double tax = 0;
};

RecordedFills recorded_fills(Database& db, const std::string& user, const std::string& order_id) {
    RecordedFills r;
    Statement link(db,
                   "SELECT replaces_order_id FROM order_replacements "
                   "WHERE user_email = ? AND order_id = ? AND carries_fills = 1");
    link.bind_all(user, order_id);
    if (link.step()) r = recorded_fills(db, user, link.text(0));
    Statement st(db,
                 "SELECT COALESCE(MAX(cum_quantity_micro), 0), COALESCE(SUM(amount), 0), "
                 "COALESCE(SUM(commission), 0), COALESCE(SUM(tax), 0) "
                 "FROM fills WHERE user_email = ? AND order_id = ?");
    st.bind_all(user, order_id);
    if (st.step()) {
        r.micro = std::max(r.micro, st.int64(0));
        r.amount += st.real(1);
        r.commission += st.real(2);
        r.tax += st.real(3);
    }
    return r;
}

// One modify: `order_id` replaced `replaces`.
struct Replacement {
    std::string order_id;
    std::string replaces;
    int64_t requested_at = 0;
    double first_quantity = 0;
    bool carries_fills = false;
};

// The modifies that led to `order_id`, newest first. Empty when it did not come from a modify.
std::vector<Replacement> replacement_chain(Database& db, const std::string& user, std::string order_id) {
    std::vector<Replacement> chain;
    while (true) {
        Statement st(db,
                     "SELECT replaces_order_id, requested_at, first_quantity, carries_fills FROM order_replacements "
                     "WHERE user_email = ? AND order_id = ?");
        st.bind_all(user, order_id);
        if (!st.step()) return chain;
        chain.push_back({order_id, st.text(0), st.int64(1), st.real(2), st.int64(3) != 0});
        order_id = chain.back().replaces;
    }
}

// Takes out of the fills recorded for `order_id` what is also recorded for the order it replaced: everything up to
// the cumulative quantity `up_to`, worth `repeated`.
void drop_repeated_fills(Database& db, const std::string& user, const std::string& order_id, int64_t up_to,
                         const RecordedFills& repeated) {
    int64_t first_kept = 0;
    RecordedFills sum;  // through the first fill that reaches beyond up_to
    {
        Statement st(db,
                     "SELECT id, cum_quantity_micro, amount, commission, tax FROM fills "
                     "WHERE user_email = ? AND order_id = ? ORDER BY cum_quantity_micro");
        st.bind_all(user, order_id);
        while (first_kept == 0 && st.step()) {
            sum.micro = st.int64(1);
            sum.amount += st.real(2);
            sum.commission += st.real(3);
            sum.tax += st.real(4);
            if (sum.micro > up_to) first_kept = st.int64(0);
        }
    }
    Statement(db, "DELETE FROM fills WHERE user_email = ? AND order_id = ? AND cum_quantity_micro <= ?")
        .bind_all(user, order_id, up_to)
        .run();
    if (first_kept == 0) return;
    const double quantity = static_cast<double>(sum.micro - up_to) / 1e6;
    const double amount = std::max(0.0, sum.amount - repeated.amount);
    Statement(db,
              "UPDATE fills SET quantity = ?, amount = ?, price = ?, commission = ?, tax = ? "
              "WHERE user_email = ? AND id = ?")
        .bind_all(quantity, amount, amount / quantity, std::max(0.0, sum.commission - repeated.commission),
                  std::max(0.0, sum.tax - repeated.tax), user, first_kept)
        .run();
}

// Toss does not document whether an order created by a modify repeats the replaced order's fills. Decides it only on
// proof, and then takes out what was recorded twice. Either is a proof:
// - with the fills of one earlier order the total exceeds what the first order was for. A US modify cannot change the
//   quantity, so a chain never fills more than that: every modify since that earlier order repeats fills;
// - the reported fills are as many as the replaced order's and happened before this modify was requested.
// A proof says nothing about the modifies before it. The record of a refused modify may show the fills of an order
// that itself repeats none, and taking those away would lose real fills. Returns true when `snap` may repeat fills
// but that is not proven.
bool resolve_carried_fills(Database& db, const std::string& user, const FillSnapshot& snap, int64_t cum_micro) {
    const std::vector<Replacement> chain = replacement_chain(db, user, snap.order_id);
    bool possible = false;
    std::size_t proven = 0;  // how many of the newest modifies
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const int64_t earlier = recorded_fills(db, user, chain[i].replaces).micro;
        if (earlier == 0 || cum_micro < earlier) continue;
        possible = true;
        const bool exceeds =
            chain[i].first_quantity > 0 && earlier + cum_micro > to_micro(chain[i].first_quantity);
        const bool predates = i == 0 && cum_micro == earlier && snap.filled_at_exact &&
                              snap.filled_at < chain[i].requested_at - kCarryProofMarginMs;
        if (exceeds || predates) proven = i + 1;
    }
    for (std::size_t i = proven; i-- > 0;) {  // oldest first: each builds on the one before
        const Replacement& r = chain[i];
        if (r.carries_fills) continue;
        const RecordedFills original = recorded_fills(db, user, r.replaces);
        drop_repeated_fills(db, user, r.order_id, original.micro, original);
        Statement(db, "UPDATE order_replacements SET carries_fills = 1 WHERE user_email = ? AND order_id = ?")
            .bind_all(user, r.order_id)
            .run();
        log_info("order " + r.order_id + " repeats the fills of " + r.replaces + "; counted once");
    }
    return possible && proven == 0 && !chain.front().carries_fills;
}

// Applies what a snapshot with an already recorded quantity knows better: the exact amount and costs that Toss
// reports only after the fill.
void correct_fills(Database& db, const std::string& user, const FillSnapshot& snap, const RecordedFills& seen) {
    // A missing or zero cost is a placeholder, not a refund. Only REST may lower a cost: WS frames can arrive late.
    const auto cost_delta = [&snap](const std::optional<double>& reported, double recorded) {
        if (!reported || *reported <= 0) return 0.0;
        const double delta = *reported - recorded;
        return delta > 0 || snap.source == "rest" ? delta : 0.0;
    };
    const double amount_delta = snap.amount_exact ? snap.cum_amount - seen.amount : 0.0;
    const double commission_delta = cost_delta(snap.cum_commission, seen.commission);
    const double tax_delta = cost_delta(snap.cum_tax, seen.tax);
    constexpr double kEps = 1e-9;
    if (std::fabs(amount_delta) < kEps && std::fabs(commission_delta) < kEps && std::fabs(tax_delta) < kEps) return;

    std::vector<FillRecord> rows;  // newest first
    {
        Statement st(db,
                     "SELECT id, quantity, amount, commission, tax FROM fills WHERE user_email = ? AND order_id = ? "
                     "ORDER BY cum_quantity_micro DESC");
        st.bind_all(user, snap.order_id);
        while (st.step()) {
            FillRecord& f = rows.emplace_back();
            f.id = st.int64(0);
            f.quantity = st.real(1);
            f.amount = st.real(2);
            f.commission = st.real(3);
            f.tax = st.real(4);
        }
    }
    // The newest fill takes the difference; a decrease larger than its share continues into older ones.
    const auto spread = [&rows](double FillRecord::*field, double delta) {
        for (FillRecord& f : rows) {
            const double next = std::max(0.0, f.*field + delta);
            delta -= next - f.*field;
            f.*field = next;
        }
    };
    spread(&FillRecord::amount, amount_delta);
    spread(&FillRecord::commission, commission_delta);
    spread(&FillRecord::tax, tax_delta);
    for (const FillRecord& f : rows) {
        Statement(db, "UPDATE fills SET amount = ?, price = ?, commission = ?, tax = ? WHERE user_email = ? AND id = ?")
            .bind_all(f.amount, f.amount / f.quantity, f.commission, f.tax, user, f.id)
            .run();
    }
}

}  // namespace

Store::Store(const std::string& path) : db_(path) {
    db_.exec("PRAGMA journal_mode=WAL");
    db_.exec("PRAGMA synchronous=NORMAL");
    db_.exec("PRAGMA foreign_keys=ON");
    migrate();
}

void Store::migrate() {
    std::lock_guard<std::mutex> lock(mu_);
    int version = 0;
    {
        Statement st(db_, "PRAGMA user_version");
        if (st.step()) version = static_cast<int>(st.int64(0));
    }
    if (version > kSchemaVersion) {
        throw DbError("database schema is newer than this server (" + std::to_string(version) + ")");
    }
    for (int v = version; v < kSchemaVersion; ++v) {
        Transaction tx(db_);
        db_.exec(kMigrations[v]);
        db_.exec("PRAGMA user_version = " + std::to_string(v + 1));
        tx.commit();
    }
}

int Store::schema_version() {
    std::lock_guard<std::mutex> lock(mu_);
    Statement st(db_, "PRAGMA user_version");
    return st.step() ? static_cast<int>(st.int64(0)) : 0;
}

void Store::ensure_user(const std::string& email, int64_t now) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_, "INSERT OR IGNORE INTO users(email, created_at) VALUES (?, ?)").bind_all(email, now).run();
    Statement(db_, "INSERT OR IGNORE INTO settings(user_email) VALUES (?)").bind_all(email).run();
}

Settings Store::settings(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement st(db_,
                 "SELECT confirm_orders, telegram_chat_id, kill_switch, kill_switch_at, last_sync_at, ui_json "
                 "FROM settings WHERE user_email = ?");
    st.bind_all(user);
    Settings s;
    if (st.step()) {
        s.confirm_orders = st.int64(0) != 0;
        s.telegram_chat_id = st.opt_text(1);
        s.kill_switch = st.int64(2) != 0;
        s.kill_switch_at = st.opt_int64(3);
        s.last_sync_at = st.opt_int64(4);
        s.ui_json = st.text(5);
    }
    return s;
}

void Store::update_settings(const std::string& user, std::optional<bool> confirm_orders,
                            std::optional<std::optional<std::string>> telegram_chat_id,
                            std::optional<std::string> ui_json) {
    std::lock_guard<std::mutex> lock(mu_);
    Transaction tx(db_);
    Statement(db_, "INSERT OR IGNORE INTO settings(user_email) VALUES (?)").bind_all(user).run();
    if (confirm_orders) {
        Statement(db_, "UPDATE settings SET confirm_orders = ? WHERE user_email = ?")
            .bind_all(*confirm_orders, user)
            .run();
    }
    if (telegram_chat_id) {
        Statement(db_, "UPDATE settings SET telegram_chat_id = ? WHERE user_email = ?")
            .bind_all(*telegram_chat_id, user)
            .run();
    }
    if (ui_json) {
        Statement(db_, "UPDATE settings SET ui_json = ? WHERE user_email = ?").bind_all(*ui_json, user).run();
    }
    tx.commit();
}

void Store::set_kill_switch(const std::string& user, bool active, int64_t now) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_, "UPDATE settings SET kill_switch = ?, kill_switch_at = ? WHERE user_email = ?")
        .bind_all(active, active ? std::optional<int64_t>(now) : std::nullopt, user)
        .run();
}

void Store::set_last_sync(const std::string& user, int64_t ts) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_, "UPDATE settings SET last_sync_at = ? WHERE user_email = ?").bind_all(ts, user).run();
}

std::optional<CredentialRecord> Store::credentials(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement st(db_,
                 "SELECT client_id, client_secret_enc, account_seq, access_token_enc, token_expires_at, updated_at "
                 "FROM credentials WHERE user_email = ?");
    st.bind_all(user);
    if (!st.step()) return std::nullopt;
    CredentialRecord c;
    c.client_id = st.text(0);
    c.client_secret_enc = st.text(1);
    c.account_seq = st.opt_int64(2);
    c.access_token_enc = st.opt_text(3);
    c.token_expires_at = st.opt_int64(4);
    c.updated_at = st.int64(5);
    return c;
}

void Store::save_credentials(const std::string& user, const std::string& client_id, const std::string& secret_enc,
                             int64_t now) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_,
              "INSERT INTO credentials(user_email, client_id, client_secret_enc, updated_at) VALUES (?, ?, ?, ?) "
              "ON CONFLICT(user_email) DO UPDATE SET client_id = excluded.client_id, "
              "client_secret_enc = excluded.client_secret_enc, account_seq = NULL, access_token_enc = NULL, "
              "token_expires_at = NULL, updated_at = excluded.updated_at")
        .bind_all(user, client_id, secret_enc, now)
        .run();
}

void Store::delete_credentials(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_, "DELETE FROM credentials WHERE user_email = ?").bind_all(user).run();
}

bool Store::save_token(const std::string& user, const std::string& secret_enc, const std::string& token_enc,
                       int64_t expires_at) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_,
              "UPDATE credentials SET access_token_enc = ?, token_expires_at = ? "
              "WHERE user_email = ? AND client_secret_enc = ?")
        .bind_all(token_enc, expires_at, user, secret_enc)
        .run();
    return sqlite3_changes(db_.handle()) > 0;
}

bool Store::save_account_seq(const std::string& user, const std::string& secret_enc, int64_t account_seq) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_, "UPDATE credentials SET account_seq = ? WHERE user_email = ? AND client_secret_enc = ?")
        .bind_all(account_seq, user, secret_enc)
        .run();
    return sqlite3_changes(db_.handle()) > 0;
}

std::vector<std::string> Store::users_with_credentials() {
    std::lock_guard<std::mutex> lock(mu_);
    Statement st(db_, "SELECT user_email FROM credentials ORDER BY user_email");
    std::vector<std::string> out;
    while (st.step()) out.push_back(st.text(0));
    return out;
}

void Store::upsert_order(const std::string& user, const OrderRecord& o, int64_t now) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_,
              "INSERT INTO orders(user_email, order_id, client_order_id, symbol, side, order_type, status, price, "
              "quantity, filled_quantity, average_filled_price, ordered_at, updated_at) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
              "ON CONFLICT(user_email, order_id) DO UPDATE SET "
              "client_order_id = COALESCE(excluded.client_order_id, orders.client_order_id), "
              "status = excluded.status, price = excluded.price, quantity = excluded.quantity, "
              "filled_quantity = MAX(orders.filled_quantity, excluded.filled_quantity), "
              "average_filled_price = COALESCE(excluded.average_filled_price, orders.average_filled_price), "
              "updated_at = excluded.updated_at")
        .bind_all(user, o.order_id, o.client_order_id, o.symbol, o.side, o.order_type, o.status, o.price, o.quantity,
                  o.filled_quantity, o.average_filled_price, o.ordered_at, now)
        .run();
}

void Store::record_accepted_order(const std::string& user, const OrderRecord& o, int64_t now) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_,
              "INSERT INTO orders(user_email, order_id, client_order_id, symbol, side, order_type, status, price, "
              "quantity, ordered_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
              "ON CONFLICT(user_email, order_id) DO UPDATE SET "
              "client_order_id = COALESCE(orders.client_order_id, excluded.client_order_id)")
        .bind_all(user, o.order_id, o.client_order_id, o.symbol, o.side, o.order_type, o.status, o.price, o.quantity,
                  o.ordered_at, now)
        .run();
}

void Store::record_replacement(const std::string& user, const std::string& order_id,
                               const std::string& replaces_order_id, int64_t requested_at, double quantity) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_,
              "INSERT OR IGNORE INTO order_replacements(user_email, order_id, replaces_order_id, requested_at, "
              "first_quantity) VALUES (?1, ?2, ?3, ?4, COALESCE("
              "(SELECT first_quantity FROM order_replacements WHERE user_email = ?1 AND order_id = ?3), ?5))")
        .bind_all(user, order_id, replaces_order_id, requested_at, quantity)
        .run();
}

std::vector<OrderRecord> Store::open_orders(const std::string& user, const std::string& symbol, int64_t since) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement st(db_,
                 "SELECT order_id, client_order_id, symbol, side, order_type, status, price, quantity, "
                 "filled_quantity, average_filled_price, ordered_at FROM orders "
                 "WHERE user_email = ? AND symbol = ? AND ordered_at >= ? "
                 "AND status IN ('PENDING', 'PARTIAL_FILLED', 'PENDING_CANCEL', 'PENDING_REPLACE') "
                 "ORDER BY ordered_at, order_id");
    st.bind_all(user, symbol, since);
    std::vector<OrderRecord> out;
    while (st.step()) out.push_back(read_order(st));
    return out;
}

std::optional<OrderRecord> Store::order(const std::string& user, const std::string& order_id) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement st(db_,
                 "SELECT order_id, client_order_id, symbol, side, order_type, status, price, quantity, "
                 "filled_quantity, average_filled_price, ordered_at FROM orders WHERE user_email = ? AND order_id = ?");
    st.bind_all(user, order_id);
    if (!st.step()) return std::nullopt;
    return read_order(st);
}

std::optional<FillRecord> Store::record_fill_snapshot(const std::string& user, const FillSnapshot& snap) {
    std::lock_guard<std::mutex> lock(mu_);
    Transaction tx(db_);
    const int64_t cum_micro = to_micro(snap.cum_quantity);
    const bool maybe_repeated = resolve_carried_fills(db_, user, snap, cum_micro);
    const RecordedFills seen = recorded_fills(db_, user, snap.order_id);
    if (cum_micro < seen.micro) {  // stale snapshot
        tx.commit();
        return std::nullopt;
    }
    std::optional<FillRecord> added;
    if (cum_micro == seen.micro) {
        correct_fills(db_, user, snap, seen);
    } else {
        FillRecord& f = added.emplace();
        f.order_id = snap.order_id;
        f.symbol = snap.symbol;
        f.side = snap.side;
        f.quantity = static_cast<double>(cum_micro - seen.micro) / 1e6;
        f.amount = std::max(0.0, snap.cum_amount - seen.amount);
        f.price = f.amount / f.quantity;
        f.commission = std::max(0.0, snap.cum_commission.value_or(0) - seen.commission);
        f.tax = std::max(0.0, snap.cum_tax.value_or(0) - seen.tax);
        f.filled_at = snap.filled_at;
        Statement(db_,
                  "INSERT INTO fills(user_email, order_id, symbol, side, cum_quantity_micro, quantity, amount, price, "
                  "commission, tax, filled_at, source) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)")
            .bind_all(user, f.order_id, f.symbol, f.side, cum_micro, f.quantity, f.amount, f.price, f.commission,
                      f.tax, f.filled_at, snap.source)
            .run();
        f.id = sqlite3_last_insert_rowid(db_.handle());
        {
            // A replacement known to repeat this order's fills has already counted this one.
            Statement st(db_,
                         "SELECT order_id FROM order_replacements "
                         "WHERE user_email = ? AND replaces_order_id = ? AND carries_fills = 1");
            st.bind_all(user, snap.order_id);
            if (st.step()) {
                drop_repeated_fills(db_, user, st.text(0), cum_micro, {cum_micro, f.amount, f.commission, f.tax});
            }
        }
        if (maybe_repeated) {
            log_warn("order " + snap.order_id + " replaced a partly filled order and reports " +
                     std::to_string(snap.cum_quantity) +
                     " filled; recorded as new, but Toss may be repeating the replaced order's fills "
                     "(docs/UNVERIFIED.md)");
        }
    }
    if (snap.filled_at_exact) {
        // Arrival times are later than Toss's; mixing the two would replay a quick round trip in the wrong order.
        // No fill of the order is later than its last one.
        Statement(db_,
                  "UPDATE fills SET filled_at = ? WHERE user_email = ? AND order_id = ? "
                  "AND (cum_quantity_micro = ? OR filled_at > ?)")
            .bind_all(snap.filled_at, user, snap.order_id, cum_micro, snap.filled_at)
            .run();
    }
    tx.commit();
    return added;
}

std::vector<FillRecord> Store::fills(const std::string& user, const std::string& symbol) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement st(db_,
                 "SELECT id, order_id, symbol, side, quantity, price, amount, commission, tax, filled_at "
                 "FROM fills WHERE user_email = ? AND symbol = ? ORDER BY filled_at, id");
    st.bind_all(user, symbol);
    std::vector<FillRecord> out;
    while (st.step()) {
        FillRecord f;
        f.id = st.int64(0);
        f.order_id = st.text(1);
        f.symbol = st.text(2);
        f.side = st.text(3);
        f.quantity = st.real(4);
        f.price = st.real(5);
        f.amount = st.real(6);
        f.commission = st.real(7);
        f.tax = st.real(8);
        f.filled_at = st.int64(9);
        out.push_back(std::move(f));
    }
    return out;
}

std::optional<DrawingRecord> Store::drawings(const std::string& user, const std::string& symbol) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement st(db_, "SELECT data, updated_at FROM drawings WHERE user_email = ? AND symbol = ?");
    st.bind_all(user, symbol);
    if (!st.step()) return std::nullopt;
    return DrawingRecord{st.text(0), st.int64(1)};
}

void Store::save_drawings(const std::string& user, const std::string& symbol, const std::string& data,
                          int64_t now) {
    std::lock_guard<std::mutex> lock(mu_);
    Statement(db_,
              "INSERT INTO drawings(user_email, symbol, data, updated_at) VALUES (?, ?, ?, ?) "
              "ON CONFLICT(user_email, symbol) DO UPDATE SET data = excluded.data, updated_at = excluded.updated_at")
        .bind_all(user, symbol, data, now)
        .run();
}

}  // namespace tqtr
