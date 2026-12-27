#pragma once
// When streaming with a key, YouTube opens the broadcast. This decides what to do if it does not show up on the
// channel.
namespace broadcast {

class LiveWatch {
public:
    enum class Step { None, Renew, Never, Ended };

    // `found`: the channel has a public stream. `absent`: YouTube answered that it has none; neither
    // of them if it could not be found out. `now` in seconds. `canRenew`: streaming to YouTube with a key.
    Step update(bool found, bool absent, double now, bool canRenew) {
        if (found) { seen_ = true; since_ = -1; return Step::None; }
        if (!absent) { since_ = -1; return Step::None; }
        if (since_ < 0) since_ = now;
        const double missing = now - since_;
        // If it was already seen and has ended, no other one is opened: you may have closed it yourself.
        if (seen_) return missing >= 45 ? Step::Ended : Step::None;
        // The ones that showed up took about 30 s: wait quite a bit longer before cutting.
        if (canRenew && !renewed_) {
            if (missing < 75) return Step::None;
            renewed_ = true;
            since_ = now;
            return Step::Renew;
        }
        return missing >= 60 ? Step::Never : Step::None;
    }

private:
    double since_ = -1;
    bool seen_ = false, renewed_ = false;
};

}
