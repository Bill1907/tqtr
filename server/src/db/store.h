#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "db/sqlite.h"

namespace tqtr {

struct Settings {
    bool confirm_orders = true;
    std::optional<std::string> telegram_chat_id;
    bool kill_switch = false;
    std::optional<int64_t> kill_switch_at;
    std::optional<int64_t> last_sync_at;
    std::string ui_json = "{}";
};

struct CredentialRecord {
    std::string client_id;
    std::string client_secret_enc;
    std::optional<int64_t> account_seq;
    std::optional<std::string> access_token_enc;
    std::optional<int64_t> token_expires_at;
    int64_t updated_at = 0;
};

struct OrderRecord {
    std::string order_id;
    std::optional<std::string> client_order_id;
    std::string symbol;
    std::string side;
    std::string order_type;
    std::string status;
    std::optional<double> price;
    double quantity = 0;
    double filled_quantity = 0;
    std::optional<double> average_filled_price;
    int64_t ordered_at = 0;
};

// Cumulative execution state of one order, as reported by Toss.
struct FillSnapshot {
    std::string order_id;
    std::string symbol;
    std::string side;
    double cum_quantity = 0;
    double cum_amount = 0;
    bool amount_exact = false;              // false: estimated from the average price
    std::optional<double> cum_commission;  // nullopt: not reported (yet)
    std::optional<double> cum_tax;
    int64_t filled_at = 0;
    bool filled_at_exact = false;  // true: Toss's time of the order's last fill; false: when the snapshot arrived
    std::string source;            // "ws" | "rest"
};

struct FillRecord {
    int64_t id = 0;
    std::string order_id;
    std::string symbol;
    std::string side;
    double quantity = 0;
    double price = 0;
    double amount = 0;
    double commission = 0;
    double tax = 0;
    int64_t filled_at = 0;
};

struct DrawingRecord {
    std::string data;
    int64_t updated_at = 0;
};

// All user data access. Every user-data method takes the user's email and every SQL statement
// filters on `user_email = ?`; there is no way to read another user's rows through this API.
class Store {
public:
    explicit Store(const std::string& path);

    int schema_version();

    void ensure_user(const std::string& email, int64_t now);

    Settings settings(const std::string& user);
    void update_settings(const std::string& user, std::optional<bool> confirm_orders,
                         std::optional<std::optional<std::string>> telegram_chat_id,
                         std::optional<std::string> ui_json);
    void set_kill_switch(const std::string& user, bool active, int64_t now);
    void set_last_sync(const std::string& user, int64_t ts);

    std::optional<CredentialRecord> credentials(const std::string& user);
    void save_credentials(const std::string& user, const std::string& client_id, const std::string& secret_enc,
                          int64_t now);
    void delete_credentials(const std::string& user);
    // Both return false and store nothing unless `secret_enc` is still the saved Secret: a token or account obtained
    // with credentials that were replaced meanwhile must not be attached to the new ones.
    bool save_token(const std::string& user, const std::string& secret_enc, const std::string& token_enc,
                    int64_t expires_at);
    bool save_account_seq(const std::string& user, const std::string& secret_enc, int64_t account_seq);
    // Internal: which users need a Toss stream at startup.
    std::vector<std::string> users_with_credentials();

    void upsert_order(const std::string& user, const OrderRecord& order, int64_t now);
    // Records an order Toss just accepted. Keeps the state of a row a faster WS event already created.
    void record_accepted_order(const std::string& user, const OrderRecord& order, int64_t now);
    // Links the order ID a modify returned to the order it replaces, whose quantity before the modify is `quantity`.
    void record_replacement(const std::string& user, const std::string& order_id, const std::string& replaces_order_id,
                            int64_t requested_at, double quantity);
    std::optional<OrderRecord> order(const std::string& user, const std::string& order_id);
    // Orders placed at or after `since` that are open as far as this server knows, oldest first.
    std::vector<OrderRecord> open_orders(const std::string& user, const std::string& symbol, int64_t since);

    // Records the growth of an order's cumulative fill as one fill row and returns it. A snapshot whose quantity is
    // already recorded returns nullopt; it only corrects the recorded amount, costs and fill time.
    std::optional<FillRecord> record_fill_snapshot(const std::string& user, const FillSnapshot& snap);
    std::vector<FillRecord> fills(const std::string& user, const std::string& symbol);

    std::optional<DrawingRecord> drawings(const std::string& user, const std::string& symbol);
    void save_drawings(const std::string& user, const std::string& symbol, const std::string& data, int64_t now);

private:
    void migrate();

    std::mutex mu_;
    Database db_;
};

}  // namespace tqtr
