#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <algorithm>
#include <deque>
#include <vector>

using namespace geode::prelude;

// One bot frame = 1/60 s. Practice mode only.
static constexpr float FRAME = 1.f / 60.f;

struct Node {
    Ref<CheckpointObject> cp; // state before the decision
    bool held;                // button state at that moment
};

struct Choice {
    int wait; // frames to wait before changing the button
    int len;  // frames to keep it changed
};

struct Decision {
    Node node;
    std::vector<Choice> others; // backups if this choice leads to a dead end
};

static constexpr int LONG = 999; // change the button and leave it

static std::vector<Decision> history;
static bool held = false;
static bool busy = false; // true while the bot is stepping the game
static bool simulating = false; // true only during test runs
static std::deque<bool> plan;   // checked frames still to play
static float timer = 0.f;
static bool died = false;
static bool won = false;

static void clearBot() {
    history.clear();
    plan.clear();
    timer = 0.f;
    held = false;
}

static void press(GJBaseGameLayer* gl, bool down) {
    if (down == held) return;
    held = down;
    gl->handleButton(down, static_cast<int>(PlayerButton::Jump), true);
}

static void restore(PlayLayer* pl, Node const& n) {
    pl->loadFromCheckpoint(n.cp);
    press(pl, n.held);
}

class $modify(BotGameLayer, GJBaseGameLayer) {
    void stepFrame(bool down) {
        press(this, down);
        GJBaseGameLayer::update(FRAME);
    }

    // One imaginary player. Returns how many frames it survived.
    int imagine(PlayLayer* pl, Node const& node, Choice c, int total) {
        died = won = false;
        simulating = true;
        int i = 0;
        for (; i < total && !won; i++) {
            bool flip = i >= c.wait && i < c.wait + c.len;
            stepFrame(flip ? !node.held : node.held);
            if (died) break;
        }
        int lived = died ? i : total;
        simulating = false;
        restore(pl, node);
        return lived;
    }

    // Test every timing up to the death, group survivors into windows,
    // and return the middle of the widest window first.
    std::vector<Choice> findChoices(PlayLayer* pl, Node const& node, int death, int after) {
        struct Window { int from, to, len; };
        std::vector<Window> windows;
        int total = death + after;

        for (int len : { 1, 4, 10, LONG }) {
            int from = -1;
            for (int wait = 0; wait <= death + 1; wait++) {
                bool ok = wait <= death && imagine(pl, node, { wait, len }, total) == total;
                if (ok && from < 0) from = wait;
                if (!ok && from >= 0) {
                    windows.push_back({ from, wait - 1, len });
                    from = -1;
                }
            }
        }

        std::stable_sort(windows.begin(), windows.end(), [](Window const& a, Window const& b) {
            return a.to - a.from > b.to - b.from;
        });

        std::vector<Choice> out;
        for (auto& w : windows) out.push_back({ (w.from + w.to) / 2, w.len });
        for (auto& w : windows) {
            if (w.to - w.from < 2) continue;
            out.push_back({ w.from + (w.to - w.from) / 4, w.len });
            out.push_back({ w.to - (w.to - w.from) / 4, w.len });
        }
        return out;
    }

    void usePlan(Node const& node, Choice c) {
        plan.assign(c.wait, node.held);
        plan.insert(plan.end(), std::min(c.len, 10), !node.held);
        if (c.len != LONG) plan.push_back(node.held); // let go again
    }

    // Fills "plan" with the next frames to play. False if stuck.
    bool think(PlayLayer* pl) {
        int ahead = static_cast<int>(Mod::get()->getSettingValue<int64_t>("vision"));
        int reuse = static_cast<int>(Mod::get()->getSettingValue<int64_t>("replan"));

        Node node { pl->createCheckpoint(), held };
        int death = imagine(pl, node, { 0, 0 }, ahead);
        if (death == ahead) { // nothing in the way
            plan.assign(reuse, node.held);
            return true;
        }

        auto choices = findChoices(pl, node, death, 15);
        if (choices.empty()) choices = findChoices(pl, node, death, 3);

        // Dead end: go back to an earlier decision and try its next choice.
        while (choices.empty() && !history.empty()) {
            node = history.back().node;
            choices = history.back().others;
            history.pop_back();
            restore(pl, node);
        }
        if (choices.empty()) return false;

        Choice best = choices.front();
        choices.erase(choices.begin());
        history.push_back({ node, choices });
        if (history.size() > 100) history.erase(history.begin());
        usePlan(node, best);
        return true;
    }

    void update(float dt) {
        auto pl = PlayLayer::get();
        if (busy || !pl || static_cast<GJBaseGameLayer*>(pl) != this ||
            !pl->m_isPracticeMode || pl->m_player1->m_isDead ||
            !Mod::get()->getSettingValue<bool>("enabled")) {
            plan.clear();
            timer = 0.f;
            return GJBaseGameLayer::update(dt);
        }

        // Run at normal speed on any monitor: one bot frame per 1/60 s.
        timer += dt;
        if (timer < FRAME * 0.99f) return;
        timer -= FRAME;
        if (timer > FRAME) timer = 0.f; // when lagging, slow down instead of piling up

        busy = true;
        if (plan.empty() && !think(pl)) {
            Mod::get()->setSettingValue<bool>("enabled", false);
            Notification::create("Bot: no path found", NotificationIcon::Error)->show();
        }
        if (!plan.empty()) {
            bool action = plan.front();
            plan.pop_front();
            stepFrame(action); // the real frame: deaths count, so no noclip
        }
        busy = false;
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        // While simulating, record the death instead of killing the player.
        if (simulating && object != m_anticheatSpike) {
            died = true;
            return;
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void levelComplete() {
        if (simulating) {
            won = true;
            return;
        }
        PlayLayer::levelComplete();
    }

    void resetLevel() {
        clearBot();
        PlayLayer::resetLevel();
    }

    void onQuit() {
        clearBot();
        PlayLayer::onQuit();
    }
};

// F6 (changeable) pauses the level and opens the bot menu.
$on_mod(Loaded) {
    listenForKeybindSettingPresses("menu-key", [](Keybind const&, bool down, bool repeat, double) {
        if (!down || repeat) return;
        if (auto pl = PlayLayer::get(); pl && !pl->m_isPaused) pl->pauseGame(false);
        openSettingsPopup(Mod::get());
    });
}
