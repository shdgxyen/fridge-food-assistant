#include "fridge_core.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace fridge {
namespace {

bool IsLeapYear(int year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }

bool ParseDate(const std::string& value, int* year, int* month, int* day) {
    if (value.size() != 10 || value[4] != '-' || value[7] != '-') {
        return false;
    }
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (i != 4 && i != 7 && (value[i] < '0' || value[i] > '9')) {
            return false;
        }
    }
    *year =
        (value[0] - '0') * 1000 + (value[1] - '0') * 100 + (value[2] - '0') * 10 + (value[3] - '0');
    *month = (value[5] - '0') * 10 + (value[6] - '0');
    *day = (value[8] - '0') * 10 + (value[9] - '0');
    if (*year < 1900 || *year > 2200 || *month < 1 || *month > 12) {
        return false;
    }
    constexpr int kDaysInMonth[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int max_day = kDaysInMonth[*month - 1];
    if (*month == 2 && IsLeapYear(*year)) {
        ++max_day;
    }
    return *day >= 1 && *day <= max_day;
}

int SerialDay(int year, int month, int day) {
    constexpr int kBeforeMonth[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    const int previous_year = year - 1;
    return previous_year * 365 + previous_year / 4 - previous_year / 100 + previous_year / 400 +
           kBeforeMonth[month - 1] + day + ((month > 2 && IsLeapYear(year)) ? 1 : 0);
}

bool IsUnicodeSpace(std::uint32_t codepoint) {
    return codepoint == 0x20 || codepoint == 0xa0 || codepoint == 0x1680 ||
           (codepoint >= 0x2000 && codepoint <= 0x200a) || codepoint == 0x2028 ||
           codepoint == 0x2029 || codepoint == 0x202f || codepoint == 0x205f || codepoint == 0x3000;
}

// Reject truncated/overlong UTF-8, surrogate code points, control characters,
// and whitespace-only labels before they can be persisted or sent to a UI.
bool IsValidName(const std::string& name) {
    if (name.empty() || name.size() > kMaxNameBytes) {
        return false;
    }
    bool has_non_space = false;
    for (std::size_t offset = 0; offset < name.size();) {
        const auto first = static_cast<unsigned char>(name[offset]);
        std::uint32_t codepoint = 0;
        std::size_t count = 0;
        std::uint32_t minimum = 0;
        if (first <= 0x7f) {
            codepoint = first;
            count = 1;
        } else if (first >= 0xc2 && first <= 0xdf) {
            codepoint = first & 0x1f;
            count = 2;
            minimum = 0x80;
        } else if (first >= 0xe0 && first <= 0xef) {
            codepoint = first & 0x0f;
            count = 3;
            minimum = 0x800;
        } else if (first >= 0xf0 && first <= 0xf4) {
            codepoint = first & 0x07;
            count = 4;
            minimum = 0x10000;
        } else {
            return false;
        }
        if (offset + count > name.size()) {
            return false;
        }
        for (std::size_t i = 1; i < count; ++i) {
            const auto next = static_cast<unsigned char>(name[offset + i]);
            if ((next & 0xc0) != 0x80) {
                return false;
            }
            codepoint = (codepoint << 6) | (next & 0x3f);
        }
        if (codepoint < minimum || codepoint > 0x10ffff ||
            (codepoint >= 0xd800 && codepoint <= 0xdfff) || codepoint < 0x20 ||
            (codepoint >= 0x7f && codepoint <= 0x9f)) {
            return false;
        }
        if (!IsUnicodeSpace(codepoint)) {
            has_non_space = true;
        }
        offset += count;
    }
    return has_non_space;
}

std::string ValidateItem(const FoodItem& item, bool allow_draft_id) {
    if ((!allow_draft_id && item.id == 0) || item.id == std::numeric_limits<std::uint32_t>::max()) {
        return "食物编号无效";
    }
    if (!IsValidName(item.name)) {
        return "食物名称须为有效 UTF-8，非空且不超过 96 字节，不含控制字符";
    }
    if (item.quantity < 1 || item.quantity > kMaxQuantity) {
        return "数量须在 1 到 999 之间";
    }
    if (!IsValidDate(item.expires_on)) {
        return "到期日期须为有效 YYYY-MM-DD 日期（1900 至 2200 年）";
    }
    const std::string* optional_dates[] = {&item.produced_on, &item.stored_on, &item.opened_on,
                                           &item.opened_expires_on};
    for (const auto* value : optional_dates) {
        if (!value->empty() && !IsValidDate(*value)) {
            return "可选日期须为空或有效 YYYY-MM-DD 日期（1900 至 2200 年）";
        }
    }
    if (!item.produced_on.empty()) {
        if (item.produced_on > item.expires_on ||
            (!item.stored_on.empty() && item.produced_on > item.stored_on) ||
            (!item.opened_on.empty() && item.produced_on > item.opened_on)) {
            return "生产日期不能晚于到期、存入或开封日期";
        }
    }
    if (!item.opened_expires_on.empty()) {
        if (item.opened_on.empty()) {
            return "填写开封后期限时必须提供开封日期";
        }
        if (item.opened_expires_on < item.opened_on) {
            return "开封后期限不能早于开封日期";
        }
    }
    return "";
}

bool EqualItem(const FoodItem& lhs, const FoodItem& rhs) {
    return lhs.id == rhs.id && lhs.name == rhs.name && lhs.quantity == rhs.quantity &&
           lhs.expires_on == rhs.expires_on && lhs.produced_on == rhs.produced_on &&
           lhs.stored_on == rhs.stored_on && lhs.opened_on == rhs.opened_on &&
           lhs.opened_expires_on == rhs.opened_expires_on;
}

MutationResult Failure(ErrorCode code, const std::string& error) {
    MutationResult result;
    result.code = code;
    result.error = error;
    return result;
}

MutationResult Success(const Inventory& inventory, std::uint32_t id) {
    MutationResult result;
    result.candidate = inventory;
    result.affected_id = id;
    return result;
}

}  // namespace

const char* ErrorCodeName(ErrorCode code) {
    switch (code) {
        case ErrorCode::kOk:
            return "ok";
        case ErrorCode::kInvalidArgument:
            return "invalid_argument";
        case ErrorCode::kNotFound:
            return "not_found";
        case ErrorCode::kInsufficientQuantity:
            return "insufficient_quantity";
        case ErrorCode::kCapacityExceeded:
            return "capacity_exceeded";
        case ErrorCode::kInvalidSnapshot:
            return "invalid_snapshot";
        case ErrorCode::kIdExhausted:
            return "id_exhausted";
        case ErrorCode::kRevisionExhausted:
            return "revision_exhausted";
        case ErrorCode::kAlreadyOpened:
            return "already_opened";
    }
    return "unknown_error";
}

bool IsValidDate(const std::string& date) {
    int year = 0, month = 0, day = 0;
    return ParseDate(date, &year, &month, &day);
}

std::optional<int> DaysBetween(const std::string& from, const std::string& to) {
    int from_year = 0, from_month = 0, from_day = 0;
    int to_year = 0, to_month = 0, to_day = 0;
    if (!ParseDate(from, &from_year, &from_month, &from_day) ||
        !ParseDate(to, &to_year, &to_month, &to_day)) {
        return std::nullopt;
    }
    return SerialDay(to_year, to_month, to_day) - SerialDay(from_year, from_month, from_day);
}

const char* StockStatusName(StockStatus status) {
    switch (status) {
        case StockStatus::kUnknownTime:
            return "unknown_time";
        case StockStatus::kExpired:
            return "expired";
        case StockStatus::kDueToday:
            return "due_today";
        case StockStatus::kDueSoon:
            return "due_soon";
        case StockStatus::kInDate:
            return "in_date";
    }
    return "unknown_time";
}

DateStatus Evaluate(const FoodItem& item, const std::string& today, int soon_days) {
    DateStatus result;
    result.opened_deadline_unknown = !item.opened_on.empty() && item.opened_expires_on.empty();
    if (!IsValidDate(item.expires_on)) {
        return result;
    }
    result.effective_expires_on = item.expires_on;
    if (!item.opened_on.empty() && IsValidDate(item.opened_expires_on) &&
        item.opened_expires_on < result.effective_expires_on) {
        result.effective_expires_on = item.opened_expires_on;
    }
    result.days_remaining = DaysBetween(today, result.effective_expires_on);
    if (!result.days_remaining.has_value()) {
        return result;
    }
    const int days = *result.days_remaining;
    if (days < 0) {
        result.status = StockStatus::kExpired;
    } else if (days == 0) {
        result.status = StockStatus::kDueToday;
    } else if (days <= std::max(0, soon_days)) {
        result.status = StockStatus::kDueSoon;
    } else {
        result.status = StockStatus::kInDate;
    }
    return result;
}

MutationResult Inventory::Restore(const Snapshot& snapshot) {
    if (snapshot.schema_version != kSnapshotSchemaVersion) {
        return Failure(ErrorCode::kInvalidSnapshot, "账本数据版本不受支持");
    }
    if (snapshot.items.size() > kMaxBatches || snapshot.next_id == 0) {
        return Failure(ErrorCode::kInvalidSnapshot, "账本条数或下一编号无效");
    }
    std::vector<std::uint32_t> ids;
    ids.reserve(snapshot.items.size());
    for (const auto& item : snapshot.items) {
        const auto validation_error = ValidateItem(item, false);
        if (!validation_error.empty()) {
            return Failure(ErrorCode::kInvalidSnapshot, validation_error);
        }
        if (item.id >= snapshot.next_id) {
            return Failure(ErrorCode::kInvalidSnapshot, "下一编号必须大于所有已有编号");
        }
        ids.push_back(item.id);
    }
    std::sort(ids.begin(), ids.end());
    if (std::adjacent_find(ids.begin(), ids.end()) != ids.end()) {
        return Failure(ErrorCode::kInvalidSnapshot, "账本包含重复食物编号");
    }
    MutationResult result;
    result.candidate.items_ = snapshot.items;
    result.candidate.next_id_ = snapshot.next_id;
    result.candidate.revision_ = snapshot.revision;
    return result;
}

Snapshot Inventory::Export() const {
    Snapshot snapshot;
    snapshot.next_id = next_id_;
    snapshot.revision = revision_;
    snapshot.items = items_;
    return snapshot;
}

const FoodItem* Inventory::FindById(std::uint32_t id) const {
    const auto found = std::find_if(items_.begin(), items_.end(),
                                    [id](const FoodItem& item) { return item.id == id; });
    return found == items_.end() ? nullptr : &*found;
}

std::vector<FoodItem> Inventory::FindByName(const std::string& name) const {
    std::vector<FoodItem> matches;
    for (const auto& item : items_) {
        if (item.name == name) {
            matches.push_back(item);
        }
    }
    return matches;
}

MutationResult Inventory::PrepareAdd(const FoodItem& draft) const {
    if (draft.id != 0) {
        return Failure(ErrorCode::kInvalidArgument, "新记录的编号必须为 0，由账本分配");
    }
    const auto validation_error = ValidateItem(draft, true);
    if (!validation_error.empty()) {
        return Failure(ErrorCode::kInvalidArgument, validation_error);
    }
    if (items_.size() >= kMaxBatches) {
        return Failure(ErrorCode::kCapacityExceeded, "最多保存 100 批食物，请先整理已用完记录");
    }
    if (next_id_ == std::numeric_limits<std::uint32_t>::max()) {
        return Failure(ErrorCode::kIdExhausted, "食物编号已用尽");
    }
    if (revision_ == std::numeric_limits<std::uint64_t>::max()) {
        return Failure(ErrorCode::kRevisionExhausted, "账本修订编号已用尽");
    }
    auto result = Success(*this, next_id_);
    FoodItem item = draft;
    item.id = next_id_;
    result.candidate.items_.push_back(std::move(item));
    ++result.candidate.next_id_;
    ++result.candidate.revision_;
    return result;
}

MutationResult Inventory::PrepareUpdate(std::uint32_t id, const FoodItem& replacement) const {
    if (id == 0 || replacement.id != id) {
        return Failure(ErrorCode::kInvalidArgument, "更正记录的编号必须与目标编号一致");
    }
    const auto* current = FindById(id);
    if (current == nullptr) {
        return Failure(ErrorCode::kNotFound, "没有找到该编号的食物");
    }
    const auto validation_error = ValidateItem(replacement, false);
    if (!validation_error.empty()) {
        return Failure(ErrorCode::kInvalidArgument, validation_error);
    }
    if (EqualItem(*current, replacement)) {
        return Success(*this, id);
    }
    if (revision_ == std::numeric_limits<std::uint64_t>::max()) {
        return Failure(ErrorCode::kRevisionExhausted, "账本修订编号已用尽");
    }
    auto result = Success(*this, id);
    for (auto& item : result.candidate.items_) {
        if (item.id == id) {
            item = replacement;
            break;
        }
    }
    ++result.candidate.revision_;
    return result;
}

MutationResult Inventory::PrepareConsume(std::uint32_t id, int quantity) const {
    if (quantity < 1 || quantity > kMaxQuantity) {
        return Failure(ErrorCode::kInvalidArgument, "用完数量须在 1 到 999 之间");
    }
    const auto* current = FindById(id);
    if (current == nullptr) {
        return Failure(ErrorCode::kNotFound, "没有找到该编号的食物");
    }
    if (quantity > current->quantity) {
        return Failure(ErrorCode::kInsufficientQuantity, "用完数量超过这批食物的现有数量");
    }
    if (quantity == current->quantity) {
        return PrepareRemove(id);
    }
    auto replacement = *current;
    replacement.quantity -= quantity;
    return PrepareUpdate(id, replacement);
}

MutationResult Inventory::PrepareRemove(std::uint32_t id) const {
    if (FindById(id) == nullptr) {
        return Failure(ErrorCode::kNotFound, "没有找到该编号的食物");
    }
    if (revision_ == std::numeric_limits<std::uint64_t>::max()) {
        return Failure(ErrorCode::kRevisionExhausted, "账本修订编号已用尽");
    }
    auto result = Success(*this, id);
    auto& items = result.candidate.items_;
    items.erase(std::remove_if(items.begin(), items.end(),
                               [id](const FoodItem& item) { return item.id == id; }),
                items.end());
    ++result.candidate.revision_;
    return result;
}

MutationResult Inventory::PrepareOpen(std::uint32_t id, const std::string& opened_on,
                                      const std::string& opened_expires_on, int quantity) const {
    if (!IsValidDate(opened_on)) {
        return Failure(ErrorCode::kInvalidArgument, "开封日期须为有效 YYYY-MM-DD 日期");
    }
    const auto* current = FindById(id);
    if (current == nullptr) {
        return Failure(ErrorCode::kNotFound, "没有找到该编号的食物");
    }
    if (quantity < 1 || quantity > kMaxQuantity) {
        return Failure(ErrorCode::kInvalidArgument, "开封数量须在 1 到 999 之间");
    }
    if (quantity > current->quantity) {
        return Failure(ErrorCode::kInsufficientQuantity, "开封数量超过这批食物的现有数量");
    }
    if (!current->opened_on.empty()) {
        if (current->opened_on == opened_on && current->opened_expires_on == opened_expires_on) {
            return Success(*this, id);
        }
        return Failure(ErrorCode::kAlreadyOpened, "这批食物已记录开封信息，修改时请明确更正记录");
    }
    auto replacement = *current;
    replacement.opened_on = opened_on;
    replacement.opened_expires_on = opened_expires_on;
    if (quantity == current->quantity) {
        return PrepareUpdate(id, replacement);
    }
    // A partial opening changes the remainder and creates a new batch as one
    // logical mutation. The adapter persists this single candidate atomically.
    replacement.id = 0;
    replacement.quantity = quantity;
    auto result = PrepareAdd(replacement);
    if (!result.ok()) {
        return result;
    }
    for (auto& item : result.candidate.items_) {
        if (item.id == id) {
            item.quantity -= quantity;
            break;
        }
    }
    return result;
}

}  // namespace fridge
