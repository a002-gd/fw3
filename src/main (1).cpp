#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <algorithm>
#include <array>
#include <chrono>

using namespace geode::prelude;

namespace {

struct FWClick { int tick; bool down; int button; bool p1; };
enum class FWMode { Record, Scan, Show };

struct FWSession {
    FWMode mode = FWMode::Record;
    std::vector<FWClick> rec, last, macro, run;
    std::vector<int> windows;
    std::array<int, 21> counts{};
    int lastEnd = 0, end = 0, goal = 0, stepTick = 0;
    int idx = -1, off = 0, lo = 0, hi = 0;
    size_t next = 0;
    bool inStep = false, injecting = false, resetting = false, internalReset = false;
    bool done = false, passed = false, wasTest = false;
} g;

int cfg(char const* key) {
    return static_cast<int>(Mod::get()->getSettingValue<int64_t>(key));
}

bool isPlay(GJBaseGameLayer* layer) {
    auto pl = PlayLayer::get();
    return pl && static_cast<GJBaseGameLayer*>(pl) == layer;
}

// ---------- HUD ----------
CCLabelBMFont* hudLine(int row) {
    auto ui = PlayLayer::get()->m_uiLayer;
    CCNode* hud = ui->getChildByID("hud"_spr);
    if (!hud) {
        hud = CCNode::create();
        hud->setID("hud"_spr);
        ui->addChild(hud, 1000);
    }
    if (auto found = hud->getChildByTag(row)) return static_cast<CCLabelBMFont*>(found);
    auto label = CCLabelBMFont::create("", "bigFont.fnt");
    label->setAnchorPoint({0.f, 0.5f});
    label->setScale(0.35f);
    label->setPosition({8.f, CCDirector::get()->getWinSize().height - 45.f - row * 13.f});
    hud->addChild(label, 0, row);
    return label;
}

void drawCounter(int hit) {
    for (int w = 1; w <= cfg("max-window"); ++w) {
        auto line = hudLine(w);
        line->setString(fmt::format("{} frame: {}", w, g.counts[w]).c_str());
        line->setColor(w == hit ? ccc3(255, 230, 0) : ccc3(255, 255, 255));
    }
}

void showInput(size_t i) {
    int w = g.windows[i];
    if (w > cfg("max-window")) return;
    ++g.counts[w];
    drawCounter(w);
    if (Mod::get()->getSettingValue<bool>("sound")) {
        // tighter window = higher pitch
        FMODAudioEngine::sharedEngine()->playEffect("counter003.ogg", 2.f - w * 0.07f, 0.f, 0.8f);
    }
}

// ---------- session ----------
void endSession() {
    if (g.mode == FWMode::Record) return;
    g.mode = FWMode::Record;
    auto pl = PlayLayer::get();
    pl->m_isTestMode = g.wasTest;
    if (auto hud = pl->m_uiLayer->getChildByID("hud"_spr)) hud->removeFromParent();
}

void restartRun() {
    auto pl = PlayLayer::get();
    g.injecting = true;
    for (int b = 1; b <= 3; ++b) {
        pl->handleButton(false, b, true);
        pl->handleButton(false, b, false);
    }
    g.injecting = false;
    g.next = 0;
    g.done = false;
    g.internalReset = true;
    pl->resetLevelFromStart();
    g.internalReset = false;
}

void startTrial() {
    g.run = g.macro;
    g.goal = g.end;
    if (g.idx >= 0) {
        int tick = g.macro[g.idx].tick;
        int following = g.idx + 1 < static_cast<int>(g.macro.size()) ? g.macro[g.idx + 1].tick : g.end;
        g.goal = std::min(g.end, std::max(following + 1, tick + cfg("lookahead")));
        g.run[g.idx].tick += g.off;
        std::stable_sort(g.run.begin(), g.run.end(),
            [](FWClick const& a, FWClick const& b) { return a.tick < b.tick; });
    }
    restartRun();
}

// a shifted input must not cross another input of the same key
bool validShift() {
    auto const& me = g.macro[g.idx];
    int t = me.tick + g.off;
    if (t < 0 || t >= g.end) return false;
    for (int i = 0; i < static_cast<int>(g.macro.size()); ++i) {
        auto const& other = g.macro[i];
        if (i == g.idx || other.button != me.button || other.p1 != me.p1) continue;
        if (i < g.idx ? t <= other.tick : t >= other.tick) return false;
    }
    return true;
}

void finishInput() {
    g.windows.push_back(g.hi - g.lo + 1);
    ++g.idx;
    g.lo = g.hi = 0;
    g.off = -1;
}

void startShow() {
    std::string csv = "input,time,frame_window\n";
    for (size_t i = 0; i < g.macro.size(); ++i) {
        int w = g.windows[i];
        std::string value = w <= cfg("max-window") ? std::to_string(w) : "-";
        csv += fmt::format("{},{:.4f},{}\n", i + 1, g.macro[i].tick / 240.0, value);
    }
    (void)geode::utils::file::writeString(Mod::get()->getSaveDir() / "windows.csv", csv);

    g.mode = FWMode::Show;
    g.counts = {};
    g.idx = -1;
    drawCounter(0);
    hudLine(0)->setString("FW playback");
    startTrial();
}

// decide the next offset to test
void advanceScan(bool passed) {
    if (g.idx < 0) {
        if (!passed) {
            Notification::create("Replay desynced. Turn off CBF, set scan speed to 1", NotificationIcon::Error)->show();
            endSession();
            PlayLayer::get()->resetLevelFromStart();
            return;
        }
        g.idx = 0;
        g.off = -1;
    }
    else if (passed) {
        if (g.off < 0) g.lo = g.off--;
        else g.hi = g.off++;
    }
    else if (g.off < 0) g.off = 1;
    else finishInput();

    int count = static_cast<int>(g.macro.size());
    while (g.idx < count) {
        if (g.hi - g.lo + 1 > cfg("max-window")) finishInput();
        else if (validShift()) break;
        else if (g.off < 0) g.off = 1;
        else finishInput();
    }
    if (g.idx >= count) return startShow();
    hudLine(0)->setString(fmt::format("Scanning {}/{}", g.idx + 1, count).c_str());
    startTrial();
}

void startScan() {
    auto pl = PlayLayer::get();
    int end = pl->m_gameState.m_currentProgress;
    auto macro = g.rec;
    std::erase_if(macro, [end](FWClick const& c) { return c.tick >= end; });
    if (macro.empty()) {
        macro = g.last;
        end = g.lastEnd;
    }
    if (macro.empty()) {
        Notification::create("Play first, then pause and press FW", NotificationIcon::Info)->show();
        return;
    }
    g.macro = std::move(macro);
    g.end = end;
    g.windows.clear();
    g.idx = -1;
    g.wasTest = pl->m_isTestMode;
    g.mode = FWMode::Scan;
    if (pl->m_isPracticeMode) {
        g.internalReset = true;
        pl->togglePracticeMode(false);
        g.internalReset = false;
    }
    pl->m_isTestMode = true; // never save progress from replays
    startTrial();
}

} // namespace

