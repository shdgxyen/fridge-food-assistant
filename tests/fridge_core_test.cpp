#include "fridge_core.h"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <utility>

namespace {

int checks = 0;

#define CHECK(condition)                                                      \
    do {                                                                      \
        ++checks;                                                             \
        if (!(condition)) {                                                   \
            std::cerr << __FILE__ << ':' << __LINE__ << ": " #condition "\n"; \
            std::exit(1);                                                     \
        }                                                                     \
    } while (false)

fridge::FoodItem Milk(const std::string& expires = "2026-11-25", int quantity = 2) {
    fridge::FoodItem item;
    item.name = "牛奶";
    item.quantity = quantity;
    item.expires_on = expires;
    item.produced_on = "2026-11-18";
    item.stored_on = "2026-11-21";
    return item;
}

void CommitForTest(fridge::Inventory* inventory, fridge::MutationResult result) {
    CHECK(result.ok());
    *inventory = std::move(result.candidate);
}

void TestCalendarBoundaries() {
    for (const auto* valid :
         {"1900-01-01", "2000-02-29", "2024-02-29", "2026-11-21", "2100-02-28", "2200-12-31"}) {
        CHECK(fridge::IsValidDate(valid));
    }
    for (const auto* invalid :
         {"", "2026-2-01", "26-11-21", "2026/11/21", "2026-11-21T00:00:00", "2026-11-21 ",
          "1899-12-31", "2201-01-01", "1900-02-29", "2100-02-29", "2026-02-29", "2026-00-01",
          "2026-13-01", "2026-04-31", "2026-01-00", "2026-01-32", "202x-11-21", "２０２６-11-21"}) {
        CHECK(!fridge::IsValidDate(invalid));
    }
    CHECK(fridge::DaysBetween("1999-12-31", "2000-03-01") == 61);
    CHECK(fridge::DaysBetween("1900-02-28", "1900-03-01") == 1);
    CHECK(fridge::DaysBetween("2000-02-28", "2000-03-01") == 2);
    CHECK(fridge::DaysBetween("2100-02-28", "2100-03-01") == 1);
    CHECK(fridge::DaysBetween("2026-11-21", "2026-11-25") == 4);
    CHECK(fridge::DaysBetween("2026-11-25", "2026-11-21") == -4);
    CHECK(fridge::DaysBetween("2026-11-21", "2026-11-21") == 0);
    CHECK(!fridge::DaysBetween("", "2026-11-21").has_value());
    CHECK(!fridge::DaysBetween("2026-11-21", "2026-02-29").has_value());
}

void TestDateStatusAndUnknownTime() {
    const auto item = Milk();
    CHECK(fridge::Evaluate(item, "2026-11-21").status == fridge::StockStatus::kInDate);
    CHECK(fridge::Evaluate(item, "2026-11-22").status == fridge::StockStatus::kDueSoon);
    CHECK(fridge::Evaluate(item, "2026-11-25").status == fridge::StockStatus::kDueToday);
    CHECK(fridge::Evaluate(item, "2026-11-26").status == fridge::StockStatus::kExpired);
    CHECK(fridge::Evaluate(item, "2026-11-26").days_remaining == -1);
    CHECK(fridge::Evaluate(item, "2026-11-24", 0).status == fridge::StockStatus::kInDate);
    CHECK(fridge::Evaluate(item, "2026-11-24", -10).status == fridge::StockStatus::kInDate);
    CHECK(fridge::Evaluate(item, "2026-11-21", 4).status == fridge::StockStatus::kDueSoon);
    for (const auto* no_time : {"", "1970", "2026-02-29"}) {
        const auto status = fridge::Evaluate(item, no_time);
        CHECK(status.status == fridge::StockStatus::kUnknownTime);
        CHECK(!status.days_remaining.has_value());
        CHECK(status.effective_expires_on == "2026-11-25");
    }
    auto opened = item;
    opened.opened_on = "2026-11-21";
    auto status = fridge::Evaluate(opened, "2026-11-21");
    CHECK(status.opened_deadline_unknown);
    CHECK(status.status == fridge::StockStatus::kInDate);
    // in_date is labelled-date arithmetic; the unknown-open-deadline flag
    // must accompany it and forbids presenting this result as "safe to eat".
    opened.opened_expires_on = "2026-11-23";
    status = fridge::Evaluate(opened, "2026-11-24");
    CHECK(!status.opened_deadline_unknown);
    CHECK(status.effective_expires_on == "2026-11-23");
    CHECK(status.status == fridge::StockStatus::kExpired);
    opened.opened_expires_on = "2026-12-01";
    status = fridge::Evaluate(opened, "2026-11-26");
    CHECK(status.effective_expires_on == "2026-11-25");
    CHECK(status.status == fridge::StockStatus::kExpired);
}

void TestCandidatesAreNotCommittedBeforePersistence() {
    fridge::Inventory live;
    const auto proposed = live.PrepareAdd(Milk());
    CHECK(proposed.ok());
    CHECK(live.Items().empty());
    CHECK(live.Revision() == 0);
    CHECK(live.NextId() == 1);
    CHECK(proposed.candidate.Items().size() == 1);
    CHECK(proposed.affected_id == 1);
    // Simulated failed flash write: discard proposed, leave all live data intact.
    CHECK(live.FindByName("牛奶").empty());
    CommitForTest(&live, live.PrepareAdd(Milk()));
    const auto changed = live.PrepareConsume(1, 1);
    CHECK(changed.ok());
    CHECK(changed.candidate.FindById(1)->quantity == 1);
    CHECK(live.FindById(1)->quantity == 2);
    CHECK(live.Revision() == 1);
    const auto deleted = live.PrepareRemove(1);
    CHECK(deleted.ok());
    CHECK(deleted.candidate.Items().empty());
    CHECK(live.Items().size() == 1);
    auto exported = live.Export();
    exported.items[0].quantity = 99;
    CHECK(live.FindById(1)->quantity == 2);
}

void TestMultipleBatchesAndExplicitConsumption() {
    fridge::Inventory inventory;
    CommitForTest(&inventory, inventory.PrepareAdd(Milk("2026-11-25", 2)));
    CommitForTest(&inventory, inventory.PrepareAdd(Milk("2026-12-02", 3)));
    const auto before_read_revision = inventory.Revision();
    const auto milk = inventory.FindByName("牛奶");
    CHECK(milk.size() == 2);
    CHECK(milk[0].id != milk[1].id);
    CHECK(milk[0].expires_on == "2026-11-25");
    CHECK(milk[1].expires_on == "2026-12-02");
    CHECK(inventory.FindByName("牛").empty());
    CHECK(inventory.FindByName("牛奶 ").empty());
    CHECK(inventory.Revision() == before_read_revision);
    CHECK(inventory.FindById(1)->quantity == 2);
    CHECK(inventory.PrepareConsume(1, 3).code == fridge::ErrorCode::kInsufficientQuantity);
    CHECK(inventory.PrepareConsume(1, 0).code == fridge::ErrorCode::kInvalidArgument);
    CHECK(inventory.PrepareConsume(1, -1).code == fridge::ErrorCode::kInvalidArgument);
    CHECK(inventory.PrepareConsume(999, 1).code == fridge::ErrorCode::kNotFound);
    CHECK(inventory.Revision() == before_read_revision);
    CommitForTest(&inventory, inventory.PrepareConsume(1, 1));
    CHECK(inventory.FindById(1)->quantity == 1);
    CHECK(inventory.FindById(2)->quantity == 3);
    CommitForTest(&inventory, inventory.PrepareConsume(1, 1));
    CHECK(inventory.FindById(1) == nullptr);
    CHECK(inventory.NextId() == 3);
    auto new_batch = inventory.PrepareAdd(Milk());
    CHECK(new_batch.ok());
    CHECK(new_batch.affected_id == 3);
    CHECK(inventory.Items().size() == 1);
}

void TestOpeningOnePackSplitsBatchAtomically() {
    fridge::Inventory inventory;
    CommitForTest(&inventory, inventory.PrepareAdd(Milk("2026-11-30", 3)));
    CHECK(!inventory.PrepareOpen(1, "2026-02-29").ok());
    CHECK(!inventory.PrepareOpen(1, "2026-11-21", "2026-11-20").ok());
    CHECK(!inventory.PrepareOpen(1, "2026-11-21", "", 0).ok());
    CHECK(inventory.PrepareOpen(1, "2026-11-21", "", 4).code ==
          fridge::ErrorCode::kInsufficientQuantity);
    auto opened = inventory.PrepareOpen(1, "2026-11-21", "2026-11-23");
    CHECK(opened.ok());
    CHECK(opened.affected_id == 2);
    CHECK(inventory.Items().size() == 1);
    CHECK(inventory.FindById(1)->quantity == 3);
    CHECK(opened.candidate.Items().size() == 2);
    CHECK(opened.candidate.FindById(1)->quantity == 2);
    CHECK(opened.candidate.FindById(1)->opened_on.empty());
    CHECK(opened.candidate.FindById(2)->quantity == 1);
    CHECK(opened.candidate.FindById(2)->opened_on == "2026-11-21");
    CHECK(opened.candidate.Revision() == inventory.Revision() + 1);
    CommitForTest(&inventory, std::move(opened));
    auto repeated = inventory.PrepareOpen(2, "2026-11-21", "2026-11-23");
    CHECK(repeated.ok());
    CHECK(repeated.candidate.Revision() == inventory.Revision());
    CHECK(repeated.candidate.Items().size() == 2);
    CHECK(inventory.PrepareOpen(2, "2026-11-22", "2026-11-24").code ==
          fridge::ErrorCode::kAlreadyOpened);
    const auto all_remaining = inventory.PrepareOpen(1, "2026-11-21", "", 2);
    CHECK(all_remaining.ok());
    CHECK(all_remaining.affected_id == 1);
    CHECK(all_remaining.candidate.Items().size() == 2);
    CHECK(all_remaining.candidate.NextId() == 3);
    CHECK(fridge::Evaluate(*all_remaining.candidate.FindById(1), "2026-11-21")
              .opened_deadline_unknown);
}

void TestRecordValidationAndExplicitCorrection() {
    fridge::Inventory inventory;
    const auto reject = [&inventory](fridge::FoodItem item) {
        CHECK(inventory.PrepareAdd(item).code == fridge::ErrorCode::kInvalidArgument);
        CHECK(inventory.Items().empty());
    };
    auto bad = Milk();
    bad.id = 4;
    reject(bad);
    for (const std::string& name :
         {std::string(""), std::string("   "), std::string("　"), std::string("milk\n"),
          std::string("a\0b", 3), std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3),
          std::string("\xf4\x90\x80\x80", 4), std::string("\xe7\x89", 2), std::string(97, 'x')}) {
        bad = Milk();
        bad.name = name;
        reject(bad);
    }
    bad = Milk();
    bad.quantity = 0;
    reject(bad);
    bad = Milk();
    bad.quantity = 1000;
    reject(bad);
    bad = Milk();
    bad.expires_on = "";
    reject(bad);
    bad = Milk();
    bad.produced_on = "2026-11-26";
    reject(bad);
    bad = Milk();
    bad.stored_on = "2026-11-17";
    reject(bad);
    bad = Milk();
    bad.opened_on = "2026-11-17";
    reject(bad);
    bad = Milk();
    bad.opened_expires_on = "2026-11-23";
    reject(bad);
    bad = Milk();
    bad.opened_on = "2026-11-23";
    bad.opened_expires_on = "2026-11-22";
    reject(bad);

