#pragma once

// Device adapter for the local ledger. Hardware and UI are deliberately kept
// outside the portable rule engine in components/fridge_core.
class FridgeApp {
public:
    static FridgeApp& GetInstance();
    void Start();

private:
    FridgeApp() = default;
};