class $modify(GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        if (isPlay(this)) {
            if (g.mode == FWMode::Record) {
                int tick = g.inStep ? g.stepTick : m_gameState.m_currentProgress;
                g.rec.push_back({tick, down, button, isPlayer1});
            }
            else if (!g.injecting && !g.resetting) return; // ignore real clicks
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (!isPlay(this) || isHalfTick) {
            return GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        }
        int now = m_gameState.m_currentProgress;
        if (g.mode != FWMode::Record && !g.done) {
            if (now >= g.goal) g.done = g.passed = true;
            else while (g.next < g.run.size() && g.run[g.next].tick <= now) {
                FWClick c = g.run[g.next];
                if (g.mode == FWMode::Show) showInput(g.next);
                ++g.next;
                g.injecting = true;
                this->handleButton(c.down, c.button, c.p1);
                g.injecting = false;
            }
        }
        g.stepTick = now;
        g.inStep = true;
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        g.inStep = false;
    }

    void update(float dt) {
        if (g.mode == FWMode::Record || !isPlay(this)) return GJBaseGameLayer::update(dt);
        if (g.mode == FWMode::Show) {
            if (!g.done) GJBaseGameLayer::update(dt); // freeze at the end
            return;
        }
        using clock = std::chrono::steady_clock;
        auto start = clock::now();
        while (g.mode == FWMode::Scan && clock::now() - start < std::chrono::milliseconds(30)) {
            if (!g.done) {
                auto before = m_gameState.m_currentProgress;
                GJBaseGameLayer::update(cfg("scan-speed") / 60.f);
                // no progress (e.g. end animation): let the game run a real frame
                if (!g.done && before == m_gameState.m_currentProgress) break;
            }
            if (g.done) advanceScan(g.passed);
        }
    }
};

class $modify(PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        g = FWSession{};
        bool ok = PlayLayer::init(level, useReplay, dontCreateObjects);
        // temporary check message (remove later)
        Notification::create("FW: mod loaded", NotificationIcon::Info)->show();
        return ok;
    }

    void resetLevel() {
        if (!g.internalReset) endSession(); // restart by user = cancel
        g.resetting = true;
        PlayLayer::resetLevel();
        g.resetting = false;
        if (g.mode == FWMode::Record) {
            int now = m_gameState.m_currentProgress;
            std::erase_if(g.rec, [now](FWClick const& c) { return c.tick >= now; });
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (g.mode == FWMode::Record || object == m_anticheatSpike) {
            return PlayLayer::destroyPlayer(player, object);
        }
        if (!g.done) {
            g.done = true;
            g.passed = false;
        }
    }

    void levelComplete() {
        if (g.mode == FWMode::Scan) {
            if (!g.done) g.done = g.passed = true;
            return;
        }
        if (g.mode == FWMode::Show) {
            // never call the original for a replay: show the result and restart
            std::string text;
            for (int w = 1; w <= cfg("max-window"); ++w) {
                if (g.counts[w]) text += fmt::format("{} frame: {}\n", w, g.counts[w]);
            }
            g.done = true;
            this->resetLevelFromStart();
            FLAlertLayer::create("Frame Windows", text, "OK")->show();
            return;
        }
        g.last = g.rec;
        g.lastEnd = m_gameState.m_currentProgress;
        PlayLayer::levelComplete();
    }
};

class $modify(FWPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto size = CCDirector::get()->getWinSize();
        auto menu = CCMenu::create();
        menu->setPosition({45.f, size.height / 2.f - 20.f});
        menu->addChild(CCMenuItemSpriteExtra::create(
            ButtonSprite::create("FW"), this, menu_selector(FWPauseLayer::onFW)));
        m_mainLayer->addChild(menu, 100);
        // temporary check message (remove later)
        Notification::create("FW: pause hook OK", NotificationIcon::Success)->show();
    }

    void onFW(CCObject*) {
        this->onResume(nullptr);
        if (g.mode == FWMode::Record) startScan();
        else PlayLayer::get()->resetLevelFromStart(); // cancel
    }
};