    auto without_known_time = Milk();
    without_known_time.produced_on.clear();
    without_known_time.stored_on.clear();
    CommitForTest(&inventory, inventory.PrepareAdd(without_known_time));
    CHECK(inventory.FindById(1)->stored_on.empty());
    auto edited = *inventory.FindById(1);
    edited.id = 2;
    CHECK(!inventory.PrepareUpdate(1, edited).ok());
    edited.id = 1;
    edited.name = "低脂牛奶 🥛";
    edited.expires_on = "2026-11-28";
    auto update = inventory.PrepareUpdate(1, edited);
    CHECK(update.ok());
    CHECK(inventory.FindById(1)->name == "牛奶");
    CommitForTest(&inventory, std::move(update));
    CHECK(inventory.FindByName("低脂牛奶 🥛").size() == 1);
    CHECK(inventory.NextId() == 2);
    const auto repeat = inventory.PrepareUpdate(1, edited);
    CHECK(repeat.ok());
    CHECK(repeat.candidate.Revision() == inventory.Revision());
}

void TestSnapshotRoundtripAndCorruption() {
    fridge::Inventory inventory;
    CommitForTest(&inventory, inventory.PrepareAdd(Milk()));
    CommitForTest(&inventory, inventory.PrepareAdd(Milk("2026-12-01")));
    CommitForTest(&inventory, inventory.PrepareRemove(1));
    const auto good = inventory.Export();
    auto restored = fridge::Inventory::Restore(good);
    CHECK(restored.ok());
    CHECK(restored.candidate.Items().size() == 1);
    CHECK(restored.candidate.FindById(2)->name == "牛奶");
    CHECK(restored.candidate.Revision() == inventory.Revision());
    CHECK(restored.candidate.NextId() == 3);
    CHECK(restored.candidate.PrepareAdd(Milk()).affected_id == 3);
    const auto reject = [&inventory](const fridge::Snapshot& snapshot) {
        CHECK(fridge::Inventory::Restore(snapshot).code == fridge::ErrorCode::kInvalidSnapshot);
        CHECK(inventory.Items().size() == 1);
        CHECK(inventory.FindById(2)->quantity == 2);
    };
    auto bad = good;
    bad.schema_version = 0;
    reject(bad);
    bad = good;
    bad.schema_version = 2;
    reject(bad);
    bad = good;
    bad.next_id = 0;
    reject(bad);
    bad = good;
    bad.next_id = 2;
    reject(bad);
    bad = good;
    bad.items.push_back(bad.items.front());
    reject(bad);
    bad = good;
    bad.items[0].id = 0;
    reject(bad);
    bad = good;
    bad.items[0].id = std::numeric_limits<std::uint32_t>::max();
    bad.next_id = std::numeric_limits<std::uint32_t>::max();
    reject(bad);
    bad = good;
    bad.items[0].quantity = -7;
    reject(bad);
    bad = good;
    bad.items[0].expires_on = "2026-02-30";
    reject(bad);
    bad = good;
    bad.items[0].name = std::string("\x80", 1);
    reject(bad);
    bad = good;
    bad.items[0].produced_on = "2026-12-02";
    reject(bad);
    bad = good;
    bad.items.resize(fridge::kMaxBatches + 1, bad.items.front());
    reject(bad);
}

