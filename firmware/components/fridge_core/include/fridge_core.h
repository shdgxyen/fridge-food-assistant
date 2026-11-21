#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Platform-independent inventory rules. No clock, flash, network, or ESP-IDF
// dependencies: the device adapter owns time synchronization and persistence.
namespace fridge {

constexpr std::size_t kMaxBatches = 100;
constexpr std::size_t kMaxNameBytes = 96;
constexpr int kMaxQuantity = 999;
constexpr std::uint32_t kSnapshotSchemaVersion = 1;

struct FoodItem {
    std::uint32_t id = 0;
    std::string name;
    int quantity = 1;
    std::string expires_on;   // Required, YYYY-MM-DD, last labelled day.
    std::string produced_on;  // Empty means not supplied.
    std::string stored_on;
    std::string opened_on;
    std::string opened_expires_on;  // Empty never means safe indefinitely.
};

struct Snapshot {
    std::uint32_t schema_version = kSnapshotSchemaVersion;
    std::uint32_t next_id = 1;
    std::uint64_t revision = 0;
    std::vector<FoodItem> items;
};

enum class ErrorCode {
    kOk,
    kInvalidArgument,
    kNotFound,
    kInsufficientQuantity,
    kCapacityExceeded,
    kInvalidSnapshot,
    kIdExhausted,
    kRevisionExhausted,
    kAlreadyOpened,
};

const char* ErrorCodeName(ErrorCode code);

// Strict Gregorian dates in the supported interval 1900-01-01..2200-12-31.
bool IsValidDate(const std::string& date);
// Signed number of calendar days from `from` to `to`; nullopt on invalid input.
std::optional<int> DaysBetween(const std::string& from, const std::string& to);

enum class StockStatus {
    kUnknownTime,
    kExpired,
    kDueToday,
    kDueSoon,
    kInDate,
};

const char* StockStatusName(StockStatus status);

struct DateStatus {
    StockStatus status = StockStatus::kUnknownTime;
    std::optional<int> days_remaining;
    std::string effective_expires_on;
    bool opened_deadline_unknown = false;
};

// `today` must be a trusted local calendar date, or empty if time is unknown.
// The expiry date itself is due_today; expired starts on the following day.
// in_date is a date comparison only, never a food-safety assessment.
DateStatus Evaluate(const FoodItem& item, const std::string& today, int soon_days = 3);

struct MutationResult;

class Inventory {
public:
    Inventory() = default;

    // Validates the complete snapshot before producing a replacement. Failed
    // restores must be treated as an error, not silently as an empty inventory.
    static MutationResult Restore(const Snapshot& snapshot);

    Snapshot Export() const;
    const std::vector<FoodItem>& Items() const { return items_; }
    const FoodItem* FindById(std::uint32_t id) const;
    // Exact UTF-8 name match. Always returns every matching batch.
    std::vector<FoodItem> FindByName(const std::string& name) const;
    std::uint64_t Revision() const { return revision_; }
    std::uint32_t NextId() const { return next_id_; }

    // Every operation is pure with respect to *this. Persist candidate.Export()
    // successfully before replacing live inventory with std::move(candidate).
    // An add draft must have id == 0. Same-name batches are never merged.
    MutationResult PrepareAdd(const FoodItem& draft) const;
    // replacement.id must equal id; use a copy from FindById to retain fields.
    MutationResult PrepareUpdate(std::uint32_t id, const FoodItem& replacement) const;
    // Explicit "used up / removed" action; querying/taking a look never calls it.
    // Consuming the exact remainder removes the batch. Negative/zero rejected.
    MutationResult PrepareConsume(std::uint32_t id, int quantity) const;
    MutationResult PrepareRemove(std::uint32_t id) const;
    // Opening part of a batch splits it: unopened items retain their old id,
    // opened items receive a new id (affected_id). Opening the whole batch
    // retains its id. Opening an already-open batch with identical dates is a
    // no-op; changing its open dates requires explicit PrepareUpdate.
    // Adapter confirmation/revision tokens must prevent replay of split opens.
    MutationResult PrepareOpen(std::uint32_t id, const std::string& opened_on,
                               const std::string& opened_expires_on = "", int quantity = 1) const;

private:
    std::vector<FoodItem> items_;
    std::uint32_t next_id_ = 1;
    std::uint64_t revision_ = 0;
};

struct MutationResult {
    ErrorCode code = ErrorCode::kOk;
    std::string error;
    Inventory candidate;
    std::uint32_t affected_id = 0;

    bool ok() const { return code == ErrorCode::kOk; }
};

}  // namespace fridge