void TestBoundedStorageAndCounterExhaustion() {
    fridge::Inventory inventory;
    for (std::size_t i = 0; i < fridge::kMaxBatches; ++i) {
        CommitForTest(&inventory, inventory.PrepareAdd(Milk()));
    }
    CHECK(inventory.Items().size() == 100);
    CHECK(inventory.PrepareAdd(Milk()).code == fridge::ErrorCode::kCapacityExceeded);
    CHECK(inventory.PrepareOpen(1, "2026-11-21", "", 1).code ==
          fridge::ErrorCode::kCapacityExceeded);
    CHECK(inventory.FindById(1)->quantity == 2);
    CHECK(inventory.FindById(1)->opened_on.empty());
    CHECK(inventory.Revision() == 100);
    // At capacity, opening the entire batch needs no additional slot.
    CHECK(inventory.PrepareOpen(1, "2026-11-21", "", 2).ok());

    fridge::Snapshot last_id;
    last_id.next_id = std::numeric_limits<std::uint32_t>::max() - 1;
    auto loaded = fridge::Inventory::Restore(last_id);
    CHECK(loaded.ok());
    auto last_add = loaded.candidate.PrepareAdd(Milk());
    CHECK(last_add.ok());
    CHECK(last_add.affected_id == std::numeric_limits<std::uint32_t>::max() - 1);
    CHECK(last_add.candidate.NextId() == std::numeric_limits<std::uint32_t>::max());
    CHECK(last_add.candidate.PrepareAdd(Milk()).code == fridge::ErrorCode::kIdExhausted);
    CHECK(fridge::Inventory::Restore(last_add.candidate.Export()).ok());

    auto max_revision = inventory.Export();
    max_revision.revision = std::numeric_limits<std::uint64_t>::max();
    auto revision_limited = fridge::Inventory::Restore(max_revision);
    CHECK(revision_limited.ok());
    CHECK(revision_limited.candidate.PrepareConsume(1, 1).code ==
          fridge::ErrorCode::kRevisionExhausted);
    CHECK(revision_limited.candidate.PrepareRemove(1).code ==
          fridge::ErrorCode::kRevisionExhausted);
    CHECK(revision_limited.candidate.PrepareOpen(1, "2026-11-21", "", 2).code ==
          fridge::ErrorCode::kRevisionExhausted);
    CHECK(revision_limited.candidate.FindById(1)->quantity == 2);
}

}  // namespace

int main() {
    TestCalendarBoundaries();
    TestDateStatusAndUnknownTime();
    TestCandidatesAreNotCommittedBeforePersistence();
    TestMultipleBatchesAndExplicitConsumption();
    TestOpeningOnePackSplitsBatchAtomically();
    TestRecordValidationAndExplicitCorrection();
    TestSnapshotRoundtripAndCorruption();
    TestBoundedStorageAndCounterExhaustion();
    std::cout << "fridge_core: " << checks << " checks passed\n";
    return 0;
}
