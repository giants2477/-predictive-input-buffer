// Click Before Frames | Guard 2 | classic | C++20 | target GD 2.2091 / Geode 6
// Use this file as the only implementation. See README for optional test builds.
// Strict mode adds a single-opposite-edge sweep. No ghost proves a live save.
#ifndef CBF_TRACE
#define CBF_TRACE 0
#endif
#ifndef CBF_REPLAY
#define CBF_REPLAY 0
#endif
#ifndef CBF_PROFILE
#define CBF_PROFILE 0
#endif
#ifndef CBF_BUDGET_US
#define CBF_BUDGET_US 650
#endif
#ifndef CBF_STRICT_RHYTHM
#define CBF_STRICT_RHYTHM 0
#endif
#ifndef CBF_REPORT
#define CBF_REPORT 0
#endif
// Delay is counted in P1 updates. Zero means forwarding the physical edge now.
// Ghost forecasts share the live collision API. Modelled triggers are a subset.
// Optional counts are in the anonymous namespace for debugger inspection.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Geode/Geode.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/GameObject.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/RingObject.hpp>

#include <utility>
#include <limits>
#if CBF_REPLAY
#include "cbf_case.hpp"
#endif
#include <algorithm>
#include <functional>
#include <cstddef>
#include <array>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr int HOOK_PRIORITY = -1000000;
    constexpr float TICK = 0.25f;
    constexpr int FIXED_BUFFER_TICKS = 4;

    constexpr int SPAM_STREAK = 3;
    // Default search permits eight basic forecasts plus these extra trials.
    // Strict mode uses the clock and its bounded sweep instead of the trial cap.
#ifndef CBF_EXTRA_PROBES
#define CBF_EXTRA_PROBES 72
#endif
    constexpr bool strictRhythm=CBF_STRICT_RHYTHM != 0;
    constexpr int EXTRA_PROBES = std::clamp(int(CBF_EXTRA_PROBES),0,96);

    constexpr uint64_t typeBit(GameObjectType type) {
        auto index = static_cast<unsigned>(type);
        return index < 64 ? (1ull << index) : 0;
    }

    constexpr uint64_t COLLIDING_TYPES =
        typeBit(GameObjectType::Solid) | typeBit(GameObjectType::Hazard) |
        typeBit(GameObjectType::Slope) | typeBit(GameObjectType::CollisionObject) |
        typeBit(GameObjectType::AnimatedHazard) | typeBit(GameObjectType::Special);

    constexpr uint64_t HAZARD_TYPES =
        typeBit(GameObjectType::Hazard) | typeBit(GameObjectType::AnimatedHazard);

    constexpr uint64_t INTERACT_TYPES =
        typeBit(GameObjectType::YellowJumpPad) | typeBit(GameObjectType::PinkJumpPad) |
        typeBit(GameObjectType::RedJumpPad) | typeBit(GameObjectType::GravityPad) |
        typeBit(GameObjectType::SpiderPad) | typeBit(GameObjectType::YellowJumpRing) |
        typeBit(GameObjectType::PinkJumpRing) | typeBit(GameObjectType::RedJumpRing) |
        typeBit(GameObjectType::GravityRing) | typeBit(GameObjectType::GreenRing) |
        typeBit(GameObjectType::DropRing) | typeBit(GameObjectType::CustomRing) |
        typeBit(GameObjectType::DashRing) | typeBit(GameObjectType::GravityDashRing) |
        typeBit(GameObjectType::SpiderOrb) | typeBit(GameObjectType::TeleportOrb) |
        typeBit(GameObjectType::InverseGravityPortal) |
        typeBit(GameObjectType::NormalGravityPortal) | typeBit(GameObjectType::GravityTogglePortal);

    constexpr uint64_t STOP_TYPES =
        typeBit(GameObjectType::ShipPortal) | typeBit(GameObjectType::CubePortal) |
        typeBit(GameObjectType::BallPortal) | typeBit(GameObjectType::UfoPortal) |
        typeBit(GameObjectType::WavePortal) | typeBit(GameObjectType::RobotPortal) |
        typeBit(GameObjectType::SpiderPortal) | typeBit(GameObjectType::SwingPortal) |
        typeBit(GameObjectType::DualPortal) | typeBit(GameObjectType::SoloPortal) |
        typeBit(GameObjectType::TeleportPortal);

    constexpr uint64_t MODE_TYPES =
        typeBit(GameObjectType::ShipPortal) | typeBit(GameObjectType::CubePortal) |
        typeBit(GameObjectType::BallPortal) | typeBit(GameObjectType::UfoPortal) |
        typeBit(GameObjectType::WavePortal) | typeBit(GameObjectType::RobotPortal) |
        typeBit(GameObjectType::SpiderPortal) | typeBit(GameObjectType::SwingPortal);

    constexpr uint64_t SIZE_TYPES =
        typeBit(GameObjectType::RegularSizePortal) | typeBit(GameObjectType::MiniSizePortal);

    float speedPortalValue(int id) {
        switch (id) {
            case 200: return 0.7f;
            case 201: return 0.9f;
            case 202: return 1.1f;
            case 203: return 1.3f;
            case 1334: return 1.6f;
            default: return 0.f;
        }
    }

    inline bool isMoverTriggerID(int id) {
        return id == 901 || id == 1346 || id == 1347 || id == 1814 || id == 2067 ||
               id == 3006 || id == 3007 || id == 3008 || id == 3016 || id == 3032;
    }

    // Offset zero means the next P1 update. Four means four intervening steps.
    struct QueuedInput {
        int ticksLeft;
        bool down;
        int elapsed = 0;
#if CBF_TRACE
        unsigned id=0;
#endif
    };

    struct EdgeQueue {
        std::array<QueuedInput, FIXED_BUFFER_TICKS + 1> entries{};
        int count = 0;
        bool empty() const { return count == 0; }
        void clear() { count = 0; }
        QueuedInput pop() {
            auto first = entries[0];
            --count;
            for (int i = 0; i < count; ++i) entries[i] = entries[i + 1];
            return first;
        }
        // Preserve order. Move earlier edges forward only when space runs out.
        // If all slots are occupied the caller must emit the oldest edge now.
        bool append(int delay, bool down, int spent=0) {
            if (count && entries[count - 1].down == down) return true;
            spent=std::clamp(spent,0,FIXED_BUFFER_TICKS);
            int last=FIXED_BUFFER_TICKS-spent;
            if (count>last) return false;
            delay=std::clamp(delay,0,last);
            if (count) delay=std::min(last,std::max(delay,entries[count-1].ticksLeft+1));
            entries[count++]={delay,down,spent};
            for (int i = count - 2; i >= 0; --i) {
                int limit = entries[i + 1].ticksLeft - 1;
                if (entries[i].ticksLeft <= limit) break;
                entries[i].ticksLeft = limit;
            }
            return true;
        }
        bool advance(bool& down) {
            bool due = count && entries[0].ticksLeft == 0;
            if (due) down = pop().down;
            for (int i = 0; i < count; ++i) {
                --entries[i].ticksLeft;
                ++entries[i].elapsed;
            }
            return due;
        }
    };

    struct ObjSnapshot {
        GameObject* object = nullptr;
        bool isActivated = false;
        EffectGameObject* effect = nullptr;
        bool activated = false;
        bool byP1 = false;
        bool byP2 = false;
        bool animated = false;
    };

    // Separate the observed hold lengths by input route and mode. Store them
    // in nominal 240 Hz units so changes to the simulation rate do not mix units.
    enum class InputKind : unsigned { Cube, Ball, Robot, Spider, Ufo, Swing, Ship, Wave, Count };

    struct HoldStats {
        std::array<int, 12> history{};
        int count = 0, head = 0;
        void add(int ticks) {
            history[head] = std::clamp(ticks, 1, 240);
            head = (head + 1) % static_cast<int>(history.size());
            count = std::min(count + 1, static_cast<int>(history.size()));
        }
        // Use only the most recent same-mode intervals. A single outlier
        // cannot supply an opposite edge. Expire old samples by physics time.
        int last = -1;
        int cadence(int tick) const {
            if (last < 0 || tick < last || tick - last > 480 || count < 4) return -1;
            int n = std::min(count,6);
            std::array<int,6> a{};
            for (int i=0; i<n; ++i)
                a[i] = history[(head+static_cast<int>(history.size())-1-i)%history.size()];
            for (int i=1;i<n;++i) {
                int v=a[i], j=i;
                while (j>0 && a[j-1]>v) { a[j]=a[j-1]; --j; }
                a[j]=v;
            }
            int mid = a[n/2], support = 0;
            if (mid < 2 || mid > 60) return -1;
            for (int i=0;i<n;++i) support += std::abs(a[i]-mid) <= std::max(1,mid/8);
            return support >= n-1 ? mid : -1;
        }
        int median(int fallback) const {
            if (count < 3) return fallback;
            auto tmp = history;
            std::nth_element(tmp.begin(), tmp.begin() + count/2, tmp.begin() + count);
            return tmp[count/2];
        }
    };

    // Nominal intervals, newest first. A single unusual interval is useful
    // evidence, but does not erase the possibility of returning to tempo.
    struct Estimate {
        int primary=-1, alternate=-1;
        bool change=false, regular=false;
    };
    Estimate estimate(HoldStats const& s, int now) {
        Estimate e;
        if (s.last<0 || now<s.last || now-s.last>480 || !s.count) return e;
        int a[6]{};
        int n=std::min(6,s.count);
        for (int j=0;j<n;++j) a[j]=s.history[(s.head+12-1-j)%12];
        int recent=a[0];
        if (n>=4 && std::abs(recent-a[2])<=1 && std::abs(a[1]-a[3])<=1 &&
            std::abs(recent-a[1])>=3) {
            e={a[1],recent,false,true};
        } else if (n>=3 && (recent-a[1])*(a[1]-a[2])>0 &&
                   std::abs(recent-2*a[1]+a[2])<=1 &&
                   std::abs(recent-a[1])<=std::max(4,recent/3)) {
            e={std::max(1,2*recent-a[1]),recent,false,true};
        } else {
            int prior=n>=4 ? a[1]+a[2]+a[3]-std::min({a[1],a[2],a[3]})-
                std::max({a[1],a[2],a[3]}) : a[1];
            int mid=s.cadence(now);
            bool change=n>=3 && std::abs(recent-prior)>std::max(2,prior/4);
            e={change || mid<0 ? recent : mid,change ? prior : recent,change,
                !change && (mid>0 || (n>=2 && std::abs(recent-a[1])<=1))};
        }
        for (int* d:{&e.primary,&e.alternate}) if (*d<=0 || *d>96) *d=-1;
        if (e.alternate==e.primary) e.alternate=-1;
        return e;
    }

    struct Counters {
        uint64_t changes=0, reused=0, workLimit=0, excluded[2][5]{};
        uint64_t inputs = 0, deferred = 0, overflows = 0, trials = 0;
        uint64_t timeouts = 0, unsupported = 0, earlyDeaths = 0, steps = 0;
        uint64_t routeUses=0, motifUses=0, extraChoices=0;
        uint64_t replans = 0, cadenceUses = 0, survived = 0, died = 0, interrupted = 0;
    } stats;

    // Only observations of real button edges can train these estimates.
    // A level owns a small, fixed-size history. A bucket collision discards
    // evidence rather than sharing it between different routes.
    struct Route {
        int x[2]{}, y[2]{};
        unsigned flags[2]{}, route=0;
        bool operator==(Route const&) const = default;
        unsigned slot() const {
            unsigned h=route;
            for (int i=0;i<2;++i) {
                h=(h*16777619u)^static_cast<unsigned>(x[i]);
                h=(h*16777619u)^static_cast<unsigned>(y[i]);
                h=(h*16777619u)^flags[i];
            }
            return (h^(h>>16)) & 1023u;
        }
    };
    struct DelayHint { Route key{}; unsigned attempt=0; int delay=0; };
    std::array<DelayHint,1024> delayHints{};
    struct Landmark {
        Route key{};
        unsigned attempt=0;
        int period=0, support=0;
        void learn(Route const& r, unsigned run, int duration) {
            if (attempt==run && key==r) {
                // A loop or several edges in one cell can be ambiguous.
                support=0;
                return;
            }
            bool agree=key==r && run-attempt<=32 && period==duration;
            support=agree ? std::min(8,support+1) : 1;
            key=r;
            attempt=run;
            period=duration;
        }
        int predict(Route const& r, unsigned run) const {
            if (attempt==run || run-attempt>32 || support<3 || !(key==r)) return -1;
            return period>=2 && period<=60 ? period : -1;
        }
    };
    std::array<Landmark,1024> landmarks{};
    unsigned attempt=1;

    struct Rhythm {
        struct Note { unsigned shape=0; int duration=0; };
        std::array<Note,32> notes{};
        int count=0, start=-1, forecast=-1;
        Route pending{};
        unsigned shape=0;
        bool familiar=false;
        // Find repeated four-interval phrases. Require two non-overlapping
        // examples and reject conflicting next intervals, including outliers.
        int motif(unsigned current) const {
            constexpr int length=4;
            if (count<3*length+2) return -1;
            int prediction=-1, matches=0, boundary=count-length;
            for (int i=count-length-1;i>=length;--i) {
                if (notes[i].shape!=current) continue;
                bool same=true;
                for (int j=1;j<=length;++j) {
                    auto a=notes[i-j], b=notes[count-j];
                    if (a.shape!=b.shape || std::abs(a.duration-b.duration)>1) { same=false; break; }
                }
                if (!same) continue;
                int d=notes[i].duration;
                if (d<2 || d>60 || (prediction>0 && std::abs(d-prediction)>1)) return -1;
                if (prediction<0) prediction=d;
                if (i<boundary) { ++matches; boundary=i-length; }
            }
            return matches>=2 ? prediction : -1;
        }
        void observe(Route const& r, unsigned current, int tick, float scale) {
            if (start>=0) {
                int elapsed=tick-start;
                int duration=elapsed>480 ? 241 : static_cast<int>(std::lround(elapsed/scale));
                landmarks[pending.slot()].learn(pending,attempt,duration);
                if (duration>=1 && duration<=120) {
                    if (count==static_cast<int>(notes.size())) {
                        std::move(notes.begin()+1,notes.end(),notes.begin());
                        --count;
                    }
                    notes[count++]={shape,duration};
                } else count=0;
            }
            pending=r;
            shape=current;
            start=tick;
            forecast=landmarks[r.slot()].predict(r,attempt);
            familiar=forecast>0;
            if (!familiar) forecast=motif(current);
        }
    };

    struct ChannelState {
        unsigned context=0;
        Rhythm rhythm;
        EdgeQueue queue;
        int shift = 0;
        int gapTick = -1;
        InputKind gapKind = InputKind::Cube;
        bool realInput = false;
        bool appliedInput = false;
        int sinceInput = 999;
        int rapid = 0;
        int pressTick = -1;
        InputKind pressKind = InputKind::Cube;
        std::array<HoldStats, static_cast<unsigned>(InputKind::Count)> holds{}, gaps{};

        void resetPending() {
            queue.clear();
            shift = 0;

        }

        void fullReset() {
            rhythm={};
            context=0;
            holds={}; gaps={};
            resetPending();
            realInput = false;
            appliedInput = false;
            sinceInput = 999;
            rapid = 0;
            pressTick = gapTick = -1;
            pressKind = InputKind::Cube;
        }
    };

    struct RingPath {
        std::array<GameObject*,8> objects{};
        int count = 0;
        bool append(GameObject* o) {
            if (count == static_cast<int>(objects.size())) return false;
            objects[count++] = o;
            return true;
        }
        bool startsWith(RingPath const& earlier) const {
            return count >= earlier.count && std::equal(earlier.objects.begin(),
                earlier.objects.begin()+earlier.count,objects.begin());
        }
    };

    struct Buffer {
        PlayerObject* ghost1 = nullptr;
        PlayerObject* ghost2 = nullptr;
        CCLayer* ghostLayer = nullptr;
        unsigned ghostLayerBase = 0;
        PlayLayer* owner = nullptr;

        bool simulating = false;
        bool injecting = false;
        int deathLane=-1;
        bool ghostDied = false;
        bool ghostHitPortal = false;
        bool ghostSwitched = false;
        int transition = -1;
        bool simSecond = false;
        bool ghostNeedsModeRestore1 = false;
        bool ghostNeedsModeRestore2 = false;
        bool ghostNeedsScaleRestore1 = false;
        bool ghostNeedsScaleRestore2 = false;

        bool g1IsRealP2 = false;

        ChannelState chan[2];
        float tickLength = TICK;

        // Cooperative per-click time checks
        static constexpr double budgetMs = std::clamp(int(CBF_BUDGET_US),100,5000)/1000.;
        static constexpr double hardBudgetMs = budgetMs+0.35;
        static constexpr bool predictMovers = true;
        static constexpr bool predictTriggers = true;
        static constexpr bool portalPredict = true;
        static constexpr bool cbfSync = true;
        bool held1 = false, held2 = false;
        CCRect realRect1, realRect2;
        GameObject* orb[2]{};
        RingPath paths[2]{};
        bool redirected = false;

        int updatingPlayer = -1;
        bool resetting = false;
        float firstStep = 1.f;

        float tickStartCoord[2] = { 0.f, 0.f };
        float tickDeltaCoord[2] = { 0.f, 0.f };
        int simTick = 0;
        std::vector<ObjSnapshot> snapshots;
        std::vector<std::pair<GameObject*, uint8_t>> simUsed;
        std::vector<std::pair<GameObject*, uint8_t>> orbsUsed;
        std::vector<GameObject*> simEnabled;
        std::vector<GameObject*> ignored[2];
        std::vector<GameObject*> repeatable[2];
        bool incomplete = false;
    } buf;

    template <typename T>
    inline bool vecContains(std::vector<T> const& v, T const& item) {
        return std::find(v.begin(), v.end(), item) != v.end();
    }

    // Timing, Rate Scaling & Basic Ghost Helpers
    // -------------------------------------------------------------------------
    std::chrono::steady_clock::time_point clickStart;

#if CBF_REPLAY && CBF_TRACE
#error Build capture and replay separately
#endif
    int clickTimerDepth = 0;
    int tickCount = 0;
#if CBF_TRACE
    unsigned eventId=0;
    bool traceClosed=false;
    int traceOrigin=0;
    void traceBegin(PlayLayer* l) {
        eventId=0;traceClosed=false;
        traceOrigin=tickCount;
        geode::log::info("CBF2 B {} {}",attempt,l->m_objects?l->m_objects->count():0u);
    }
    void traceEnd() {
        if (!traceClosed) geode::log::info("CBF2 Z {} {} {}",attempt,tickCount-traceOrigin,eventId);
        traceClosed=true;
    }
#endif
#if CBF_PROFILE
    namespace profile {
        using Clock=std::chrono::steady_clock;
        enum Part { Setup, Collision, Trigger, Restore, Count };
        double us[Count]{};
        struct Scope {
            Part part;
            Clock::time_point start=Clock::now();
            ~Scope(){ us[part]+=std::chrono::duration<double,std::micro>(Clock::now()-start).count(); }
        };
        struct Sample {
            bool dual;
            uint64_t trials=stats.trials;
            Clock::time_point start=Clock::now();
            explicit Sample(bool both):dual(both){ for (double& u:us) u=0; }
            ~Sample() {
                double all=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
                geode::log::info("CBF2 M {} {} {} {} {} {} {}",int(dual),all,us[Setup],us[Collision],
                    us[Trigger],us[Restore],stats.trials-trials);
            }
        };
    }
#define CBF_MEASURE(part) profile::Scope timed##part{profile::part}
#else
#define CBF_MEASURE(part) ((void)0)
#endif


    // A new real edge censors the preceding observation. Never claim it as
    // a save: the undelayed path was simulated, not played in a second world.
    int observeUntil = -1;
    void closeObservation(bool died = false) {
        if (observeUntil < 0) return;
        if (died) ++stats.died;
        else if (tickCount >= observeUntil) ++stats.survived;
        else ++stats.interrupted;
        observeUntil = -1;
    }

    struct ClickTimer {
        ClickTimer() {
            if (++clickTimerDepth == 1) {
                clickStart = std::chrono::steady_clock::now();
            }
        }
        ~ClickTimer() {
            --clickTimerDepth;
        }
    };

    inline double clickMs() {
        return clickTimerDepth > 0
            ? std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - clickStart).count()
            : 0.0;
    }

    inline bool clickOverTime() {
        return clickMs() >= Buffer::budgetMs;
    }

    inline bool clickHardOverTime() {
        return clickMs() >= Buffer::hardBudgetMs;
    }

    float stepScale() {
        float dt = buf.tickLength;
        if (!(dt > 0.05f && dt < 1.f)) {
            return 1.f;
        }
        return std::clamp(TICK / dt, 0.5f, 2.f);
    }

    int st(int ticks240) {
        if (ticks240 <= 0) return ticks240;
        return std::max(1, static_cast<int>(std::lround(ticks240 * stepScale())));
    }

    bool isGhost(PlayerObject* p) {
        return p && (p == buf.ghost1 || p == buf.ghost2);
    }

    float travelCoord(PlayerObject* p) {
        auto pos = p->getPosition();
        return p->m_isSideways ? pos.y : pos.x;
    }

    bool gameHolds(PlayerObject* player) {
        if (!player) return false;
        auto it = player->m_holdingButtons.find(static_cast<int>(PlayerButton::Jump));
        return it != player->m_holdingButtons.end() && it->second;
    }

    void syncHeld(PlayLayer* layer) {
        buf.chan[0].resetPending();
        buf.chan[1].resetPending();
        bool twoPlayer = layer->m_level && layer->m_level->m_twoPlayerMode;
        bool inDual = layer->m_gameState.m_isDualMode && layer->m_player2 != nullptr;
        if (twoPlayer && inDual) {
            bool flip2P = GameManager::get()->getGameVariable("0010");
            PlayerObject* ch0Player = flip2P ? layer->m_player2 : layer->m_player1;
            PlayerObject* ch1Player = flip2P ? layer->m_player1 : layer->m_player2;
            buf.chan[0].realInput = buf.chan[0].appliedInput = gameHolds(ch0Player);
            buf.chan[1].realInput = buf.chan[1].appliedInput = gameHolds(ch1Player);
        } else {
            PlayerObject* active = layer->m_player1;
            if (inDual && layer->m_player1 && layer->m_player1->m_controlsDisabled && !layer->m_player2->m_controlsDisabled) {
                active = layer->m_player2;
            }
            bool h = gameHolds(active);
            buf.chan[0].realInput = buf.chan[0].appliedInput = h;
            buf.chan[1].realInput = buf.chan[1].appliedInput = false;
        }
    }

    // -------------------------------------------------------------------------
    // Nearby movers and a bounded subset of the trigger timeline
    // -------------------------------------------------------------------------
    struct IndexedCollider {
        GameObject* object = nullptr;
        double startX = 0.0;
    };

    struct WatchedEntry {
        GameObject* object = nullptr;
        double x = 0.0, y = 0.0;
        double vx = 0.0, vy = 0.0;
        double pvx = 0.0, pvy = 0.0;
        double rot = 0.0, vrot = 0.0;
        int movedTick = -200;
    };

    struct Mover {
        GameObject* object = nullptr;
        double x = 0.0, y = 0.0, vx = 0.0, vy = 0.0;
        double turn = 0.0;
        double cosTurn = 1.0, sinTurn = 0.0;
        double rotX = 0.0, rotY = 0.0, vrot = 0.0;
        double ax = 0.0, ay = 0.0;
        int accelSteps = 0;
        int curStep = 0;
        double curDx = 0.0, curDy = 0.0;
        double stepVx = 0.0, stepVy = 0.0;
        double syncRadius = 220.0;
        CCPoint node{};
        bool suppressPos = false;
        bool suppressRot = false;
        bool dirty = false;
    };

    enum class TriggerKind : uint8_t { Move, Rotate, Toggle, Spawn, Stop, Unknown };

    struct LevelTrigger {
        EffectGameObject* trigger = nullptr;
        double x = 0.0;
        TriggerKind kind = TriggerKind::Move;
        bool touchTriggered = false;
        CCRect touchRect {};
    };

    struct FiredMove {
        EffectGameObject* trigger = nullptr;
        int tick = 0;
        int targetGroupID = 0;
    };

    struct ScriptedMove {
        TriggerKind kind = TriggerKind::Move;
        int targetGroupID = 0;
        bool touchTriggered = false;
        bool lockPlayerX = false, lockPlayerY = false;
        bool hasCenter = false;
        bool lockRot = false;
        bool on = false;
        bool initArmed = false;
        bool armed = false;
        bool toggled = false;
        bool stopped = false;
        bool fromFired = false;
        int initFireStep = -1;
        int fireStep = -1;
        int delay = 0;
        int easing = 0;
        double x = 0.0;
        CCRect touchRect {};
        double dx = 0.0, dy = 0.0;
        double anchorPlayerX = 0.0, anchorPlayerY = 0.0;
        double angle = 0.0;
        double cx = 0.0, cy = 0.0;
        GameObject* centerObj = nullptr;
        double steps = 0.0;
        double rate = 0.0;
        double from = 0.0;
        CCArray* group = nullptr;

        bool stepActive = false;
        double lockedX = 0.0, lockedY = 0.0;
        bool started = false;
        EffectGameObject* source = nullptr;
        bool spawned = false;
        double stepF = 0.0;
        double stepAngle = 0.0;
        double stepCos = 1.0, stepSin = 0.0;
    };

    struct ScriptedObject {
        GameObject* object = nullptr;
        double x = 0.0, y = 0.0;
        CCPoint node {};
        float rotX = 0.f, rotY = 0.f;
        double syncRadius = 220.0;
        bool mover = false;
        bool activeFiredMove = false;
        bool activeFiredRotate = false;
        bool placed = false, synced = false;
        bool rotated = false;
        uint8_t moveCount = 0;
        uint8_t moves[12] = {};
        double tempX = 0.0, tempY = 0.0;
        double lastX = -1e30, lastY = -1e30, lastSpin = -1e30;
    };

    struct PendingSpawn {
        int group = 0;
        int at = 0;
    };

    constexpr size_t ACTIVE_WATCH_CAP = 160;
    constexpr int SCRIPTED_TRIGGER_LIMIT = 96;
    constexpr int SCRIPTED_OBJECT_LIMIT = 256;

    std::vector<WatchedEntry> watched;
    std::vector<Mover> movers;
    std::vector<IndexedCollider> levelColliders;
    std::vector<IndexedCollider> dynamicColliders;
    std::vector<LevelTrigger> levelTriggers;
    GJBaseGameLayer* indexedLayer = nullptr;
    bool levelIsIndexed = false;

    std::vector<FiredMove> firedMoves;
    std::vector<PendingSpawn> pendingSpawns;
    std::vector<ScriptedMove> scriptedMoves;
    std::vector<ScriptedObject> scriptedObjects;
    bool scriptedHasRotate = false;
    int clickWorldDepth = 0;
    int lastPruneTick = -1;
    size_t dynScanCursor = 0;
    int watchRefresh = -1;
    double lastWatchX[2]{}, lastWatchY[2]{};
    int watchedPlayers = 0;
    int overflowUntil = -1;

    void forgetLevelIndex() {
        watched.clear();
        movers.clear();
        levelColliders.clear();
        dynamicColliders.clear();
        levelTriggers.clear();
        indexedLayer = nullptr;
        levelIsIndexed = false;
        firedMoves.clear();
        pendingSpawns.clear();
        scriptedMoves.clear();
        scriptedObjects.clear();
        scriptedHasRotate = false;
        clickWorldDepth = 0;
        lastPruneTick = -1;
        dynScanCursor = 0;
        watchRefresh = -1;
        watchedPlayers = 0;
        overflowUntil = -1;
    }

    void pruneExpiredTriggers() {
        if (!firedMoves.empty()) {
            float tl = (buf.tickLength > 0.05f && buf.tickLength < 1.f) ? buf.tickLength : TICK;
            std::erase_if(firedMoves, [&](FiredMove const& fm) {
                int elapsed = tickCount - fm.tick;
                return !fm.trigger || elapsed < 0 || elapsed * tl > fm.trigger->m_duration * 60.f + 1.f;
            });
        }
        if (!pendingSpawns.empty()) {
            std::erase_if(pendingSpawns, [](PendingSpawn const& p) { return p.at < tickCount; });
        }
    }

    bool plainTrigger(EffectGameObject* t, bool rotate) {
        if (t->m_targetGroupID <= 0 || t->m_isDynamicMode) return false;
        if (rotate) {
            return t->m_rotationTargetID <= 0 && (t->m_rotationDegrees != 0.f || t->m_times360 != 0);
        }
        if (t->m_useMoveTarget) {
            return t->m_centerGroupID > 0;
        }
        return t->m_lockToPlayerX || t->m_lockToPlayerY || t->m_lockToCameraX || t->m_lockToCameraY ||
               t->m_moveOffset.x != 0.f || t->m_moveOffset.y != 0.f;
    }

    bool plainSpawn(EffectGameObject* t) {
        auto* s = typeinfo_cast<SpawnTriggerGameObject*>(t);
        return s && t->m_targetGroupID > 0 && s->m_delayRange <= 0.f && s->m_remapObjects.empty() && !t->m_spawnOrdered;
    }

    int spawnSteps(EffectGameObject* t, float tickLength) {
        return static_cast<int>(std::lround(std::max(0.f, static_cast<SpawnTriggerGameObject*>(t)->m_spawnDelay) * 60.0 / tickLength));
    }

    void ensureLevelIndexed(GJBaseGameLayer* layer) {
        if (layer == indexedLayer && levelIsIndexed) return;
        unsigned count = layer->m_objects ? layer->m_objects->count() : 0;
        if (count == 0) return;

        indexedLayer = layer;
        levelIsIndexed = true;
        levelColliders.clear();
        dynamicColliders.clear();
        levelTriggers.clear();
        watched.clear();
        dynScanCursor = 0;
        watchRefresh = -1;
        watchedPlayers = 0;
        overflowUntil = -1;

        constexpr uint64_t trackMask = COLLIDING_TYPES | INTERACT_TYPES | STOP_TYPES | SIZE_TYPES;
        levelColliders.reserve(std::min<unsigned>(count / 2 + 64, 16384));
        std::vector<int> moveGroups;

        for (auto* object : CCArrayExt<GameObject*>(layer->m_objects)) {
            if (!object) continue;
            int id = object->m_objectID;
            if (isMoverTriggerID(id)) {
                auto* t = typeinfo_cast<EffectGameObject*>(object);
                if (!t) continue;
                if (t->m_targetGroupID > 0) {
                    moveGroups.push_back(t->m_targetGroupID);
                }
            }
            if (isMoverTriggerID(id) || id == 1049 || id == 1268 || id == 1616) {
                auto* t = typeinfo_cast<EffectGameObject*>(object);
                if (!t) continue;
                if (!t->m_isSpawnTriggered) {
                    bool touch = t->m_isTouchTriggered;
                    CCRect tr = touch ? t->getObjectRect() : CCRect {};
                    if (id == 1049 && t->m_targetGroupID > 0) {
                        levelTriggers.push_back({ t, t->m_positionX, TriggerKind::Toggle, touch, tr });
                    } else if (id == 1616 && t->m_targetGroupID > 0) {
                        levelTriggers.push_back({ t, t->m_positionX, TriggerKind::Stop, touch, tr });
                    } else if (id == 1268 && plainSpawn(t)) {
                        levelTriggers.push_back({ t, t->m_positionX, TriggerKind::Spawn, touch, tr });
                    } else if ((id == 901 || id == 1346) && plainTrigger(t, id == 1346)) {
                        levelTriggers.push_back({ t, t->m_positionX, id == 1346 ? TriggerKind::Rotate : TriggerKind::Move, touch, tr });
                    } else if (t->m_targetGroupID > 0) {
                        levelTriggers.push_back({t, t->m_positionX, TriggerKind::Unknown, touch, tr});
                    }
                }
            }
            if (!object->m_isDecoration && object->m_objectType != GameObjectType::Decoration) {
                auto type = static_cast<unsigned>(object->m_objectType);
                uint64_t bit = type < 64 ? (1ull << type) : 0;
                if ((trackMask & bit) || speedPortalValue(id) > 0.f) {
                    levelColliders.push_back({ object, object->m_positionX });
                }
            }
        }
        std::stable_sort(levelTriggers.begin(), levelTriggers.end(), [](auto const& a, auto const& b) { return a.x < b.x; });
        std::sort(levelColliders.begin(), levelColliders.end(), [](IndexedCollider const& a, IndexedCollider const& b) {
            return a.startX < b.startX;
        });
        std::sort(moveGroups.begin(), moveGroups.end());
        moveGroups.erase(std::unique(moveGroups.begin(), moveGroups.end()), moveGroups.end());
        for (int gid : moveGroups) {
            auto* group = layer->getGroup(gid);
            if (!group) continue;
            for (auto* object : CCArrayExt<GameObject*>(group)) {
                if (!object || object->m_isDecoration || object->m_objectType == GameObjectType::Decoration) continue;
                auto type = static_cast<unsigned>(object->m_objectType);
                uint64_t bit = type < 64 ? (1ull << type) : 0;
                if (!(trackMask & bit) && speedPortalValue(object->m_objectID) <= 0.f) continue;

                dynamicColliders.push_back({ object, object->m_positionX });
            }
        }
        std::sort(dynamicColliders.begin(), dynamicColliders.end(), [](IndexedCollider const& a, IndexedCollider const& b) {
            return std::less<GameObject*>{}(a.object, b.object);
        });
        dynamicColliders.erase(std::unique(dynamicColliders.begin(), dynamicColliders.end(),
            [](IndexedCollider const& a, IndexedCollider const& b) { return a.object == b.object; }), dynamicColliders.end());
    }

    void updateWatched(GJBaseGameLayer* layer) {
        if ((tickCount & 15) == 0 && lastPruneTick != tickCount) {
            lastPruneTick = tickCount;
            pruneExpiredTriggers();
        }
        if (!Buffer::predictMovers || !layer || !layer->m_player1) return;
        ensureLevelIndexed(layer);
        if (levelColliders.empty()) return;

        PlayerObject* players[2] = {layer->m_player1, layer->m_player2};
        int n = layer->m_gameState.m_isDualMode && players[1] ? 2 : 1;
        struct Zone { double x, y, lo, hi, vertical; } zones[2];
        bool refresh = tickCount >= watchRefresh || watchedPlayers != n;
        for (int i = 0; i < n; ++i) {
            auto* p = players[i];
            double x = p->getPositionX(), y = p->getPositionY();
            bool side = p->m_isSideways;
            zones[i] = {x, y, x - (side ? 300 : p->m_isGoingLeft ? 540 : 120),
                              x + (side ? 300 : p->m_isGoingLeft ? 120 : 540), side ? 540. : 320.};
            refresh |= std::abs(x - lastWatchX[i]) > 90 || std::abs(y - lastWatchY[i]) > 100;
        }
        if (refresh) {
            watchRefresh = tickCount + 12;
            watchedPlayers = n;
            auto isInWatchZone = [&](GameObject* obj, double pad) {
                if (!obj || obj->m_isDisabled) return false;
                for (int i = 0; i < n; ++i) {
                    auto& z = zones[i];
                    if (obj->m_positionX >= z.lo-pad && obj->m_positionX <= z.hi+pad &&
                        std::abs(obj->m_positionY-z.y) <= z.vertical+pad) return true;
                }
                return false;
            };
            std::erase_if(watched, [&](auto const& w) { return !isInWatchZone(w.object, 64.); });
            auto track = [&](GameObject* obj) {
                if (!isInWatchZone(obj, 0.)) return;
                for (auto const& w : watched) if (w.object == obj) return;
                watched.push_back({obj, obj->m_positionX, obj->m_positionY, 0.,0.,0.,0.,obj->getRotationX(),0.,-200});
            };
            // Objects in mover groups get first choice of slots before static scenery.
            auto count = dynamicColliders.size();
            for (size_t j = 0; j < std::min<size_t>(count, 384) && watched.size() < ACTIVE_WATCH_CAP; ++j) {
                track(dynamicColliders[dynScanCursor].object);
                if (++dynScanCursor == count) dynScanCursor = 0;
            }
            for (int i = 0; i < n; ++i) {
                auto& z = zones[i];
                lastWatchX[i] = z.x;
                lastWatchY[i] = z.y;
                auto mid = std::lower_bound(levelColliders.begin(), levelColliders.end(), z.x,
                    [](auto const& o, double x) { return o.startX < x; });
                auto l = mid, h = mid;
                size_t cap = n == 2 && i == 0 ? ACTIVE_WATCH_CAP * 2 / 3 : ACTIVE_WATCH_CAP;
                for (int j = 0; j < 300 && watched.size() < cap; ++j) {
                    bool before = l != levelColliders.begin() && (l-1)->startX >= z.lo-160;
                    bool after = h != levelColliders.end() && h->startX <= z.hi+160;
                    if (!before && !after) break;
                    if (!after || (before && z.x-(l-1)->startX < h->startX-z.x)) track((--l)->object);
                    else track((h++)->object);
                }
            }
        }

        for (auto& w : watched) {
            auto* object = w.object;
            double rot = object->getRotationX();
            if (object->m_positionX != w.x || object->m_positionY != w.y || rot != w.rot) {
                bool consecutive = (tickCount - w.movedTick == 1);
                w.pvx = consecutive ? w.vx : 0.0;
                w.pvy = consecutive ? w.vy : 0.0;
                w.vx = object->m_positionX - w.x;
                w.vy = object->m_positionY - w.y;
                w.vrot = std::remainder(rot - w.rot, 360.0);
                w.x = object->m_positionX;
                w.y = object->m_positionY;
                w.rot = rot;
                w.movedTick = tickCount;
            } else if (tickCount - w.movedTick > 1) {
                w.vx = w.vy = w.pvx = w.pvy = w.vrot = 0.0;
            }
        }
    }

    inline double objectSyncRadius(GameObject* obj) {
        double ext = std::max(std::abs(obj->m_width * obj->m_scaleX), std::abs(obj->m_height * obj->m_scaleY));
        return 220.0 + ext * 0.5;
    }

    void collectMoversOnce() {
        movers.clear();
        if (!Buffer::predictMovers) return;
        for (auto const& w : watched) {
            if ((w.vx != 0.0 || w.vy != 0.0 || w.vrot != 0.0) && tickCount - w.movedTick <= 1) {
                auto* object = w.object;
                Mover m;
                m.object = object;
                m.node = object->getPosition();
                m.x = object->m_positionX;
                m.y = object->m_positionY;
                m.vx = w.vx;
                m.vy = w.vy;
                m.stepVx = w.vx;
                m.stepVy = w.vy;
                m.syncRadius = objectSyncRadius(object);
                double speed = std::hypot(w.vx, w.vy);
                double prev = std::hypot(w.pvx, w.pvy);
                if (speed > 1e-6 && prev > 1e-6) {
                    double turn = std::remainder(std::atan2(w.vy, w.vx) - std::atan2(w.pvy, w.pvx), 6.283185307179586);
                    double ratio = speed / prev;
                    if (std::abs(turn) > 1e-4 && std::abs(turn) < 0.5 && ratio > 0.8 && ratio < 1.25) {
                        m.turn = turn;
                        m.cosTurn = std::cos(turn);
                        m.sinTurn = std::sin(turn);
                    } else if (std::abs(turn) <= 1e-4 && std::abs(ratio - 1.0) > 1e-3 && ratio > 0.5 && ratio < 2.0) {
                        m.ax = w.vx - w.pvx;
                        m.ay = w.vy - w.pvy;
                        double along = (m.ax * w.vx + m.ay * w.vy) / speed;
                        double steps = along < 0.0 ? speed / -along : 2.0 * speed / along;
                        m.accelSteps = static_cast<int>(std::min(steps, 1000.0));
                    }
                }
                m.rotX = object->getRotationX();
                m.rotY = object->getRotationY();
                m.vrot = w.vrot;
                movers.push_back(m);
            }
        }
    }

    inline bool nearGhost(double x, double y, double gx, double gy, double radius) {
        if (std::abs(x - gx) <= radius && std::abs(y - gy) <= radius) return true;
        return buf.simSecond && buf.ghost2 &&
            std::abs(x - buf.ghost2->getPositionX()) <= radius &&
            std::abs(y - buf.ghost2->getPositionY()) <= radius;
    }

    void placeMovers(int steps, double ghostX = 0.0, double ghostY = 0.0) {
        for (auto& m : movers) {
            if (steps == 0) {
                m.curStep = 0;
                m.curDx = 0.0;
                m.curDy = 0.0;
                m.stepVx = m.vx;
                m.stepVy = m.vy;
                if (!m.dirty) continue;
                m.dirty = false;
                if (m.vrot != 0.0 && !m.suppressRot) {
                    m.object->setRotationX(static_cast<float>(m.rotX));
                    m.object->setRotationY(static_cast<float>(m.rotY));
                }
                if (!m.suppressPos) {
                    m.object->setPosition(m.node);
                    m.object->m_positionX = m.x;
                    m.object->m_positionY = m.y;
                }
                m.object->setObjectRectDirty(true);
                m.object->m_isOrientedBoxDirty = true;
                continue;
            }

            if (m.suppressPos && m.suppressRot) {
                continue;
            }

            double x = m.x;
            double y = m.y;
            if (!m.suppressPos) {
                x = m.x + m.vx * steps;
                y = m.y + m.vy * steps;
                if (m.accelSteps > 0) {
                    int n = std::min(steps, m.accelSteps);
                    double grow = 0.5 * n * (n + 1);
                    x = m.x + m.vx * steps + m.ax * (grow + static_cast<double>(n) * (steps - n));
                    y = m.y + m.vy * steps + m.ay * (grow + static_cast<double>(n) * (steps - n));
                } else if (m.turn != 0.0) {
                    if (steps == m.curStep + 1) {
                        double nvx = m.stepVx * m.cosTurn - m.stepVy * m.sinTurn;
                        double nvy = m.stepVx * m.sinTurn + m.stepVy * m.cosTurn;
                        m.stepVx = nvx;
                        m.stepVy = nvy;
                        m.curDx += nvx;
                        m.curDy += nvy;
                        m.curStep = steps;
                    } else {
                        m.curDx = 0.0;
                        m.curDy = 0.0;
                        m.stepVx = m.vx;
                        m.stepVy = m.vy;
                        for (int s = 0; s < steps; ++s) {
                            double nvx = m.stepVx * m.cosTurn - m.stepVy * m.sinTurn;
                            double nvy = m.stepVx * m.sinTurn + m.stepVy * m.cosTurn;
                            m.stepVx = nvx;
                            m.stepVy = nvy;
                            m.curDx += nvx;
                            m.curDy += nvy;
                        }
                        m.curStep = steps;
                    }
                    x = m.x + m.curDx;
                    y = m.y + m.curDy;
                }
                m.object->m_positionX = x;
                m.object->m_positionY = y;
            }

            m.object->setObjectRectDirty(true);
            m.object->m_isOrientedBoxDirty = true;
            m.dirty = true;

            if (nearGhost(x, y, ghostX, ghostY, m.syncRadius)) {
                if (m.vrot != 0.0 && !m.suppressRot) {
                    double spun = m.vrot * steps;
                    m.object->setRotationX(static_cast<float>(m.rotX + spun));
                    m.object->setRotationY(static_cast<float>(m.rotY + spun));
                }
                if (!m.suppressPos) {
                    m.object->setPosition({ static_cast<float>(x), static_cast<float>(y) });
                }
            }
        }
    }

    double easeMove(int type, double rate, double t) {
        constexpr double PI = 3.141592653589793;
        t = std::clamp(t, 0.0, 1.0);
        if (t <= 0.0 || t >= 1.0) return t;
        rate = rate > 0.0 ? rate : 2.0;
        auto bounce = [](double u) {
            if (u < 1.0 / 2.75) return 7.5625 * u * u;
            if (u < 2.0 / 2.75) { u -= 1.5 / 2.75; return 7.5625 * u * u + 0.75; }
            if (u < 2.5 / 2.75) { u -= 2.25 / 2.75; return 7.5625 * u * u + 0.9375; }
            u -= 2.625 / 2.75;
            return 7.5625 * u * u + 0.984375;
        };
        double period = (rate > 0.0 && rate < 2.0) ? rate : 0.3;
        double s = period / 4.0;
        constexpr double BACK = 1.70158;
        switch (type) {
            case 1: {
                double u = t * 2.0;
                return u < 1.0 ? 0.5 * std::pow(u, rate) : 1.0 - 0.5 * std::pow(2.0 - u, rate);
            }
            case 2: return std::pow(t, rate);
            case 3: return std::pow(t, 1.0 / rate);
            case 4: {
                double u = t * 2.0 - 1.0;
                return u < 0.0 ? -0.5 * std::pow(2.0, 10.0 * u) * std::sin((u - s) * 2.0 * PI / period)
                               : std::pow(2.0, -10.0 * u) * std::sin((u - s) * 2.0 * PI / period) * 0.5 + 1.0;
            }
            case 5: {
                double u = t - 1.0;
                return -std::pow(2.0, 10.0 * u) * std::sin((u - s) * 2.0 * PI / period);
            }
            case 6: return std::pow(2.0, -10.0 * t) * std::sin((t - s) * 2.0 * PI / period) + 1.0;
            case 7: return t < 0.5 ? (1.0 - bounce(1.0 - t * 2.0)) * 0.5 : bounce(t * 2.0 - 1.0) * 0.5 + 0.5;
            case 8: return 1.0 - bounce(1.0 - t);
            case 9: return bounce(t);
            case 10: {
                double u = t * 2.0;
                return u < 1.0 ? 0.5 * std::pow(2.0, 10.0 * (u - 1.0)) : 0.5 * (2.0 - std::pow(2.0, -10.0 * (u - 1.0)));
            }
            case 11: return std::pow(2.0, 10.0 * (t - 1.0));
            case 12: return 1.0 - std::pow(2.0, -10.0 * t);
            case 13: return -0.5 * (std::cos(PI * t) - 1.0);
            case 14: return 1.0 - std::cos(t * PI / 2.0);
            case 15: return std::sin(t * PI / 2.0);
            case 16: {
                double o = BACK * 1.525;
                double u = t * 2.0;
                if (u < 1.0) return u * u * ((o + 1.0) * u - o) / 2.0;
                u -= 2.0;
                return u * u * ((o + 1.0) * u + o) / 2.0 + 1.0;
            }
            case 17: return t * t * ((BACK + 1.0) * t - BACK);
            case 18: {
                double u = t - 1.0;
                return u * u * ((BACK + 1.0) * u + BACK) + 1.0;
            }
            default: return t;
        }
    }

    GameObject* groupParentOf(GJBaseGameLayer* layer, int group) {
        if (group <= 0 || !layer->m_parentGroupsDict) return nullptr;
        return typeinfo_cast<GameObject*>(layer->m_parentGroupsDict->objectForKey(group));
    }

    GameObject* firstOrParentOfGroup(GJBaseGameLayer* layer, int group) {
        if (group <= 0) return nullptr;
        if (auto* p = groupParentOf(layer, group)) return p;
        auto* arr = layer->getGroup(group);
        if (arr && arr->count() > 0) {
            return static_cast<GameObject*>(arr->objectAtIndex(0));
        }
        return nullptr;
    }

    bool fillMove(GJBaseGameLayer* layer, EffectGameObject* t, TriggerKind kind, float tickLength, ScriptedMove& m) {
        m.kind = kind;
        m.targetGroupID = t->m_targetGroupID;
        m.steps = t->m_duration * 60.0 / tickLength;
        m.easing = static_cast<int>(t->m_easingType);
        m.rate = t->m_easingRate;
        if (kind == TriggerKind::Move) {
            if (t->m_useMoveTarget) {
                auto* src = firstOrParentOfGroup(layer, t->m_targetGroupID);
                auto* dst = firstOrParentOfGroup(layer, t->m_centerGroupID);
                if (!src || !dst) return false;
                m.dx = dst->m_positionX - src->m_positionX;
                m.dy = dst->m_positionY - src->m_positionY;
            } else {
                m.dx = t->m_moveOffset.x;
                m.dy = t->m_moveOffset.y;
            }
            m.lockPlayerX = t->m_lockToPlayerX || t->m_lockToCameraX;
            m.lockPlayerY = t->m_lockToPlayerY;
            return true;
        }
        m.angle = t->m_rotationDegrees + 360.0 * t->m_times360;
        m.lockRot = t->m_lockObjectRotation;
        GameObject* pivot = (t->m_centerGroupID > 0)
            ? firstOrParentOfGroup(layer, t->m_centerGroupID)
            : groupParentOf(layer, t->m_targetGroupID);
        if (pivot) {
            m.hasCenter = true;
            m.centerObj = pivot;
            m.cx = pivot->m_positionX;
            m.cy = pivot->m_positionY;
        }
        return true;
    }

    // Simulation-only group overrides. No linear search through every disabled
    // member for every collider. Old generations never dereference stale pointers.
    struct GroupOverrides {
        struct Slot { GameObject* key; uint32_t epoch; int state; };
        std::array<Slot, 2048> slots{};
        uint32_t epoch = 1;
        int count = 0;
        void clear() {
            count = 0;
            if (++epoch == 0) { slots.fill({}); epoch = 1; }
        }
        Slot& slot(GameObject* obj) {
            auto x = reinterpret_cast<uintptr_t>(obj) >> 3;
            size_t i = ((x ^ (x >> 11)) * 2654435761u) & (slots.size()-1);
            while (slots[i].epoch == epoch && slots[i].key != obj)
                i = (i+1) & (slots.size()-1);
            return slots[i];
        }
        int get(GameObject* obj) {
            if (!count) return 0;
            auto& s = slot(obj);
            return s.epoch == epoch ? s.state : 0;
        }
        bool set(GameObject* obj, bool on) {
            auto& s = slot(obj);
            if (s.epoch != epoch) {
                if (count >= 1024) return false;
                ++count;
                s = {obj, epoch, 0};
            }
            s.state = on ? 1 : -1;
            return true;
        }
    } overrides;

    void simToggle(CCArray* group, bool on) {
        if (!group) return;
        int seen = 0;
        for (auto* object : CCArrayExt<GameObject*>(group)) {
            if (!object || object->m_isDecoration) continue;
            if (++seen > 1024 || !overrides.set(object, on)) { buf.incomplete = true; return; }
            if (on && object->m_isGroupDisabled && !vecContains(buf.simEnabled, object))
                buf.simEnabled.push_back(object);
        }
    }

    void collectScriptedOnce(GJBaseGameLayer* layer, PlayerObject* refPlayer, int maxTotalTicks) {
        scriptedMoves.clear();
        scriptedObjects.clear();
        scriptedHasRotate = false;
        if (!Buffer::predictTriggers || !refPlayer) return;
        if (tickCount <= overflowUntil) { buf.incomplete = true; return; }
        ensureLevelIndexed(layer);
        if (firedMoves.empty() && pendingSpawns.empty() && levelTriggers.empty()) return;
        if (clickMs() > Buffer::budgetMs * 0.25) { buf.incomplete = true; return; }

        bool goingLeft = refPlayer->m_isGoingLeft;
        double px = refPlayer->getPositionX();
        double py = refPlayer->getPositionY();
        double speedStep = std::max(static_cast<double>(std::abs(buf.tickDeltaCoord[refPlayer == layer->m_player2 ? 1 : 0])), 2.2);
        double reach = (maxTotalTicks + 4) * speedStep + 35.0;
        float tickLength = (buf.tickLength > 0.05f && buf.tickLength < 1.f) ? buf.tickLength : TICK;

        double pathMinX = goingLeft ? (px - reach - 60.0) : (px - 60.0);
        double pathMaxX = goingLeft ? (px + 60.0) : (px + reach + 60.0);
        auto* partner = (layer->m_gameState.m_isDualMode && refPlayer == layer->m_player1)
            ? layer->m_player2 : nullptr;
        double otherY = partner ? partner->getPositionY() : py;
        if (partner) {
            double ox = partner->getPositionX();
            double reach2 = (maxTotalTicks+4)*std::max(2.2,static_cast<double>(std::abs(buf.tickDeltaCoord[1]))) + 35.;
            pathMinX = std::min(pathMinX,ox - (partner->m_isGoingLeft ? reach2 : 0.) - 60.);
            pathMaxX = std::max(pathMaxX,ox + (partner->m_isGoingLeft ? 0. : reach2) + 60.);
        }
        double pathMinY = std::min(py, otherY) - 280.0;
        double pathMaxY = std::max(py, otherY) + 280.0;

        if (refPlayer->m_isSideways || (partner && partner->m_isSideways)) {
            pathMinX -= 260.; pathMaxX += 260.;
            pathMinY -= reach; pathMaxY += reach;
        }
        int totalGroupInspected = 0;
        int totalChainVisited = 0;

        auto nearPath = [&](GameObject* object, ScriptedMove const& m) {
            if (m.lockPlayerX || m.lockPlayerY) {
                return object->m_positionX >= pathMinX-340. && object->m_positionX <= pathMaxX+340. &&
                    object->m_positionY >= pathMinY && object->m_positionY <= pathMaxY;
            }
            double x = object->m_positionX, y = object->m_positionY;
            double x0 = x, x1 = x, y0 = y, y1 = y;
            if (m.kind == TriggerKind::Move) {
                x0 = std::min(x, x + m.dx); x1 = std::max(x, x + m.dx);
                y0 = std::min(y, y + m.dy); y1 = std::max(y, y + m.dy);
            } else if (m.hasCenter) {
                double r = std::hypot(x - m.cx, y - m.cy) + 60.0;
                x0 = m.cx - r; x1 = m.cx + r;
                y0 = m.cy - r; y1 = m.cy + r;
            }
            double halfExt = 55.0 + 0.5 * std::max(std::abs(object->m_width * object->m_scaleX), std::abs(object->m_height * object->m_scaleY));
            return x1 + halfExt >= pathMinX && x0 - halfExt <= pathMaxX && y1 + halfExt >= pathMinY && y0 - halfExt <= pathMaxY;
        };

        auto findOrAddScriptedObj = [&](GameObject* object) -> ScriptedObject* {
            for (auto& so : scriptedObjects) {
                if (so.object == object) return &so;
            }
            if (scriptedObjects.size() >= SCRIPTED_OBJECT_LIMIT) { buf.incomplete = true; return nullptr; }
            bool isMover = std::any_of(movers.begin(), movers.end(), [&](Mover const& mv) { return mv.object == object; });
            scriptedObjects.push_back({ object, object->m_positionX, object->m_positionY, object->getPosition(),
                object->getRotationX(), object->getRotationY(), objectSyncRadius(object), isMover });
            return &scriptedObjects.back();
        };

        EffectGameObject* chainOrigin = nullptr;
        auto addMove = [&](EffectGameObject* t, double x, TriggerKind kind, bool armed, int when, bool touch, CCRect const& tr, bool active = false) {
            if (static_cast<int>(scriptedMoves.size()) >= SCRIPTED_TRIGGER_LIMIT ||
                totalGroupInspected > 650 || clickMs() > Buffer::budgetMs * 0.24) {
                buf.incomplete = true;
                return;
            }
            int elapsed = active ? -when : -1;

            ScriptedMove m;
            m.source = chainOrigin ? chainOrigin : t;
            m.spawned = t->m_isSpawnTriggered && !chainOrigin;
            m.kind = kind;
            m.targetGroupID = t->m_targetGroupID;
            m.x = x;
            m.touchTriggered = touch;
            m.touchRect = tr;
            m.initArmed = armed;
            m.armed = armed;
            m.fromFired = active;
            m.initFireStep = armed ? when : -1;
            m.fireStep = m.initFireStep;
            m.delay = armed ? 0 : when;
            m.anchorPlayerX = px;
            m.anchorPlayerY = py;

            if (kind == TriggerKind::Stop || kind == TriggerKind::Unknown) {
                scriptedMoves.push_back(m);
                return;
            }

            auto* group = layer->getGroup(t->m_targetGroupID);
            if (!group || group->count() == 0) return;

            if (kind == TriggerKind::Toggle) {
                m.group = group;
                m.on = t->m_activateGroup;
                scriptedMoves.push_back(m);
                return;
            }
            if (!fillMove(layer, t, kind, tickLength, m)) {
                buf.incomplete = true;
                return;
            }
            if (elapsed >= 0) {
                if (m.steps < 0.5 || elapsed >= m.steps) return;
                m.from = easeMove(m.easing, m.rate, elapsed / m.steps);
            }
            uint8_t moveIdx = static_cast<uint8_t>(scriptedMoves.size());
            bool any = false;
            int groupSeen = 0;
            for (auto* object : CCArrayExt<GameObject*>(group)) {
                if (!object || ++groupSeen > 128 || ++totalGroupInspected > 650) { buf.incomplete = true; break; }
                if (object == t || object->m_isDecoration || object->m_objectType == GameObjectType::Decoration || !nearPath(object, m)) {
                    continue;
                }
                if (auto* so = findOrAddScriptedObj(object)) {
                    if (so->moveCount >= 12) { buf.incomplete = true; return; }
                    so->moves[so->moveCount++] = moveIdx;
                    if (m.fromFired) {
                        if (kind == TriggerKind::Move) so->activeFiredMove = true;
                        else if (kind == TriggerKind::Rotate) so->activeFiredRotate = true;
                    }
                    any = true;
                }
            }
            if (any) {
                if (kind == TriggerKind::Rotate) scriptedHasRotate = true;
                scriptedMoves.push_back(m);
            }
        };

        for (auto const& fm : firedMoves) {
            auto* t = fm.trigger;
            if (!t) continue;
            int elapsed = tickCount - fm.tick;
            if (elapsed < 0 || elapsed * tickLength > t->m_duration * 60.f + 1.f) {
                continue;
            }
            bool rotate = (t->m_objectID == 1346);
            if (!plainTrigger(t,rotate)) { buf.incomplete=true; return; }
            {
                addMove(t, 0.0, rotate ? TriggerKind::Rotate : TriggerKind::Move, true, -elapsed, false, {}, true);
            }
        }

        auto spawnChain = [&](auto&& self, int groupID, double x, bool armed, int when, int depth, bool touch, CCRect const& tr) -> void {
            if (when > maxTotalTicks) return;
            if (depth > 10 || totalChainVisited > 160 || totalGroupInspected > 650 ||
                static_cast<int>(scriptedMoves.size()) >= SCRIPTED_TRIGGER_LIMIT ||
                clickMs() > Buffer::budgetMs * 0.24) {
                buf.incomplete = true;
                return;
            }
            auto* group = layer->getGroup(groupID);
            if (!group) return;
            int seen = 0;
            for (auto* object : CCArrayExt<GameObject*>(group)) {
                if (!object || ++seen > 64 || ++totalChainVisited > 160) { buf.incomplete = true; break; }
                if (static_cast<int>(scriptedMoves.size()) >= SCRIPTED_TRIGGER_LIMIT) { buf.incomplete = true; break; }
                int id = object->m_objectID;
                if (!isMoverTriggerID(id) && id != 1049 && id != 1268 && id != 1616) continue;
                auto* c = typeinfo_cast<EffectGameObject*>(object);
                if (!c) { buf.incomplete = true; return; }
                if (!c->m_isSpawnTriggered) continue;
                if (id == 1268) {
                    if (!plainSpawn(c)) { buf.incomplete = true; return; }
                    self(self, c->m_targetGroupID, x, armed, when + spawnSteps(c, tickLength), depth + 1, touch, tr);
                } else if (id == 1049) {
                    if (c->m_targetGroupID > 0) addMove(c, x, TriggerKind::Toggle, armed, when, touch, tr);
                } else if (id == 1616) {
                    if (c->m_targetGroupID > 0) addMove(c, x, TriggerKind::Stop, armed, when, touch, tr);
                } else if ((id==901 || id==1346) && plainTrigger(c, id == 1346)) {
                    addMove(c, x, id == 1346 ? TriggerKind::Rotate : TriggerKind::Move, armed, when, touch, tr);
                } else {
                    buf.incomplete = true;
                    return;
                }
            }
        };

        if (!pendingSpawns.empty()) {
            for (auto const& p : pendingSpawns) {
                if (p.at >= tickCount) {
                    spawnChain(spawnChain, p.group, 0.0, true, p.at - tickCount, 0, false, {});
                }
            }
        }

        double trigMinX = goingLeft ? (px - reach) : (px - 2.0);
        double trigMaxX = goingLeft ? (px + 2.0) : (px + reach);
        auto it = std::lower_bound(levelTriggers.begin(), levelTriggers.end(), pathMinX,
            [](auto const& m, double x) { return m.x < x; });
        for (; it != levelTriggers.end() && it->x <= pathMaxX; ++it) {
            if (!it->touchTriggered && (it->x < trigMinX || it->x > trigMaxX)) continue;
            if (static_cast<int>(scriptedMoves.size()) >= SCRIPTED_TRIGGER_LIMIT ||
                totalGroupInspected > 650 || clickMs() > Buffer::budgetMs * 0.24) {
                buf.incomplete = true;
                break;
            }
            if (it->trigger->m_activated && !it->trigger->m_isMultiTriggered) continue;
            if (std::any_of(firedMoves.begin(), firedMoves.end(), [&](auto const& active) {
                return active.trigger == it->trigger;
            })) continue;
            CCRect touch = it->touchTriggered ? it->trigger->getObjectRect() : CCRect{};
            if (it->kind == TriggerKind::Spawn) {
                chainOrigin = it->trigger;
                spawnChain(spawnChain, it->trigger->m_targetGroupID, it->x, false, spawnSteps(it->trigger, tickLength), 0, it->touchTriggered, touch);
                chainOrigin = nullptr;
            } else {
                addMove(it->trigger, it->x, it->kind, false, 0, it->touchTriggered, touch);
            }
        }

        if (scriptedMoves.empty()) {
            scriptedObjects.clear();
            scriptedHasRotate = false;
            return;
        }

        // Do not extrapolate movement twice when an active trigger drives the object.
        for (auto const& so : scriptedObjects) {
            if (!so.mover || (!so.activeFiredMove && !so.activeFiredRotate)) continue;
            for (auto& mv : movers) {
                if (mv.object == so.object) {
                    if (so.activeFiredMove) mv.suppressPos = true;
                    if (so.activeFiredRotate) mv.suppressRot = true;
                    break;
                }
            }
        }
    }

    inline void resetScriptedForRun(double ghostStartX, double ghostStartY) {
        for (auto& m : scriptedMoves) {
            m.armed = m.initArmed;
            m.fireStep = m.initFireStep;
            m.toggled = false;
            m.stopped = false;
            m.started = false;
            m.lockedX = m.lockedY = 0.;
            m.stepActive = false;
            if (m.centerObj) {
                m.cx = m.centerObj->m_positionX;
                m.cy = m.centerObj->m_positionY;
            }
            if (m.armed && (m.lockPlayerX || m.lockPlayerY)) {
                m.anchorPlayerX = ghostStartX;
                m.anchorPlayerY = ghostStartY;
            }
        }
    }

    inline void restoreScriptedRunPositions() {
        for (auto& o : scriptedObjects) {
            if (o.placed) {
                o.object->setPosition(o.node);
                o.object->m_positionX = o.x;
                o.object->m_positionY = o.y;
                if (o.rotated) {
                    o.object->setRotationX(o.rotX);
                    o.object->setRotationY(o.rotY);
                    o.rotated = false;
                }
                o.object->setObjectRectDirty(true);
                o.object->m_isOrientedBoxDirty = true;
            }
            o.placed = o.synced = false;
            o.lastX = o.lastY = o.lastSpin = -1e30;
        }
    }

    void fireScripted(PlayerObject* g1, PlayerObject* g2, bool second, int tick) {
        double gx = g1->getPositionX();
        double gy = g1->getPositionY();
        bool left = g1->m_isGoingLeft;
        bool haveRects = false;
        CCRect r1, r2;
        int nextStep = tick + 1;

        for (size_t i = 0; i < scriptedMoves.size(); ++i) {
            auto& m = scriptedMoves[i];
            if (!m.armed) {
                if (m.source && !m.spawned) {
                    int state = overrides.get(m.source);
                    if (state < 0 || (!state && m.source->m_isGroupDisabled) || m.source->m_isDisabled) continue;
                }
                bool reached = false;
                if (m.touchTriggered) {
                    if (!haveRects) {
                        r1 = g1->getObjectRect();
                        if (second && g2) r2 = g2->getObjectRect();
                        haveRects = true;
                    }
                    auto area = m.source && !m.spawned ? m.source->getObjectRect() : m.touchRect;
                    reached = r1.intersectsRect(area) || (second && g2 && r2.intersectsRect(area));
                } else {
                    reached = left ? (gx <= m.x) : (gx >= m.x);
                }
                if (reached) {
                    m.armed = true;
                    m.fireStep = tick + m.delay;
                    m.anchorPlayerX = gx;
                    m.anchorPlayerY = gy;
                }
            }
            if (m.kind == TriggerKind::Unknown) {
                if (m.armed && tick >= m.fireStep) buf.incomplete = true;
                continue;
            }
            if (m.kind == TriggerKind::Stop) {
                if (m.armed && !m.stopped && tick >= m.fireStep) {
                    m.stopped = true;
                    for (size_t j = 0; j < scriptedMoves.size(); ++j) {
                        if (j == i) continue;
                        auto& other = scriptedMoves[j];
                        if (other.armed && other.fireStep <= tick && other.targetGroupID == m.targetGroupID &&
                            (other.kind == TriggerKind::Move || other.kind == TriggerKind::Rotate)) {
                            other.stopped = true;
                            // Keep the accumulated transform; a stop must not
                            // return a mover to its original position.
                        }
                    }
                }
                m.stepActive = false;
                continue;
            }
            if (m.kind == TriggerKind::Toggle) {
                if (m.armed && !m.toggled && tick >= m.fireStep && m.group) {
                    m.toggled = true;
                    simToggle(m.group, m.on);
                }
                m.stepActive = false;
                continue;
            }

            if (m.stopped) {
                continue;
            }

            bool instantReady = (m.steps < 0.5 && tick >= m.fireStep);
            if (!m.armed || (!instantReady && nextStep <= m.fireStep)) {
                m.stepActive = false;
                continue;
            }
            if (!m.started) {
                m.started = true;
                m.anchorPlayerX = gx;
                m.anchorPlayerY = gy;
            }
            int elapsed = nextStep - m.fireStep;
            m.stepF = (m.steps < 0.5 ? 1.0 : easeMove(m.easing, m.rate, elapsed / m.steps)) - m.from;
            if (m.steps >= 0.5 && elapsed <= m.steps) {
                if (m.lockPlayerX) m.lockedX = gx - m.anchorPlayerX;
                if (m.lockPlayerY) m.lockedY = gy - m.anchorPlayerY;
            }
            if (m.stepF == 0. && m.lockedX == 0. && m.lockedY == 0.) {
                m.stepActive = false;
                continue;
            }
            m.stepActive = true;
            if (m.kind == TriggerKind::Rotate) {
                m.stepAngle = m.angle * m.stepF;
                if (m.hasCenter) {
                    double th = -m.stepAngle * 3.141592653589793 / 180.0;
                    m.stepCos = std::cos(th);
                    m.stepSin = std::sin(th);
                }
            }
        }
    }

    void placeScripted(double ghostX, double ghostY) {
        if (!scriptedHasRotate) {
            for (auto& o : scriptedObjects) {
                double x = (o.mover && !o.activeFiredMove) ? o.object->m_positionX : o.x;
                double y = (o.mover && !o.activeFiredMove) ? o.object->m_positionY : o.y;
                bool any = false;
                for (uint8_t idx = 0; idx < o.moveCount; ++idx) {
                    auto const& m = scriptedMoves[o.moves[idx]];
                    if (!m.stepActive) continue;
                    any = true;
                    if (m.kind == TriggerKind::Move) {
                        x += m.dx * m.stepF + m.lockedX;
                        y += m.dy * m.stepF + m.lockedY;
                    }
                }
                if (!any && !o.placed) continue;
                if (o.synced && !(o.mover && !o.activeFiredMove) && x == o.lastX && y == o.lastY) continue;
                o.lastX = x;
                o.lastY = y;
                o.object->m_positionX = x;
                o.object->m_positionY = y;
                o.object->setObjectRectDirty(true);
                o.object->m_isOrientedBoxDirty = true;
                o.placed = true;

                if ((o.synced = nearGhost(x, y, ghostX, ghostY, o.syncRadius))) {
                    o.object->setPosition({ static_cast<float>(x), static_cast<float>(y) });
                }
            }
            return;
        }

        // Pass 1: Apply translations & update pivot m_positionX/Y before evaluating rotations
        for (auto& o : scriptedObjects) {
            double x = (o.mover && !o.activeFiredMove) ? o.object->m_positionX : o.x;
            double y = (o.mover && !o.activeFiredMove) ? o.object->m_positionY : o.y;
            for (uint8_t idx = 0; idx < o.moveCount; ++idx) {
                auto const& m = scriptedMoves[o.moves[idx]];
                if (!m.stepActive || m.kind != TriggerKind::Move) continue;
                x += m.dx * m.stepF + m.lockedX;
                y += m.dy * m.stepF + m.lockedY;
            }
            o.tempX = x;
            o.tempY = y;
            o.object->m_positionX = x;
            o.object->m_positionY = y;
        }

        for (auto& m : scriptedMoves) {
            if (m.stepActive && m.kind == TriggerKind::Rotate && m.hasCenter && m.centerObj) {
                m.cx = m.centerObj->m_positionX;
                m.cy = m.centerObj->m_positionY;
            }
        }

        // Pass 2: Apply rotations around live pivots & sync transforms
        for (auto& o : scriptedObjects) {
            double x = o.tempX;
            double y = o.tempY;
            double spin = 0.0;
            bool any = false;
            for (uint8_t idx = 0; idx < o.moveCount; ++idx) {
                auto const& m = scriptedMoves[o.moves[idx]];
                if (!m.stepActive) continue;
                any = true;
                if (m.kind == TriggerKind::Rotate) {
                    if (m.hasCenter) {
                        double rx = x - m.cx, ry = y - m.cy;
                        x = m.cx + rx * m.stepCos - ry * m.stepSin;
                        y = m.cy + rx * m.stepSin + ry * m.stepCos;
                    }
                    if (!m.lockRot) {
                        spin += m.stepAngle;
                    }
                }
            }
            if (!any && !o.placed) continue;
            if (o.synced && !o.mover && x == o.lastX && y == o.lastY && spin == o.lastSpin) {
                // Pass one temporarily replaced the rotated coordinates.
                o.object->m_positionX = x;
                o.object->m_positionY = y;
                continue;
            }
            o.lastX = x;
            o.lastY = y;
            o.lastSpin = spin;
            o.object->m_positionX = x;
            o.object->m_positionY = y;
            o.object->setObjectRectDirty(true);
            o.object->m_isOrientedBoxDirty = true;
            o.placed = true;

            if ((o.synced = nearGhost(x, y, ghostX, ghostY, o.syncRadius))) {
                o.object->setPosition({ static_cast<float>(x), static_cast<float>(y) });
                if (spin != 0.0 || o.rotated) {
                    o.object->setRotationX(static_cast<float>(o.rotX + spin));
                    o.object->setRotationY(static_cast<float>(o.rotY + spin));
                    o.rotated = true;
                }
            }
        }
    }

    struct ScopedClickWorld {
        ScopedClickWorld(PlayLayer* layer, PlayerObject* p1, int maxTicks) {
            if (++clickWorldDepth == 1) {
                CBF_MEASURE(Setup);
                collectMoversOnce();
                collectScriptedOnce(layer, p1, maxTicks);
            }
        }
        ~ScopedClickWorld() {
            if (--clickWorldDepth == 0) {
                if (!scriptedObjects.empty()) restoreScriptedRunPositions();
                if (!movers.empty()) placeMovers(0);
                movers.clear();
                scriptedObjects.clear();
                scriptedMoves.clear();
                scriptedHasRotate = false;
            }
        }
    };

    // -------------------------------------------------------------------------
    // Ghost Lifecycle, State Copy & Portal Transitions
    // -------------------------------------------------------------------------
    void dropGhosts() {
        for (auto** g : { &buf.ghost1, &buf.ghost2 }) {
            if (*g) {
                (*g)->removeFromParentAndCleanup(true);
                (*g)->release();
                *g = nullptr;
            }
        }
        if (buf.ghostLayer) {
            buf.ghostLayer->removeAllChildrenWithCleanup(true);
            buf.ghostLayer->release();
            buf.ghostLayer = nullptr;
        }
        buf.simulating = false;
        buf.injecting = false;
        buf.ghostNeedsModeRestore1 = false;
        buf.ghostNeedsModeRestore2 = false;
        buf.ghostNeedsScaleRestore1 = false;
        buf.ghostNeedsScaleRestore2 = false;
        buf.tickLength = TICK;
        buf.tickDeltaCoord[0] = buf.tickDeltaCoord[1] = 0.f;
        buf.updatingPlayer = -1;
        buf.resetting = false;
        buf.owner = nullptr;
        forgetLevelIndex();
        buf.chan[0].fullReset();
        buf.chan[1].fullReset();
    }

    PlayerObject* makeGhost(PlayLayer* layer) {
        if (!buf.ghostLayer) {
            buf.ghostLayer = CCLayer::create();
            if (!buf.ghostLayer) return nullptr;
            buf.ghostLayer->retain();
        }
        auto* ghost = PlayerObject::create(1, 1, layer, buf.ghostLayer, true);
        if (!ghost) return nullptr;
        ghost->retain();
        ghost->setPosition(CCPoint(0.f, 105.f));
        ghost->setVisible(false);
        ghost->stopParticles();
        if (ghost->m_waveTrail) ghost->m_waveTrail->setVisible(false);
        if (ghost->m_regularTrail) ghost->m_regularTrail->setVisible(false);
        buf.ghostLayer->addChild(ghost);
        return ghost;
    }

    void sweepGhostLayer() {
        if (!buf.ghostLayer) return;
        auto* children = buf.ghostLayer->getChildren();
        while (children && children->count() > buf.ghostLayerBase) {
            auto* node = static_cast<CCNode*>(children->lastObject());
            buf.ghostLayer->removeChild(node, true);
        }
    }

    void sendButton(PlayLayer* layer, int chIdx, bool down) {
        buf.injecting = true;
        buf.chan[chIdx].appliedInput = down;
        layer->handleButton(down, 1, chIdx == 0);
        buf.injecting = false;
    }

    void pressGhost(PlayerObject* ghost, bool down) {
        if (down && (ghost->m_controlsDisabled || ghost->m_isLocked)) return;
        (ghost == buf.ghost1 ? buf.held1 : buf.held2) = down;
        if (down) {
            ghost->pushButton(PlayerButton::Jump);
        } else {
            ghost->releaseButton(PlayerButton::Jump);
        }
    }

    bool setGhostMode(PlayerObject* ghost, GameObjectType type) {
        using T = GameObjectType;
        switch (type) {
            case T::CubePortal:
            case T::ShipPortal:
            case T::BallPortal:
            case T::UfoPortal:
            case T::WavePortal:
            case T::RobotPortal:
            case T::SpiderPortal:
            case T::SwingPortal:
                break;
            default:
                return false;
        }
        bool now = (type == T::ShipPortal && ghost->m_isShip) ||
                   (type == T::BallPortal && ghost->m_isBall) ||
                   (type == T::UfoPortal && ghost->m_isBird) ||
                   (type == T::WavePortal && ghost->m_isDart) ||
                   (type == T::RobotPortal && ghost->m_isRobot) ||
                   (type == T::SpiderPortal && ghost->m_isSpider) ||
                   (type == T::SwingPortal && ghost->m_isSwing) ||
                   (type == T::CubePortal && !ghost->m_isShip && !ghost->m_isBall && !ghost->m_isBird &&
                    !ghost->m_isDart && !ghost->m_isRobot && !ghost->m_isSpider && !ghost->m_isSwing);
        if (now) { buf.transition=buf.simTick; return true; }

        buf.ghostSwitched = true;
        buf.transition = buf.simTick;
        (ghost == buf.ghost1 ? buf.ghostNeedsModeRestore1 : buf.ghostNeedsModeRestore2) = true;
        if (ghost->m_isShip) ghost->toggleFlyMode(false, true);
        if (ghost->m_isBall) ghost->toggleRollMode(false, true);
        if (ghost->m_isBird) ghost->toggleBirdMode(false, true);
        if (ghost->m_isDart) ghost->toggleDartMode(false, true);
        if (ghost->m_isRobot) ghost->toggleRobotMode(false, true);
        if (ghost->m_isSpider) ghost->toggleSpiderMode(false, true);
        if (ghost->m_isSwing) ghost->toggleSwingMode(false, true);
        switch (type) {
            case T::ShipPortal: ghost->toggleFlyMode(true, true); break;
            case T::BallPortal: ghost->toggleRollMode(true, true); break;
            case T::UfoPortal: ghost->toggleBirdMode(true, true); break;
            case T::WavePortal: ghost->toggleDartMode(true, true); break;
            case T::RobotPortal: ghost->toggleRobotMode(true, true); break;
            case T::SpiderPortal: ghost->toggleSpiderMode(true, true); break;
            case T::SwingPortal: ghost->toggleSwingMode(true, true); break;
            default: break;
        }
        return true;
    }

    void syncGhostModeToReal(PlayerObject* ghost, PlayerObject* real) {
        using T = GameObjectType;
        T realType = real->m_isShip   ? T::ShipPortal
                   : real->m_isBall   ? T::BallPortal
                   : real->m_isBird   ? T::UfoPortal
                   : real->m_isDart   ? T::WavePortal
                   : real->m_isRobot  ? T::RobotPortal
                   : real->m_isSpider ? T::SpiderPortal
                   : real->m_isSwing  ? T::SwingPortal
                                      : T::CubePortal;
        int savedTransition = buf.transition;
        bool savedSwitch = buf.ghostSwitched;
        setGhostMode(ghost, realType);
        buf.ghostSwitched = savedSwitch;
        buf.transition = savedTransition;
    }

    // Binding names changed across Geode revisions. Select fields at compile
    // time without relying on structure offsets or sharing collision containers.
    template<class P>
    void copyContactState(P* ghost, P* real) {
#define CBF_COPY(field) if constexpr (requires { ghost->field = real->field; }) ghost->field = real->field
#define CBF_ALIAS(field,legacy) CBF_COPY(field); else CBF_COPY(legacy)
        CBF_ALIAS(m_slopeIsDownhill,m_slopeFlipGravityRelated);
        CBF_ALIAS(m_ringJumpedSincePress,m_padRingRelated);
        CBF_ALIAS(m_hasStartedFalling,m_maybeIsFalling);
        CBF_ALIAS(m_landedSinceFlip,m_isOnGround3);
        CBF_ALIAS(m_usedRingThisStep,m_ringJumpRelated);
        CBF_ALIAS(m_lastSlopeSnapOffset,m_blackOrbRelated);
        CBF_ALIAS(m_statePreJump,m_stateRingJump2);
        CBF_ALIAS(m_slopeResnapped,m_maybeUpsideDownSlope);
        CBF_ALIAS(m_reverseCooldown,m_reverseRelated);
        CBF_ALIAS(m_reverseSyncStep,m_maybeReverseAcceleration);
        CBF_ALIAS(m_touchingGround,m_isOnGround2);
        CBF_ALIAS(m_diagonalYStep,m_yVelocityRelated3);
        CBF_ALIAS(m_stateNoWallPush,m_maybeStateForce2);
        CBF_ALIAS(m_wasTouchingGround,m_isOnGround4);
#undef CBF_ALIAS
        CBF_COPY(m_lastPlayerPos);
        CBF_COPY(m_lastPortalPos);
        CBF_COPY(m_wasTeleported);
        CBF_COPY(m_isRising);
        CBF_COPY(m_lastRotation);
        CBF_COPY(m_prevCollisionBottom);
        CBF_COPY(m_prevCollisionTop);
        CBF_COPY(m_collidingBetweenSteps);
        CBF_COPY(m_collidingWithLeft);
        CBF_COPY(m_collidingWithRight);
        CBF_COPY(m_noPotentialSlope);
        CBF_COPY(m_slopeCenterOffset);
        CBF_COPY(m_lastSlopeSnapY);
        CBF_COPY(m_lastSlopeSnapAtFarEdge);
        CBF_COPY(m_lastSlopeSnapAtNearEdge);
        CBF_COPY(m_slopeJumpCount);
        CBF_COPY(m_groundObjectMaterial);
        CBF_COPY(m_specialGroundHit);
        CBF_COPY(m_wasCollidingTopOrBottom);
        CBF_COPY(m_touchedCustomRing);
        CBF_COPY(m_usedRings);
        CBF_COPY(m_touchedRings);
        CBF_COPY(m_touchedForceIds);
        CBF_COPY(m_hasEverJumped);
        CBF_COPY(m_hasEverHitRing);
        CBF_COPY(m_inputsLocked);
        CBF_COPY(m_fallStartY);
        CBF_COPY(m_isOutOfBounds);
        CBF_COPY(m_decreaseBoostSlide);
        CBF_COPY(m_potentialSlopeMap);
        CBF_COPY(m_rotateObjectsRelated);
#undef CBF_COPY
    }

    void copyState(PlayerObject* ghost, PlayerObject* real) {
        ghost->setVisible(false);
        bool& needsModeRestore = (ghost == buf.ghost1) ? buf.ghostNeedsModeRestore1 : buf.ghostNeedsModeRestore2;
        if (needsModeRestore || ghost->m_isShip != real->m_isShip || ghost->m_isBall != real->m_isBall ||
            ghost->m_isBird != real->m_isBird || ghost->m_isDart != real->m_isDart ||
            ghost->m_isRobot != real->m_isRobot || ghost->m_isSpider != real->m_isSpider ||
            ghost->m_isSwing != real->m_isSwing) {
            syncGhostModeToReal(ghost, real);
            needsModeRestore = false;
        }
        bool& needsScaleRestore = (ghost == buf.ghost1) ? buf.ghostNeedsScaleRestore1 : buf.ghostNeedsScaleRestore2;
        if (needsScaleRestore || (ghost->m_vehicleSize < 1.f) != (real->m_vehicleSize < 1.f)) {
            ghost->togglePlayerScale(real->m_vehicleSize < 1.f, true);
            needsScaleRestore = false;
        }
        if (ghost->m_touchingRings && ghost->m_touchingRings != real->m_touchingRings &&
            ghost->m_touchingRings->count() > 0) {
            ghost->m_touchingRings->removeAllObjects();
        }
        ghost->copyAttributes(real);
        copyContactState(ghost,real);
        ghost->m_isSecondPlayer = real->m_isSecondPlayer;
        ghost->m_isDead = false;
        if (real->m_touchingRings && ghost->m_touchingRings &&
            ghost->m_touchingRings != real->m_touchingRings && real->m_touchingRings->count() > 0) {
            ghost->m_touchingRings->addObjectsFromArray(real->m_touchingRings);
        }
        ghost->setScaleX(real->getScaleX());
        ghost->setScaleY(real->getScaleY());
        ghost->setRotation(real->getRotation());
        ghost->setContentSize(real->getContentSize());
        ghost->m_width = real->m_width;
        ghost->m_height = real->m_height;
        ghost->m_gravityMod = real->m_gravityMod;
        ghost->m_isOnGround = real->m_isOnGround;
        ghost->m_isUpsideDown = real->m_isUpsideDown;
        ghost->m_vehicleSize = real->m_vehicleSize;
        ghost->m_playerSpeed = real->m_playerSpeed;
        ghost->m_isDashing = real->m_isDashing;
        ghost->m_controlsDisabled = real->m_controlsDisabled;
        ghost->m_isLocked = real->m_isLocked;
        ghost->m_lastActivatedPortal = real->m_lastActivatedPortal;

        CCPoint pos = real->getPosition();
        ghost->setPosition(pos);
        ghost->m_position = pos;
        ghost->m_lastPosition = real->m_lastPosition;

        ghost->m_holdingButtons = real->m_holdingButtons;
        ghost->m_jumpBuffered = real->m_jumpBuffered;
        ghost->m_wasJumpBuffered = real->m_wasJumpBuffered;
        ghost->m_stateJumpBuffered = real->m_stateJumpBuffered;
        ghost->m_stateRingJump = real->m_stateRingJump;
        ghost->m_wasRobotJump = real->m_wasRobotJump;
        ghost->m_touchedRing = real->m_touchedRing;
        ghost->m_touchedPad = real->m_touchedPad;
        ghost->m_touchedGravityPortal = real->m_touchedGravityPortal;

        ghost->m_isShip = real->m_isShip;
        ghost->m_isBird = real->m_isBird;
        ghost->m_isBall = real->m_isBall;
        ghost->m_isDart = real->m_isDart;
        ghost->m_isRobot = real->m_isRobot;
        ghost->m_isSpider = real->m_isSpider;
        ghost->m_isSwing = real->m_isSwing;
        ghost->m_isGoingLeft = real->m_isGoingLeft;
        ghost->m_isSideways = real->m_isSideways;
        ghost->m_reverseSync = real->m_reverseSync;
        ghost->m_maybeReverseSpeed = real->m_maybeReverseSpeed;
        ghost->m_speedMultiplier = real->m_speedMultiplier;
        ghost->m_gravity = real->m_gravity;
        ghost->m_yStart = real->m_yStart;
        ghost->m_rotationSpeed = real->m_rotationSpeed;
        ghost->m_fixGravityBug = real->m_fixGravityBug;
        ghost->m_fixRobotJump = real->m_fixRobotJump;
        ghost->m_enable22Changes = real->m_enable22Changes;
        ghost->m_enableImpulseFix = real->m_enableImpulseFix;
        ghost->m_totalTime = real->m_totalTime;

        ghost->m_yVelocity = real->m_yVelocity;
        ghost->m_fallSpeed = real->m_fallSpeed;
        ghost->m_yVelocityBeforeSlope = real->m_yVelocityBeforeSlope;
        ghost->m_yVelocityRelated = real->m_yVelocityRelated;
        ghost->m_groundYVelocity = real->m_groundYVelocity;
        ghost->m_accelerationOrSpeed = real->m_accelerationOrSpeed;
        ghost->m_isAccelerating = real->m_isAccelerating;
        ghost->m_stateOnGround = real->m_stateOnGround;
        ghost->m_lastLandTime = real->m_lastLandTime;
        ghost->m_lastJumpTime = real->m_lastJumpTime;
        ghost->m_lastFlipTime = real->m_lastFlipTime;
        ghost->m_lastSpiderFlipTime = real->m_lastSpiderFlipTime;
        ghost->m_lastGroundedPos = real->m_lastGroundedPos;

        ghost->m_isOnSlope = real->m_isOnSlope;
        ghost->m_wasOnSlope = real->m_wasOnSlope;
        ghost->m_slopeVelocity = real->m_slopeVelocity;
        ghost->m_currentSlope = real->m_currentSlope;
        ghost->m_currentSlope2 = real->m_currentSlope2;
        ghost->m_currentPotentialSlope = real->m_currentPotentialSlope;
        ghost->m_isCollidingWithSlope = real->m_isCollidingWithSlope;
        ghost->m_collidingWithSlopeId = real->m_collidingWithSlopeId;
        ghost->m_slopeAngle = real->m_slopeAngle;
        ghost->m_slopeAngleRadians = real->m_slopeAngleRadians;
        ghost->m_slopeRotation = real->m_slopeRotation;
        ghost->m_currentSlopeYVelocity = real->m_currentSlopeYVelocity;
        ghost->m_isCurrentSlopeTop = real->m_isCurrentSlopeTop;
        ghost->m_slopeStartTime = real->m_slopeStartTime;
        ghost->m_slopeEndTime = real->m_slopeEndTime;
        ghost->m_slopeSlidingMaybeRotated = real->m_slopeSlidingMaybeRotated;
        ghost->m_stateDartSlide = real->m_stateDartSlide;

        ghost->m_lastGroundObject = real->m_lastGroundObject;
        ghost->m_preLastGroundObject = real->m_preLastGroundObject;
        ghost->m_maybeLastGroundObject = real->m_maybeLastGroundObject;
        ghost->m_collidedObject = real->m_collidedObject;
        ghost->m_objectSnappedTo = real->m_objectSnappedTo;
        ghost->m_snapDistance = real->m_snapDistance;
        ghost->m_lastCollisionBottom = real->m_lastCollisionBottom;
        ghost->m_lastCollisionTop = real->m_lastCollisionTop;
        ghost->m_lastCollisionLeft = real->m_lastCollisionLeft;
        ghost->m_lastCollisionRight = real->m_lastCollisionRight;
        ghost->m_collidedTopMinY = real->m_collidedTopMinY;
        ghost->m_collidedBottomMaxY = real->m_collidedBottomMaxY;
        ghost->m_collidedLeftMaxX = real->m_collidedLeftMaxX;
        ghost->m_collidedRightMinX = real->m_collidedRightMinX;

        ghost->m_dashX = real->m_dashX;
        ghost->m_dashY = real->m_dashY;
        ghost->m_dashAngle = real->m_dashAngle;
        ghost->m_dashStartTime = real->m_dashStartTime;
        ghost->m_dashRing = real->m_dashRing;
        ghost->m_dashFireFrame = real->m_dashFireFrame;

        ghost->m_stateForce = real->m_stateForce;
        ghost->m_stateForceVector = real->m_stateForceVector;
        ghost->m_affectedByForces = real->m_affectedByForces;
        ghost->m_stateBoostX = real->m_stateBoostX;
        ghost->m_stateBoostY = real->m_stateBoostY;
        ghost->m_stateHitHead = real->m_stateHitHead;
        ghost->m_stateFlipGravity = real->m_stateFlipGravity;
        ghost->m_stateNoAutoJump = real->m_stateNoAutoJump;
        ghost->m_stateScale = real->m_stateScale;

        ghost->setObjectRectDirty(true);
        ghost->m_isOrientedBoxDirty = true;
    }

    bool ghostTeleport(PlayerObject* g, GameObject* object) {
        if (object->m_objectType != GameObjectType::TeleportPortal) return false;
        if (object->m_objectID != 747) {
            return object->m_objectID == 749;
        }
        auto* t = typeinfo_cast<TeleportPortalObject*>(object);
        if (!t) return false;
        if (t->m_staticForceEnabled || t->m_redirectForceEnabled || t->m_redirectDash) {
            return false;
        }
        double dx = 0.0, dy = t->m_teleportYOffset;
        if (t->m_orangePortal && t->m_orangePortal != t) {
            dx = t->m_orangePortal->m_positionX - t->m_positionX;
            dy = t->m_orangePortal->m_positionY - t->m_positionY;
        }
        if (t->m_ignoreX) dx = 0.0;
        if (t->m_ignoreY) dy = 0.0;

        if (dx != 0.0 || dy != 0.0) {
            CCPoint shift { static_cast<float>(dx), static_cast<float>(dy) };
            CCPoint pos = g->getPosition() + shift;
            g->setPosition(pos);
            g->m_position = pos;
            g->m_lastPosition = g->m_lastPosition + shift;
            g->m_isOnGround = false;
            buf.redirected = true;
            g->setObjectRectDirty(true);
            g->m_isOrientedBoxDirty = true;
        }
        if (t->m_gravityMode == 1) {
            g->flipGravity(false, true);
        } else if (t->m_gravityMode == 2) {
            g->flipGravity(true, true);
        } else if (t->m_gravityMode == 3) {
            g->flipGravity(!g->m_isUpsideDown, true);
        }
        buf.ghostSwitched = true;
        buf.transition = buf.simTick;
        return true;
    }

    bool ghostSoloPortal(PlayerObject* g, GameObject* object) {
        if (object->m_objectType != GameObjectType::SoloPortal) return false;
        if (buf.owner && buf.owner->m_level && buf.owner->m_level->m_twoPlayerMode) return false;
        if (g == buf.ghost2 && buf.simSecond && buf.ghost1) {

            copyState(buf.ghost1, g);

            buf.ghostNeedsModeRestore1 = true;
            buf.held1 = buf.held2;
            buf.ignored[0] = buf.ignored[1];
            buf.repeatable[0] = buf.repeatable[1];
            auto promote = [](auto& used) {
                for (auto& entry : used) entry.second = (entry.second & 2) ? 1 : 0;
            };
            promote(buf.simUsed);
            promote(buf.orbsUsed);
            buf.realRect1 = buf.realRect2;
            buf.g1IsRealP2 = true;
            buf.ghost1->m_isSecondPlayer = false;
            buf.redirected=true; // Requery with the promoted player, not the inactive copy.
            // Activation history remains on its original lane. New P1 contacts
            // use the promoted lane's live held input and contact masks.
            buf.ghost1->m_holdingButtons[static_cast<int>(PlayerButton::Jump)]=buf.held1;
        }
        buf.simSecond = false;
        buf.ghostSwitched = true;
        buf.transition = buf.simTick;
        return true;
    }

    bool ghostDualPortal(PlayerObject* g, GameObject* object) {
        if (object->m_objectType != GameObjectType::DualPortal) return false;
        if (buf.simSecond) return true;
        if (buf.owner && buf.owner->m_level && buf.owner->m_level->m_twoPlayerMode)
            return false; // Unknown routing across independent entry.
        if (g != buf.ghost1 || !buf.ghost2) return false;
        auto* g2 = buf.ghost2;

        copyState(g2, g);
        g2->m_isSecondPlayer = true;
        buf.ghostNeedsModeRestore2 = true;
        g2->setPosition(g->getPosition());
        g2->m_position = g->m_position;
        g2->m_lastPosition = g->m_lastPosition;
        g2->flipGravity(!g->m_isUpsideDown, true);
        buf.ignored[1].clear();
        buf.repeatable[1].clear();
        for (auto& entry : buf.simUsed) entry.second &= 1;
        for (auto& entry : buf.orbsUsed) entry.second &= 1;
        buf.realRect2 = g2->getObjectRect();
        // copyState already copied the input buffer. Re-pressing here can
        // activate a ring or jump again on the very frame a dual starts.
        buf.held2 = buf.held1;
        g2->m_holdingButtons[static_cast<int>(PlayerButton::Jump)] = buf.held2;
        buf.simSecond = true;
        buf.ghostSwitched = true;
        buf.transition = buf.simTick;
        return true;
    }

    // -------------------------------------------------------------------------
    // Hold Statistics & Per-Ghost Object Snapshots
    // -------------------------------------------------------------------------
    InputKind kindOf(PlayerObject* p) {
        if (!p) return InputKind::Cube;
        if (p->m_isDart) return InputKind::Wave;
        if (p->m_isShip) return InputKind::Ship;
        if (p->m_isRobot) return InputKind::Robot;
        if (p->m_isBall) return InputKind::Ball;
        if (p->m_isSpider) return InputKind::Spider;
        if (p->m_isBird) return InputKind::Ufo;
        if (p->m_isSwing) return InputKind::Swing;
        return InputKind::Cube;
    }

    PlayerObject* controlledPlayer(PlayLayer* layer, bool isPlayer1) {
        if (!layer) return nullptr;
        bool twoPlayer = layer->m_level && layer->m_level->m_twoPlayerMode;
        if (twoPlayer && layer->m_gameState.m_isDualMode && layer->m_player2) {
            bool flip2P = GameManager::get()->getGameVariable("0010");
            bool controlsP1 = flip2P ? !isPlayer1 : isPlayer1;
            return controlsP1 ? layer->m_player1 : layer->m_player2;
        }
        if (layer->m_gameState.m_isDualMode && layer->m_player2 &&
            layer->m_player1 && layer->m_player1->m_controlsDisabled && !layer->m_player2->m_controlsDisabled) {
            return layer->m_player2;
        }
        return layer->m_player1;
    }

    void recordRealInput(bool down, bool isPlayer1, PlayLayer* layer) {
        auto& ch = buf.chan[isPlayer1 ? 0 : 1];
        PlayerObject* target = controlledPlayer(layer, isPlayer1);
        auto& history=ch.rhythm;
        auto* first=layer ? layer->m_player1 : nullptr;
        auto* second=first && layer->m_gameState.m_isDualMode ? layer->m_player2 : nullptr;
        if (!first || !target || first->m_isDead || target->m_isDead ||
            target->m_controlsDisabled || target->m_isLocked || buf.resetting) {
            history={};
            return;
        }
        Route key;
        key.route=unsigned(down) | (unsigned(isPlayer1)<<1) | (unsigned(target==second)<<2)
            | (unsigned(second && layer->m_level && layer->m_level->m_twoPlayerMode)<<3);
        unsigned shape=key.route;
        unsigned context=key.route&~1u;
        for (int lane=0; lane<(second?2:1); ++lane) {
            auto* p=lane?second:first;
            auto pos=p->getPosition();
            if (!(std::abs(pos.x)<1.e8f && std::abs(pos.y)<1.e8f)) { history={}; return; }
            key.x[lane]=static_cast<int>(std::floor(pos.x/6.f));
            key.y[lane]=static_cast<int>(std::floor(pos.y/6.f));
            auto mode=static_cast<unsigned>(kindOf(p))+1u;
            unsigned flags=mode | (unsigned(p->m_isUpsideDown)<<4) | (unsigned(p->m_isGoingLeft)<<5)
                | (unsigned(p->m_isSideways)<<6) | (unsigned(p->m_vehicleSize<1.f)<<7)
                | (unsigned(p->m_isDashing)<<8) | (unsigned(p->m_yVelocity<0)<<9)
                | (unsigned(p->m_isOnGround)<<10);
            float speed=static_cast<float>(p->m_playerSpeed);
            if (!(speed>=-100.f && speed<=100.f)) { history={}; return; }
            key.flags[lane]=flags | (static_cast<unsigned>(std::lround((speed+100.f)*64.f))<<11);
            shape|=mode<<(4+lane*4);
            key.flags[lane]|=(unsigned(p->m_controlsDisabled)<<26) | (unsigned(p->m_isLocked)<<27)
                | (unsigned(gameHolds(p))<<28);
            context=(context*16777619u)^(key.flags[lane]&~((3u<<9)|(1u<<28)));
            double v=static_cast<double>(p->m_yVelocity);
            if (!std::isfinite(v)) { history={}; return; }
            key.route=(key.route&15u) | (((key.route>>4)*16777619u ^
                unsigned(std::lround(std::clamp(v,-128.,128.)*2.+256.)))<<4);
        }
        // Include active motion and spawn phase, not just position, in a practice key.
        auto mix=[&](unsigned value) { key.route=(key.route&15u)|((((key.route>>4)*16777619u)^value)<<4); };
        for (auto const& fm:firedMoves) if (fm.trigger && tickCount>=fm.tick &&
            (tickCount-fm.tick)*buf.tickLength<=fm.trigger->m_duration*60.f+1.f)
            mix(unsigned(fm.targetGroupID)*257u+unsigned(tickCount-fm.tick));
        for (auto const& spawn:pendingSpawns) if (spawn.at>=tickCount)
            mix(unsigned(spawn.group)*521u+unsigned(spawn.at-tickCount));
        if (ch.context!=context || (history.start>=0 && tickCount-history.start>480)) {
            ch.holds={}; ch.gaps={};
            ch.gapTick=ch.pressTick=-1;
            ch.rapid=0;ch.sinceInput=999;
            history={};
            ch.context=context;
        }
        history.observe(key,shape,tickCount,stepScale());

        auto record = [&](HoldStats& samples, int start) {
            int duration = tickCount-start;
            if (start < 0 || duration < 1 || duration > 240) return;
            if (samples.last>=0 && tickCount-samples.last>480) samples={};
            samples.add(static_cast<int>(std::lround(duration / stepScale())));
            samples.last = tickCount;
        };
        if (down) {
            record(ch.gaps[static_cast<unsigned>(ch.gapKind)],ch.gapTick);
            ch.gapTick = -1;
            ch.pressTick = tickCount;
            ch.pressKind = kindOf(target);
        } else {
            record(ch.holds[static_cast<unsigned>(ch.pressKind)],ch.pressTick);
            ch.pressTick = -1;
            ch.gapKind = kindOf(target);
            ch.gapTick = tickCount;
        }
    }

    ObjSnapshot* findSnapshot(GameObject* object) {
        for (auto& s : buf.snapshots) {
            if (s.object == object) return &s;
        }
        return nullptr;
    }

    ObjSnapshot& snapshotObject(GameObject* object) {
        if (auto* existing = findSnapshot(object)) {
            return *existing;
        }
        ObjSnapshot s { object, object->m_isActivated, nullptr, false, false, false, false };
        if (auto* effect = typeinfo_cast<EffectGameObject*>(object)) {
            s.effect = effect;
            s.activated = effect->m_activated;
            s.byP1 = effect->m_activatedByPlayer1;
            s.byP2 = effect->m_activatedByPlayer2;
            s.animated = effect->m_animationTriggered;
        }
        buf.snapshots.push_back(s);
        return buf.snapshots.back();
    }

    bool isSimUsedByGhost(GameObject* obj, PlayerObject* ghost) {
        uint8_t mask = (ghost == buf.ghost1) ? 1 : 2;
        for (auto const& p : buf.simUsed) {
            if (p.first == obj) return (p.second & mask) != 0;
        }
        return false;
    }

    void watchRepeatable(GameObject* obj, PlayerObject* ghost) {
        auto* effect=typeinfo_cast<EffectGameObject*>(obj);
        if (!effect || !effect->m_isMultiActivate) return;
        auto& contacts=buf.repeatable[ghost==buf.ghost1?0:1];
        if (!vecContains(contacts,obj)) contacts.push_back(obj);
    }

    void markSimUsedByGhost(GameObject* obj, PlayerObject* ghost) {
        watchRepeatable(obj,ghost);
        uint8_t mask = (ghost == buf.ghost1) ? 1 : 2;
        for (auto& p : buf.simUsed) {
            if (p.first == obj) { p.second |= mask; return; }
        }
        buf.simUsed.push_back({ obj, mask });
    }

    bool isOrbUsedByGhost(GameObject* ring, PlayerObject* ghost) {
        uint8_t mask = (ghost == buf.ghost1) ? 1 : 2;
        for (auto const& p : buf.orbsUsed) {
            if (p.first == ring) return (p.second & mask) != 0;
        }
        return false;
    }

    void markOrbUsedByGhost(GameObject* ring, PlayerObject* ghost) {
        if (isOrbUsedByGhost(ring,ghost)) return;
        watchRepeatable(ring,ghost);
        if (!buf.paths[ghost == buf.ghost1 ? 0 : 1].append(ring)) buf.incomplete = true;
        uint8_t mask = (ghost == buf.ghost1) ? 1 : 2;
        for (auto& p : buf.orbsUsed) {
            if (p.first == ring) { p.second |= mask; return; }
        }
        buf.orbsUsed.push_back({ ring, mask });
    }

    void restoreObjects() {
        for (auto const& s : buf.snapshots) {
            s.object->m_isActivated = s.isActivated;
            if (s.effect) {
                s.effect->m_activated = s.activated;
                s.effect->m_activatedByPlayer1 = s.byP1;
                s.effect->m_activatedByPlayer2 = s.byP2;
                s.effect->m_animationTriggered = s.animated;
            }
        }
        buf.snapshots.clear();
        buf.simUsed.clear();
        buf.orbsUsed.clear();
        overrides.clear();
        buf.simEnabled.clear();
    }

    inline void advanceGhost(PlayerObject* ghost, float dt) {
        ghost->update(dt);
        ghost->updateRotation(dt);
    }

    inline void checkGhost(PlayLayer* layer, PlayerObject* ghost, float dt) {
        CBF_MEASURE(Collision);
        if (ghost->m_collisionLogTop->count() > 0) ghost->m_collisionLogTop->removeAllObjects();
        if (ghost->m_collisionLogBottom->count() > 0) ghost->m_collisionLogBottom->removeAllObjects();
        if (ghost->m_collisionLogLeft->count() > 0) ghost->m_collisionLogLeft->removeAllObjects();
        if (ghost->m_collisionLogRight->count() > 0) ghost->m_collisionLogRight->removeAllObjects();
        // Multi-activate pads, rings and portals may rearm after leaving.
        // Ordinary single-use objects remain latched for the whole trial.
        int lane = ghost == buf.ghost1 ? 0 : 1;
        auto& contacts=buf.repeatable[lane];
        if (!contacts.empty()) {
            auto box = ghost->getObjectRect();
            std::erase_if(contacts,[&](GameObject* obj) {
                if (box.intersectsRect(obj->getObjectRect())) return false;
                std::erase(buf.ignored[lane],obj);
                for (auto* list : {&buf.orbsUsed,&buf.simUsed}) {
                    for (auto& entry : *list) if (entry.first==obj) {
                        entry.second=static_cast<uint8_t>(entry.second & ~(1u<<lane));
                        break;
                    }
                }
                return true;
            });
        }
        // A teleport invalidates the source collision list. Query the
        // destination in the same step without advancing player time twice.
        for (int hop=0; hop<5; ++hop) {
            buf.redirected = false;
            layer->checkCollisions(ghost,dt,false);
            if (buf.redirected && ghost==buf.ghost2 && !buf.simSecond && buf.g1IsRealP2)
                ghost=buf.ghost1;
            if (!buf.redirected || buf.ghostDied || buf.incomplete) return;
        }
        buf.incomplete = true;
    }

    // One forecast contains both lanes. The input mask is independent of the
    // player update order, including when the two-player switch is enabled.
    struct Forecast {
        PlayLayer* layer = nullptr;
        PlayerObject* players[2]{};
        int mask = 1;
        bool down = false;
        int horizon = 0;
        int early = 0;
        int otherLane = -1;
        EdgeQueue otherEdges{};
        bool initial[2]{};
        int nextPhysical = -1;  // absolute offset from the incoming edge
        int secondPhysical=-1, peerPhysical=-1;
        bool peerDown=false;
        EdgeQueue const* sequence = nullptr;
        int extension = 0;
#if CBF_REPLAY
        bool diagnostic=false;
#endif
    };

    enum class Outcome { Clear, Death, Unknown, Timeout };
    struct Trial {
        Outcome outcome = Outcome::Unknown;
        int ticks = 0;
        GameObject* rings[2]{};
        bool switched = false;
        RingPath paths[2]{};
        int lane=-1;
        bool clear() const { return outcome == Outcome::Clear; }
    };

    // All exits restore simulated objects, including early deaths and deadlines.
    struct TrialScope {
        TrialScope() {
            buf.simulating = true;
            buf.deathLane=-1;
            buf.ghostDied = buf.ghostHitPortal = buf.ghostSwitched = false;
            buf.transition = -1;
            buf.orb[0] = buf.orb[1] = nullptr;
            buf.paths[0].count = buf.paths[1].count = 0;
            buf.redirected = false;
            for (auto& v : buf.ignored) v.clear();
            for (auto& v : buf.repeatable) v.clear();
            ++stats.trials;
        }
        ~TrialScope() {
            CBF_MEASURE(Restore);
            if (!scriptedObjects.empty()) restoreScriptedRunPositions();
            if (!movers.empty()) placeMovers(0);
            restoreObjects();
            for (auto* g : {buf.ghost1, buf.ghost2}) {
                if (g && (g == buf.ghost1 || buf.simSecond || buf.ghostSwitched)) {
                    g->stopAllActions();
                    g->stopParticles();
                }
            }
            sweepGhostLayer();
            buf.redirected = false;
            buf.simulating = false;
        }
    };

    bool continuous(PlayerObject* p) {
        return p && (p->m_isShip || p->m_isDart || p->m_isDashing);
    }

    unsigned motionState(PlayerObject* g) {
        return 1u + static_cast<unsigned>(kindOf(g)) + (g->m_isUpsideDown ? 16u:0u)
            + (g->m_isGoingLeft ? 32u:0u) + (g->m_isSideways ? 64u:0u)
            + (g->m_vehicleSize < 1.f ? 128u:0u) + (g->m_isDashing ? 256u:0u);
    }

#if CBF_REPLAY
    // Compiled only for a local instrumented test. No automatic reset.
    // The predictor observes a prefix once. Future edges are fed only to
    // the independent diagnostic trial and the forced live branches.
    namespace lab {
        int run=-1,origin=0;
        bool active=false,started=false;
        int frame(){ return tickCount-origin; }
        int delay(){ return run/2; }
        int targetTick(){ return cbfcase::events[cbfcase::target].tick; }
        void start(PlayLayer* layer,bool fresh) {
            if (fresh) {run=-1;started=false;}
            if (active && started) geode::log::info("CBF2 X {} reset",run);
            if (started || run<0) ++run;
            started=false;
            origin=tickCount;
            active=run<10 && layer->m_objects && layer->m_objects->count()==cbfcase::objects;
            if (active) geode::log::info("CBF2 R {} {} {} {} {}",cbfcase::id,run,delay(),targetTick(),cbfcase::stop);
        }
        void stop(bool dead) {
            if (!active) return;
            geode::log::info("CBF2 E {} {} {}",run,frame(),int(dead));
            active=false;
        }
        void state(bool ghost,int at,PlayerObject* a,PlayerObject* b) {
            for (int lane=0;lane<(b?2:1);++lane) {
                auto* p=lane?b:a;
                unsigned flags=motionState(p) | (unsigned(gameHolds(p))<<10) |
                    (unsigned(p->m_isOnGround)<<11) | (unsigned(p->m_controlsDisabled)<<12) |
                    (unsigned(p->m_isLocked)<<13) | (unsigned(p->m_isOnSlope)<<14) |
                    (unsigned(p->m_jumpBuffered)<<15);
                auto v=p->getPosition();
                geode::log::info("CBF2 {} {} {} {} {} {} {} {} {} {}",ghost?"G":"L",run,at,lane,flags,
                    double(v.x),double(v.y),double(p->m_yVelocity),double(p->m_playerSpeed),double(p->m_vehicleSize));
            }
        }
        int due(int index) {
            return cbfcase::events[index].tick+(index==cbfcase::target ? delay() : 0);
        }
        void ghostInputs(int offset,int& cursor) {
            while (cursor<cbfcase::size && due(cursor)==targetTick()+offset) {
                auto e=cbfcase::events[cursor++];
                bool independent=buf.simSecond && buf.owner->m_level && buf.owner->m_level->m_twoPlayerMode;
                if (independent) {
                    bool swap=GameManager::get()->getGameVariable("0010");
                    pressGhost((bool(e.channel)^swap)?buf.ghost2:buf.ghost1,e.down);
                } else {
                    pressGhost(buf.ghost1,e.down);
                    if (buf.simSecond) pressGhost(buf.ghost2,e.down);
                }
            }
        }
        int cursor=0;
    }
#endif

    Trial simulate(Forecast const& f, int delay, int /*reserved*/) {
        if (clickOverTime()) return {Outcome::Timeout};
        TrialScope scope;
#if CBF_REPLAY
        int diagnosticCursor=cbfcase::target;
#endif
        {
        CBF_MEASURE(Setup);
        buf.simSecond = f.players[1] != nullptr;
        buf.g1IsRealP2 = false;
        buf.realRect1 = f.players[0]->getObjectRect();
        buf.realRect2 = buf.simSecond ? f.players[1]->getObjectRect() : buf.realRect1;
        buf.held1 = f.initial[0];
        buf.held2 = f.initial[1];
        buf.simTick = 0;
        for (int i = 0; i < 2 && f.players[i]; ++i) {
            auto* g = i ? buf.ghost2 : buf.ghost1;
            copyState(g, f.players[i]);
            g->m_isSecondPlayer = i != 0;
            g->m_holdingButtons[static_cast<int>(PlayerButton::Jump)] = f.initial[i];
        }
        if (!scriptedMoves.empty())
            resetScriptedForRun(buf.ghost1->getPositionX(), buf.ghost1->getPositionY());
        }
        int other = 0, pending = 0;
        int limit = f.horizon;
        float dt = buf.tickLength;
        if (!(dt > 0.05f && dt < 1.f)) dt = TICK;
        auto finish = [&](Outcome result, int ticks) {
            stats.steps += ticks;
            return Trial{result,ticks,{buf.orb[0],buf.orb[1]},buf.ghostSwitched,
                         {buf.paths[0],buf.paths[1]},buf.deathLane};
        };
        auto input = [&](bool value) {
            if (f.mask & 1) pressGhost(buf.ghost1, value);
            if (buf.simSecond && (f.mask & 2)) pressGhost(buf.ghost2, value);
        };
        // The endpoint is measured from now, not from the delayed button.
        // Otherwise identical trajectories would get different scores.
        unsigned before = motionState(buf.ghost1) |
            (buf.simSecond ? (motionState(buf.ghost2) << 12) : 0u);
        bool const moving = !movers.empty(), scripted = !scriptedMoves.empty();
        for (int tick = 0; tick < limit; ++tick) {
            if ((tick & 3) == 0 && clickHardOverTime()) return finish(Outcome::Timeout,tick);
            buf.simTick = tick;
            bool second = buf.simSecond;
            if (moving || scripted) {
                CBF_MEASURE(Trigger);
                double x = buf.ghost1->getPositionX(), y = buf.ghost1->getPositionY();
                if (moving) placeMovers(tick+1, x, y);
                if (scripted) {
                    fireScripted(buf.ghost1, buf.ghost2, second, tick);
                    if (buf.incomplete) return finish(Outcome::Unknown, tick);
                    placeScripted(x, y);
                }
            }
#if CBF_REPLAY
            if (f.diagnostic) lab::ghostInputs(tick,diagnosticCursor);
            else
#endif
            {
            if (f.otherLane >= 0 && other < f.otherEdges.count &&
                f.otherEdges.entries[other].ticksLeft + f.early == tick) {
                if (!second) return finish(Outcome::Unknown,tick);
                pressGhost(f.otherLane ? buf.ghost2 : buf.ghost1, f.otherEdges.entries[other++].down);
            }
            if (tick==f.peerPhysical) {
                if (!second || f.otherLane<0) return finish(Outcome::Unknown,tick);
                pressGhost(f.otherLane ? buf.ghost2 : buf.ghost1,f.peerDown);
            }
            if (f.sequence) {
                if (pending < f.sequence->count && tick == f.sequence->entries[pending].ticksLeft + f.early)
                    input(f.sequence->entries[pending++].down);
            } else {
                if (tick == delay) input(f.down);
                if (tick==f.nextPhysical) input(!f.down);
                if (tick==f.secondPhysical) input(f.down);
            }
            }
            float step = tick == 0 ? dt * buf.firstStep : dt;
            advanceGhost(buf.ghost1, step);
            if (second && !buf.ghostDied) advanceGhost(buf.ghost2, step);
            if (!buf.ghostDied) checkGhost(f.layer, buf.ghost1, step);
            if (second && buf.simSecond && !buf.ghostDied) checkGhost(f.layer, buf.ghost2, step);
            if (buf.incomplete || buf.ghostHitPortal) return finish(Outcome::Unknown,tick);
            if (buf.ghostDied || buf.ghost1->m_isDead || (buf.simSecond && buf.ghost2->m_isDead)) {
                if (buf.deathLane<0) buf.deathLane=buf.ghost1->m_isDead?0:1;
                return finish(Outcome::Death,tick);
            }
#if CBF_REPLAY
            if (f.diagnostic) lab::state(true,lab::targetTick()+tick+1,buf.ghost1,buf.simSecond?buf.ghost2:nullptr);
#endif
            unsigned after = motionState(buf.ghost1) |
                (buf.simSecond ? (motionState(buf.ghost2) << 12) : 0u);
            if (buf.transition == tick || before != after) {
                buf.ghostSwitched=true;
                int afterChange = st(72);
                limit = std::min(f.horizon + f.extension,std::max(limit,tick+1+afterChange));
            }
            before=after;
        }
        return finish(Outcome::Clear,limit);
    }

    // Preserve the sequence of ring activations observed on the original path.
    // Both lanes matter even if only one receives this edge.
    bool preserves(Trial const& now, Trial const& delayed) {
        // A shorter clear path cannot disprove a later death after a portal.
        if (delayed.clear() && (delayed.ticks<now.ticks ||
            (!now.clear() && delayed.ticks==now.ticks))) return false;
        for (int i = 0; i < 2; ++i) {
            if (now.rings[i] && now.rings[i] != delayed.rings[i]) return false;
            if (!delayed.paths[i].startsWith(now.paths[i])) return false;
            if (now.clear() && delayed.paths[i].count!=now.paths[i].count) return false;
        }
        return true;
    }

    // Each row is one possible continuation of the physical input stream.
    // A positive edge always uses the same origin, even for delay four.
    struct Future {
        int edge=-1, again=-1, other=-1;
        bool operator==(Future const&) const = default;
        int first() const {
            return edge<0 ? other : other<0 ? edge : std::min(edge,other);
        }
    };
    struct Timing {
        int primary=-1, alternate=-1, back=-1, peer=-1;
        bool reliable=false, shift=false, dual=false, mixed=false, rapid=false;
        bool continuousMode=false, robot=false;
    };
    Timing predictTiming(ChannelState const& ch, unsigned mode, bool down, int horizon,
                         bool rapid, bool dual, bool mixed, bool flying, bool robot, bool pulse) {
        auto const& r=ch.rhythm;
        auto same=estimate(down ? ch.holds[mode] : ch.gaps[mode],tickCount);
        auto opposite=estimate(down ? ch.gaps[mode] : ch.holds[mode],tickCount);
        // Stable press-to-press (or release-to-release) time can be
        // informative even when both half-cycles are individually noisy.
        int cycle=-1;
        if (r.count>=7) {
            int lo=500,hi=0,sum=0;
            for (int i=1;i<=3;++i) {
                int pair=r.notes[r.count-2*i].duration+r.notes[r.count-2*i-1].duration;
                lo=std::min(lo,pair);hi=std::max(hi,pair);sum+=pair;
            }
            int expected=(sum+1)/3-r.notes[r.count-1].duration;
            if (hi-lo<=1 && expected>=1 && expected<=60) cycle=expected;
        }
        bool current=r.start==tickCount && (r.pending.route&1u)==unsigned(down);
        bool location=current && r.forecast>0 && r.familiar;
        bool change=same.change || opposite.change;
        int p=same.primary, alt=same.alternate;
        if (current && r.forecast>0 && (location || !change)) {
            if (p!=r.forecast) alt=p;
            p=r.forecast;
            if (location) ++stats.routeUses; else ++stats.motifUses;
        } else if (cycle>0 && !same.regular) {
            alt=p; p=cycle;
        } else if (opposite.change && !same.change && opposite.alternate>0 && p>0) {
            // The just-completed gap/hold changed before this edge type did.
            // Keep the old tempo as a competing hypothesis.
            alt=p;
            p=std::clamp(int(std::lround(double(p)*opposite.primary/opposite.alternate)),1,96);
            if (opposite.primary<0) p=alt;
        }
        if (change) ++stats.changes;
        if (p>0) ++stats.cadenceUses;
        else if (down && !flying) p=robot ? 20 : pulse ? 7 : 12;
        auto time=[&](int v){ return v>0 && st(v)<horizon ? st(v) : -1; };
        bool reliable=location || (!change && (same.regular || (current && r.forecast>0)));
        return {time(p),time(alt),time(opposite.primary),-1,reliable,change,
                dual,mixed,rapid,flying,robot};
    }

    // Relative weights prioritize potential saves. A single known spoiled
    // safe input vetoes a candidate regardless of its weighted rescue count.
    // The search never uses an untested future as evidence for a rescue.
    template<class Eval>
    int guardedSearch(int cap, Timing const& t, int horizon, int prior, Eval&& evaluate) {
        struct Row { Future future; int weight; };
        std::array<Row,20> rows{};
        int n=0;
        auto add=[&](Future f,int weight) {
            if (f.edge==0 || f.edge>=horizon || f.again>=horizon || f.other>=horizon) return;
            for (int i=0;i<n;++i) if (rows[i].future==f) {
                rows[i].weight=std::max(rows[i].weight,weight);
                return;
            }
            if (n<int(rows.size())) rows[n++]={f,weight};
        };
        int p=t.primary;
        bool second=p>0 && t.back>0 && p+t.back<horizon &&
            (t.rapid || p+t.back<=st(32) || t.shift);
        add({},p<0 ? 12 : t.reliable ? 3 : 7);
        if (p>0) {
            add({p},t.reliable ? (second ? 7 : 16) : 7);
            if (second) add({p,p+t.back},t.reliable ? 15 : 6);
        }
        if (t.alternate>0) add({t.alternate},t.shift ? 7 : 3);
        if (t.peer>0) {
            add({-1,-1,t.peer},4);
            if (p>0) add({p,-1,t.peer},10);
            if (second) add({p,p+t.back,t.peer},8);
        }
        if (p>0) {
            if (p>1) add({p-1},2);
            add({p+1},2);
            if (second && (t.shift || t.rapid)) {
                if (p>1) add({p-1,p-1+t.back},2);
                add({p+1,p+1+t.back},2);
            }
        }
        if (t.robot && !t.reliable) {
            add({st(6)},3);
            add({st(20)},3);
        }
        // Check endings and early changes even without a learned tempo.
        if (!t.reliable || t.shift || t.mixed) {
            for (int at:{5,10,18,30}) add({st(at)},1);
        }
        auto known=[](Trial const& r){ return r.clear() || r.outcome==Outcome::Death; };
        std::array<Trial,20> base{};
        int probes=0;
        auto run=[&](int k,Future f, Trial const* coast)->Trial {
            if (coast && coast->outcome==Outcome::Death && f.first()>coast->ticks) {
                ++stats.reused;
                return *coast;
            }
            if (++probes>8+EXTRA_PROBES && !strictRhythm) {
                ++stats.workLimit;
                return {Outcome::Timeout};
            }
            return evaluate(k,f);
        };
        // A follow-up cannot change a death that precedes it. Share the
        // first transition across continuations with the same first edge.
        auto next=[&](int k,int i,auto const& outcomes)->Trial {
            auto f=rows[i].future;
            if (f.again>0 || f.other>0) {
                int split=f.again<0?f.other:f.other<0?f.again:std::min(f.again,f.other);
                for (int j=1;j<i;++j) if (rows[j].future==Future{f.edge} &&
                    outcomes[j].outcome==Outcome::Death && outcomes[j].ticks<split) {
                    ++stats.reused;
                    return outcomes[j];
                }
            }
            return run(k,f,i?&outcomes[0]:nullptr);
        };
        int possible=0;
        for (int i=0;i<n;++i) {
            base[i]=next(0,i,base);
            if (!known(base[i])) return 0;
            if (!base[i].clear()) possible+=rows[i].weight;
        }
        if (!possible) return 0;
        // Extra guard rows are safety checks only. Cache their immediate
        // outcome across candidates. Only check until the first coast death.
        std::array<int,88> guard{};
        std::array<Trial,88> checked;
        int ng=0, seen=0;
        auto protect=[&](int edge) {
            if (edge<1 || edge>=horizon || (!base[0].clear() && edge>base[0].ticks)) return;
            for (int i=1;i<n;++i) if (rows[i].future==Future{edge}) return;
            for (int j=0;j<ng;++j) if (guard[j]==edge) return;
            if (ng<int(guard.size())) guard[ng++]=edge;
        };
        bool switchSeen=false;
        for (int i=0;i<n;++i) switchSeen|=base[i].switched;
        if (strictRhythm || t.continuousMode || switchSeen) {
            for (int edge=1;edge<=st(40);++edge) protect(edge);
        } else {
            for (int edge:{1,2,3,4}) protect(edge);
            if (p>0) {
                int delta=std::max(2,p/4);
                for (int d:{2,delta}) { protect(p-d); protect(p+d); }
            }
            for (int at:{6,8,12,16,22,28,36}) protect(st(at));
            if (t.mixed || t.shift || !t.reliable) {
                for (int at=5;at<=32;at+=2) protect(st(at));
            }
        }
        std::array<int,5> score{};
        // If no sampled continuation works, look for a narrow unexplored
        // interval before the delayed coast would collide. This can recover
        // an abrupt change even on the first beat. Do not double count it.
        std::array<Trial,5> coastResult{};
        bool eligible[5]{};
        std::array<int,4> order{1,2,3,4};
        if (prior>1 && prior<=cap) std::swap(order[0],order[prior-1]);
        auto queuedSafe=[&](int k,int at,Trial const& safe,Trial const& coast) {
            if (strictRhythm || t.peer>0) return false;
            // Live append uses either the previous shift or the earliest
            // legal slot after rapid input. Both must preserve the path.
            for (int next:{k+1,k+at}) {
                if (next-at>FIXED_BUFFER_TICKS || next>=horizon) return false;
                auto pair=run(k,{next},&coast);
                if (!pair.clear() || !preserves(safe,pair)) return false;
                if (at==1) break;
            }
            return true;
        };
        int best=0,stop=cap;
        for (int j=0;j<cap;++j) {
            int k=order[j];
            if (k>stop) continue;
            int saved=0, remaining=possible;
            std::array<Trial,20> outcomes{};
            auto& coast=outcomes[0];
            bool valid=true;
            for (int i=0;i<n && valid;++i) {
                Future f=rows[i].future;
                if (!base[i].clear()) remaining-=rows[i].weight;
                if (f.edge>0 && f.edge<=k) {
                    // A reversal before delivery requires replanning. Do not
                    // assume a rescue or risk a known safe rapid reversal.
                    if (base[i].clear() && (f.again>0 || f.other>0 ||
                        !queuedSafe(k,f.edge,base[i],coast))) valid=false;
                    continue;
                }
                auto result=next(k,i,outcomes);
                outcomes[i]=result;
                if (result.outcome==Outcome::Unknown) {valid=false;break;}
                if (!known(result)) return best;
                if (!i) {

                    if (!result.clear() && result.ticks<k) {
                        ++stats.earlyDeaths;
                        stop=std::min(stop,k-1);
                        // A peer input could still alter that collision.
                        if (t.peer>0 && t.peer<=result.ticks) stop=cap;
                        else { valid=false; break; }
                    }
                }
                if (base[i].clear() && !result.clear()) valid=false;
                if ((base[i].clear() || result.clear()) && !preserves(base[i],result)) valid=false;
                if (!base[i].clear() && result.clear()) saved+=rows[i].weight;
                if (saved+remaining<score[best]) valid=false;
            }
            if (!valid || saved<score[best]) continue;
            if (!saved) {
                eligible[k]=!coast.clear() && coast.ticks>k;
                coastResult[k]=coast;
                continue;
            }
            for (int g=0;g<ng && valid;++g) {
                int edge=guard[g];
                if (g>=seen) {
                    checked[g]=run(0,{edge},&base[0]);
                    if (!known(checked[g])) return best;
                    ++seen;
                }
                if (!checked[g].clear()) continue;
                if (edge<=k) {
                    valid=queuedSafe(k,edge,checked[g],coast);
                    continue;
                }
                auto result=run(k,{edge},&coast);
                if (result.outcome==Outcome::Unknown) {valid=false;break;}
                if (!known(result)) return best;
                valid=result.clear() && preserves(checked[g],result);
            }
            if (!valid) continue;
            score[k]=saved;
            if (!best || saved>score[best] || (saved==score[best] && k<best)) best=k;
            if (saved==possible && !t.continuousMode && !t.dual) break;
        }
        bool fallback=false;
        for (int k=1;k<=cap;++k) fallback|=eligible[k];
        if (!best && fallback && EXTRA_PROBES>0 && !base[0].clear() &&
            (t.continuousMode || t.mixed || t.shift || t.robot || t.rapid || switchSeen) &&
            clickMs()<Buffer::budgetMs*.45) {
            // Screen all guard rows just once. This search is speculative,
            // so require an immediate miss at every tested single edge.
            for (int i=1;i<n;++i) if (base[i].clear()) return 0;
            for (int g=0;g<ng;++g) {
                if (g>=seen) checked[g]=run(0,{guard[g]},&base[0]);
                if (checked[g].outcome!=Outcome::Death) return 0;
            }
            for (int edge=1;edge<=std::min(base[0].ticks,st(40));++edge) {
                bool done=false;
                for (int i=1;i<n;++i) done|=rows[i].future==Future{edge};
                for (int j=0;j<ng;++j) done|=guard[j]==edge;
                if (!done && run(0,{edge},&base[0]).outcome!=Outcome::Death) return 0;
            }
            int pivot=std::clamp(p>0?p:st(14),1,st(40));
            int extra=0;
            for (int j=0;j<2*st(40);++j) {
                int edge=pivot+((j&1)?(j+1)/2:-j/2);
                if (edge<1 || edge>=horizon || edge>st(40)) continue;
                bool sampled=false;
                for (int i=1;i<n;++i) sampled|=rows[i].future==Future{edge};
                if (sampled) continue;
                for(int k=1;k<=cap && k<edge;++k) {
                    if (!eligible[k] || coastResult[k].ticks<edge) continue;
                    if (++extra>std::min(EXTRA_PROBES,32)) return 0;
                    auto r=run(k,{edge},&coastResult[k]);
                    if (!known(r)) return 0;
                    if (!r.clear()) continue;
                    auto original=run(0,{edge},&base[0]);
                    if (original.outcome!=Outcome::Death) return 0;
                    if (preserves(original,r)) { ++stats.extraChoices; return k; }
                }
            }
        }
        if (best && (t.dual || t.continuousMode)) {
            // Maximize the radius of the jointly safe, equal-score window.
            for (int k=2;k<cap;++k) if (score[k]==score[best] &&
                score[k-1]==score[k] && score[k+1]==score[k]) return k;
        }
        return best;
    }

    void refineSequence(Forecast f, EdgeQueue& plan) {
        auto evaluate = [&](EdgeQueue const& candidate) {
            buf.incomplete = false;
            f.sequence = &candidate;
            auto result = simulate(f,0,-1);
            if (result.outcome == Outcome::Timeout) ++stats.timeouts;
            if (result.outcome == Outcome::Unknown) ++stats.unsupported;
            return result;
        };
        auto original = evaluate(plan);
        if (original.outcome != Outcome::Death) return;
        // At most C(5,2) = 10 distinct schedules. Prefer preserving prior
        // decisions and the spacing of real edges. Entries stay in FIFO order.
        struct Candidate { EdgeQueue q; int cost; };
        std::array<Candidate,10> choices{};
        int count = 0;
        for (unsigned mask=1;mask<32;++mask) {
            int j=0, cost=0;
            auto q=plan;
            for (int t=0;t<=FIXED_BUFFER_TICKS;++t) {
                if (!(mask & (1u<<t))) continue;
                if (j>=plan.count || q.entries[j].elapsed+t>FIXED_BUFFER_TICKS) { j=-1; break; }
                cost += (j==plan.count-1?1:3)*std::abs(q.entries[j].ticksLeft-t);
                q.entries[j++].ticksLeft=t;
            }
            if (j!=plan.count || !cost) continue;
            int insert = count++;
            while (insert && choices[insert-1].cost>cost) {
                choices[insert]=choices[insert-1];
                --insert;
            }
            choices[insert]={q,cost};
        }
        for (int i=0;i<count && !clickOverTime();++i) {
            auto trial=evaluate(choices[i].q);
            if (trial.clear() && preserves(original,trial) && !clickHardOverTime()) {
                plan=choices[i].q;
                ++stats.replans;
                return;
            }
        }
    }

    bool intercept(PlayLayer* layer, bool down, bool isPlayer1) {
#if CBF_PROFILE
        profile::Sample sample(layer->m_gameState.m_isDualMode);
#endif
        ClickTimer timer;
        ++stats.inputs;
        buf.incomplete = false;
        int idx = isPlayer1 ? 0 : 1;
        auto& ch = buf.chan[idx];
        ch.realInput = down;
        closeObservation();
        auto forward = [&]() {
            ch.appliedInput = down;
            ch.shift = 0;
            return false;
        };
        auto* controlled = controlledPlayer(layer, isPlayer1);
        auto* first = layer->m_player1;
        bool dual = layer->m_gameState.m_isDualMode && layer->m_player2;
        auto* second = dual ? layer->m_player2 : nullptr;
        bool independent = dual && layer->m_level && layer->m_level->m_twoPlayerMode;
        if (!first || !controlled || first->m_isDead || controlled->m_isDead ||
            controlled->m_controlsDisabled || controlled->m_isLocked) {
            ch.resetPending();
            return forward();
        }
        if (ch.queue.empty() && ch.appliedInput == down) return false;

        int lane = controlled == second ? 1 : 0;
        float fraction = 0.f;
        if (Buffer::cbfSync && buf.updatingPlayer == lane && std::abs(buf.tickDeltaCoord[lane]) > 0.01f) {
            fraction = std::clamp((travelCoord(controlled)-buf.tickStartCoord[lane]) /
                                  buf.tickDeltaCoord[lane], 0.f, 0.999f);
        }
        buf.firstStep = std::clamp(1.f - fraction, 0.05f, 1.f);
        struct ResetStep { ~ResetStep() { buf.firstStep = 1.f; } } resetStep;
        int early = fraction > 0.f ? 1 : 0;
        int gap = st(controlled->m_isShip ? 6 : 18);
        ch.rapid = ch.sinceInput < gap ? std::min(SPAM_STREAK,ch.rapid+1) : 0;
        ch.sinceInput = 0;
        bool rapid = ch.rapid >= SPAM_STREAK;
        Forecast f;
        f.layer = layer;
        f.players[0] = first;
        f.players[1] = second;
        f.initial[0] = gameHolds(first);
        f.initial[1] = gameHolds(second);
        f.down = down;
        f.early = early;
        f.mask = independent ? 1 << lane : 3;
        if (independent) {
            f.otherLane = 1 - lane;
            f.otherEdges = buf.chan[1-idx].queue;
        }
        auto* peer = !independent && dual ? (lane ? first : second) : nullptr;
        bool flying = continuous(controlled) || continuous(peer);
        bool robot = controlled->m_isRobot || (peer && peer->m_isRobot);
        bool pulse = controlled->m_isBird || controlled->m_isSwing ||
                     (peer && (peer->m_isBird || peer->m_isSwing));
        auto queue = [&](int k) {
            ch.shift = k;
            ch.queue.append(std::max(0,k-early),down,early);
            ++stats.deferred;
            return true;
        };
        // Releases are tested even on the ground. A delayed press never
        // implies a delayed release if the player has entered a different mode.
        int maxDelay = std::min(FIXED_BUFFER_TICKS, st(FIXED_BUFFER_TICKS));
        bool fast = rapid && (flying || pulse || controlled->m_isBall);
        bool wave = controlled->m_isDart || (peer && peer->m_isDart);
        // Use a common endpoint for all candidates. Give staggered dual gates
        // and robot landings room even when the current stream is rapid.
        f.horizon=st(robot ? 120 : dual ? 92 : wave ? 72 : fast ? 56 :
                       flying || pulse ? 72 : 110);
        f.extension = st(72);
        // When a second physical edge arrives before the first is sent, test
        // those two *actual* inputs together. Never borrow extra delay.
        if (!ch.queue.empty()) {
            EdgeQueue proposed = ch.queue;
            int offset = rapid ? 0 : ch.shift-early;
            if (!proposed.append(offset,down,early)) {
                do {
                    auto oldest=ch.queue.pop();
                    ++stats.overflows;
#if CBF_TRACE
                    geode::log::info("CBF2 A {} {} {} {} {}",attempt,tickCount-traceOrigin,oldest.id,idx,int(oldest.down));
#endif
                    if (oldest.down!=ch.appliedInput) sendButton(layer,idx,oldest.down);
                } while (!ch.queue.append(offset,down,early));
                return true;
            }
            if (proposed.count > ch.queue.count && proposed.count <= 4) {
                ScopedClickWorld world(layer,first,f.horizon+f.extension);
                if (!buf.incomplete) refineSequence(f,proposed);
            }
            ch.queue = proposed;
            return true;
        }
        unsigned mode=static_cast<unsigned>(kindOf(controlled));
        auto timing=predictTiming(ch,mode,down,f.horizon,rapid,dual,
            dual && kindOf(first)!=kindOf(second),flying,robot,pulse);
        if (independent) {
            auto const& other=buf.chan[1-idx];
            auto* partner=lane ? first : second;
            unsigned m=static_cast<unsigned>(kindOf(partner));
            auto est=estimate(other.realInput ? other.holds[m] : other.gaps[m],tickCount);
            int age=tickCount-other.rhythm.start;
            int offset=st(est.primary)-age;
            int last=f.otherEdges.count ? f.otherEdges.entries[f.otherEdges.count-1].ticksLeft+early : 0;
            if (other.rhythm.start>=0 && est.regular && offset>last && offset<f.horizon &&
                !partner->m_controlsDisabled && !partner->m_isLocked) {
                timing.peer=offset;
                f.peerDown=!other.realInput;
            }
        }
        ScopedClickWorld world(layer,first,f.horizon+f.extension);
        if (buf.incomplete) { ++stats.unsupported; return forward(); }
        auto test=[&](int k,Future future) {
            f.nextPhysical=future.edge;
            f.secondPhysical=future.again;
            f.peerPhysical=future.other;
            buf.incomplete=false;
            auto result=simulate(f,k,-1);
            if (result.outcome==Outcome::Timeout) ++stats.timeouts;
            if (result.outcome==Outcome::Unknown) ++stats.unsupported;
            if (result.outcome==Outcome::Death && result.lane>=0 && result.lane<2)
                ++stats.excluded[result.lane][k];
            return result;
        };
        auto const& key=ch.rhythm.pending;
        auto& hint=delayHints[key.slot()];
        int prior=(hint.key==key && attempt-hint.attempt<=16) ? hint.delay : 0;
        int k=guardedSearch(maxDelay,timing,f.horizon,prior,test);
        if (!k || clickHardOverTime()) return forward();
        hint={key,attempt,k};
        observeUntil=tickCount+f.horizon+1;
        return queue(k);
    }

#if CBF_REPLAY
    namespace lab {
        void step(PlayLayer* layer) {
            if (!active) return;
            int now=frame();
            if (!started) { cursor=0;started=true; }
            auto* first=layer->m_player1;
            auto* second=layer->m_gameState.m_isDualMode?layer->m_player2:nullptr;
            if (!first) { active=false; return; }
            state(false,now,first,second);
            if (now>=cbfcase::stop) { stop(false);return; }
            if (now==targetTick()) {
                auto e=cbfcase::events[cbfcase::target];
                if (run==0) {
                    recordRealInput(e.down,e.channel==0,layer);
                    auto old=buf.chan[e.channel];
                    bool q=intercept(layer,e.down,e.channel==0);
                    auto const& c=buf.chan[e.channel];
                    int d=q && c.queue.count ? c.queue.entries[0].ticksLeft : 0;
                    geode::log::info("CBF2 P {} {} {}",run,d,int(e.down));
                    buf.chan[e.channel]=old;
                    observeUntil=-1;
                }
                Forecast f;
                f.layer=layer;
                f.players[0]=first;
                f.players[1]=second;
                f.initial[0]=gameHolds(first);
                f.initial[1]=gameHolds(second);
                f.horizon=cbfcase::stop-now;
                f.diagnostic=true;
                buf.incomplete=false;
                ScopedClickWorld world(layer,first,f.horizon);
                Trial trial{};
                if (!buf.incomplete) trial=simulate(f,0,-1);
                geode::log::info("CBF2 T {} {} {} {}",run,int(trial.outcome),trial.ticks,trial.lane);
            }
            while (cursor<cbfcase::size && due(cursor)==now) {
                auto e=cbfcase::events[cursor++];
                auto& ch=buf.chan[e.channel];
                if (now<targetTick() && run==0) {
                    recordRealInput(e.down,e.channel==0,layer);
                    auto* p=controlledPlayer(layer,e.channel==0);
                    int gap=st(p && p->m_isShip?6:18);
                    ch.rapid=ch.sinceInput<gap?std::min(SPAM_STREAK,ch.rapid+1):0;
                    ch.sinceInput=0;
                }
                ch.realInput=e.down;
                sendButton(layer,e.channel,e.down);
                geode::log::info("CBF2 A {} {} {} {} {}",run,now,cursor-1,e.channel,int(e.down));
            }
        }
    }
#endif

    void deliverChannel(PlayLayer* layer, int chIdx) {
        auto& ch = buf.chan[chIdx];
        if (ch.sinceInput <= 998) {
            ++ch.sinceInput;
        }
        if (layer->m_player1 && layer->m_player1->m_isDead) {
            return;
        }
        if (ch.queue.empty()) {
            if (ch.appliedInput != ch.realInput) {
                sendButton(layer, chIdx, ch.realInput);
            }
            return;
        }
        bool down = false;
#if CBF_TRACE
        auto id=ch.queue.entries[0].id;
#endif
        if (ch.queue.advance(down)) {
#if CBF_TRACE
            geode::log::info("CBF2 A {} {} {} {} {}",attempt,tickCount-traceOrigin-1,id,chIdx,int(down));
#endif
            if (ch.queue.empty()) ch.shift = 0;
            if (down != ch.appliedInput) sendButton(layer, chIdx, down);
        }
    }

    inline void deliverPending(PlayLayer* layer) {
        updateWatched(layer);
        deliverChannel(layer, 0);
        deliverChannel(layer, 1);
    }

    bool handleSimPortal(PlayerObject* player, GameObject* object, uint64_t bit, CCRect& ghostRect, bool& haveRect) {
        auto& ignored = buf.ignored[player == buf.ghost1 ? 0 : 1];
        auto const& startRect = player == buf.ghost1 ? buf.realRect1 : buf.realRect2;
        bool stop = (STOP_TYPES & bit) != 0;
        bool size = (SIZE_TYPES & bit) != 0;
        float speed = (stop || size) ? 0.f : speedPortalValue(object->m_objectID);
        if (!stop && !size && speed <= 0.f) {
            return false;
        }

        if (!haveRect) {
            ghostRect = player->getObjectRect();
            haveRect = true;
        }
        if (ghostRect.intersectsRect(object->getObjectRect())) {
            if (stop) {
                if (!ignored.empty() && vecContains(ignored, object)) return true;
                auto const& r = object->getObjectRect();
                if (buf.simTick == 0 && player->m_lastActivatedPortal == object && r.intersectsRect(startRect)) {
                    ignored.push_back(object);
                    watchRepeatable(object,player);
                    return true;
                }
                if (Buffer::portalPredict && isGhost(player) &&
                    (((MODE_TYPES & bit) && setGhostMode(player, object->m_objectType)) ||
                     ghostTeleport(player, object) ||
                     ghostSoloPortal(player, object) ||
                     ghostDualPortal(player, object))) {
                    // A solo portal activated by P2 may just have moved
                    // that player into the primary simulation slot.
                    auto* active=buf.simSecond ? player : buf.ghost1;
                    buf.ignored[active==buf.ghost1?0:1].push_back(object);
                    watchRepeatable(object,active);
                    haveRect = false;
                    return true;
                }
                buf.ghostHitPortal = true;
            } else if (size) {
                bool mini = object->m_objectType == GameObjectType::MiniSizePortal;
                if ((player->m_vehicleSize < 1.f) != mini) {
                    (player == buf.ghost1 ? buf.ghostNeedsScaleRestore1 : buf.ghostNeedsScaleRestore2) = true;
                    player->togglePlayerScale(mini, true);
                    haveRect = false;
                }
            } else {
                if (player->m_playerSpeed != speed) buf.transition = buf.simTick;
                player->m_playerSpeed = speed;
            }
        }
        return true;
    }
}

// -----------------------------------------------------------------------------
// Mod Initialization & Hooks
// -----------------------------------------------------------------------------
$on_mod(Loaded) {
    watched.reserve(ACTIVE_WATCH_CAP);
    movers.reserve(ACTIVE_WATCH_CAP);
    firedMoves.reserve(64);
    pendingSpawns.reserve(64);
    scriptedMoves.reserve(SCRIPTED_TRIGGER_LIMIT);
    scriptedObjects.reserve(SCRIPTED_OBJECT_LIMIT);
    buf.snapshots.reserve(64);
    buf.simUsed.reserve(64);
    buf.orbsUsed.reserve(32);

    buf.simEnabled.reserve(96);
    for (auto& list : buf.ignored) list.reserve(32);
    for (auto& list : buf.repeatable) list.reserve(8);

}

class $modify(BufPlayLayer, PlayLayer) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("PlayLayer::destroyPlayer", HOOK_PRIORITY);
        (void)self.setHookPriority("PlayLayer::playEndAnimationToPos", HOOK_PRIORITY);
        (void)self.setHookPriority("PlayLayer::spawnCircle", HOOK_PRIORITY);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (buf.simulating && isGhost(player)) {
            if (!buf.ghostDied) buf.deathLane=player==buf.ghost2 ? 1 : 0;
            buf.ghostDied = true;
            return;
        }
        bool wasDead = player && player->m_isDead;
        PlayLayer::destroyPlayer(player, object);
        if (!player || wasDead || !player->m_isDead) {
            return;
        }
        if (buf.owner != this) return;
#if CBF_REPLAY
        lab::stop(true);
#endif
#if CBF_TRACE
        traceEnd();
#endif
        closeObservation(true);
        if (buf.chan[0].appliedInput) sendButton(this, 0, false);
        if (buf.chan[1].appliedInput) sendButton(this, 1, false);
        buf.chan[0].fullReset();
        buf.chan[1].fullReset();
    }

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) {
            return false;
        }
        dropGhosts();
        if (this->m_isPlatformer) return true;
        buf.ghost1 = makeGhost(this);
        buf.ghost2 = makeGhost(this);
        if (!buf.ghost1 || !buf.ghost2) { dropGhosts(); return true; }
        buf.ghostLayerBase = buf.ghostLayer->getChildrenCount();
        buf.chan[0].fullReset();
        buf.chan[1].fullReset();
        buf.owner = this;
        stats = {};
        landmarks.fill(Landmark{});
        delayHints.fill(DelayHint{});
        attempt=1;
        tickCount = 0;
        observeUntil = -1;
        for (auto& c : buf.chan) { c.holds = {}; c.gaps = {}; }
        syncHeld(this);
        ensureLevelIndexed(this);
#if CBF_TRACE
        traceBegin(this);
#endif
#if CBF_REPLAY
        lab::start(this,true);
#endif
        return true;
    }

    void onQuit() {
        if (buf.owner == this) {
#if CBF_TRACE
            traceEnd();
#endif
            closeObservation();
#if CBF_REPORT
            geode::log::info("CBF decisions {} delayed {} survived-window {} died-in-window {} interrupted {} schedule-corrections {} cadence {} timeouts {} unsupported {}",
                stats.inputs,stats.deferred,stats.survived,stats.died,stats.interrupted,
                stats.replans,stats.cadenceUses,stats.timeouts,stats.unsupported);
            geode::log::info("CBF route forecasts {} phrase forecasts {} alternate choices {} trials {} steps {} overflows {}",
                stats.routeUses,stats.motifUses,stats.extraChoices,stats.trials,stats.steps,stats.overflows);
            geode::log::info("CBF timing changes {} reused deaths {} work caps {}",stats.changes,stats.reused,stats.workLimit);
            for (int lane=0;lane<2;++lane) {
                auto const& x=stats.excluded[lane];
                geode::log::info("CBF first fatal lane {} trials by delay 0..4 [{}, {}, {}, {}, {}]",lane+1,x[0],x[1],x[2],x[3],x[4]);
            }
#endif
            dropGhosts();
        }
        PlayLayer::onQuit();
    }

    void resetLevel() {
        if (buf.owner != this) {
            PlayLayer::resetLevel();
            return;
        }
#if CBF_TRACE
        traceEnd();
#endif
        if (buf.chan[0].appliedInput && !buf.chan[0].realInput) sendButton(this, 0, false);
        if (buf.chan[1].appliedInput && !buf.chan[1].realInput) sendButton(this, 1, false);
        buf.tickLength = TICK;
        buf.tickDeltaCoord[0] = buf.tickDeltaCoord[1] = 0.f;
        buf.updatingPlayer = -1;
        buf.chan[0].resetPending();
        buf.chan[1].resetPending();
        closeObservation();
        if (++attempt==0) { landmarks.fill(Landmark{}); attempt=1; }
        for (auto& c : buf.chan) {
            c.context=0;
            c.rhythm={};
            c.holds={};
            c.gaps={};
        }
        buf.chan[0].gapTick = buf.chan[1].gapTick = -1;
        buf.chan[0].pressTick = -1;
        buf.chan[1].pressTick = -1;
        buf.chan[0].rapid = buf.chan[1].rapid = 0;
        buf.chan[0].sinceInput = buf.chan[1].sinceInput = 999;
        firedMoves.clear();
        pendingSpawns.clear();
        watched.clear();
        movers.clear();
        dynScanCursor = 0;
        watchRefresh = -1;
        watchedPlayers = 0;
        overflowUntil = -1;

        if (buf.ghost1) {
            buf.ghost1->stopAllActions();
            buf.ghost1->stopParticles();
        }
        if (buf.ghost2) {
            buf.ghost2->stopAllActions();
            buf.ghost2->stopParticles();
        }
        sweepGhostLayer();

        buf.resetting = true;
        PlayLayer::resetLevel();
        buf.resetting = false;
        if (buf.owner == this) {
            syncHeld(this);
#if CBF_TRACE
            traceBegin(this);
#endif
#if CBF_REPLAY
            lab::start(this,false);
#endif
        }
    }

    void playEndAnimationToPos(CCPoint position) {
        if (buf.simulating) return;
        PlayLayer::playEndAnimationToPos(position);
    }

    void spawnCircle() {
        if (buf.simulating) return;
        PlayLayer::spawnCircle();
    }
};

class $modify(BufEditorLayer, LevelEditorLayer) {
    bool init(GJGameLevel* level, bool noUI) {
        bool ok = LevelEditorLayer::init(level, noUI);
        dropGhosts();
        return ok;
    }
};

class $modify(BufHardStreak, HardStreak) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("HardStreak::addPoint", HOOK_PRIORITY);
    }

    void addPoint(CCPoint point) {
        if (buf.simulating ||
            (buf.ghost1 && this == buf.ghost1->m_waveTrail) ||
            (buf.ghost2 && this == buf.ghost2->m_waveTrail)) {
            return;
        }
        HardStreak::addPoint(point);
    }
};

class $modify(BufEffectGameObject, EffectGameObject) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("EffectGameObject::triggerObject", HOOK_PRIORITY);
    }

    void triggerObject(GJBaseGameLayer* layer, int uniqueID, std::vector<int> const* remapKeys) {
        if (buf.simulating) {
            if (!layer) { buf.incomplete = true; return; }
            if (m_objectID == 1049 && m_targetGroupID > 0 && (!remapKeys || remapKeys->empty()))
                simToggle(layer->getGroup(m_targetGroupID), m_activateGroup);
            else if (m_objectID == 1268 || isMoverTriggerID(m_objectID) || m_objectID == 1616)
                buf.incomplete = true;
            return;
        }
        if (!buf.owner || layer != buf.owner) {
            EffectGameObject::triggerObject(layer, uniqueID, remapKeys);
            return;
        }
        if (m_objectID == 1616 && Buffer::predictTriggers && m_targetGroupID > 0) {
            int gid = m_targetGroupID;
            std::erase_if(firedMoves, [gid](FiredMove const& fm) { return fm.targetGroupID == gid; });
            std::erase_if(pendingSpawns, [gid](PendingSpawn const& p) { return p.group == gid; });
        } else if ((m_objectID == 901 || m_objectID == 1346) && Buffer::predictTriggers && m_duration > 0.f) {
            bool updated = false;
            for (auto& fm : firedMoves) {
                if (fm.trigger == this) {
                    fm.tick = tickCount;
                    fm.targetGroupID = m_targetGroupID;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                if (firedMoves.size() >= 48 && lastPruneTick != tickCount) {
                    lastPruneTick = tickCount;
                    pruneExpiredTriggers();
                }
                if (firedMoves.size() < 48) {
                    firedMoves.push_back({ this, tickCount, m_targetGroupID });
                } else overflowUntil = std::max(overflowUntil,tickCount + st(120));
            }
        }
        EffectGameObject::triggerObject(layer, uniqueID, remapKeys);
    }

    void playTriggerEffect() {
        if (buf.simulating) return;
        EffectGameObject::playTriggerEffect();
    }

    void animationTriggered() {
        if (buf.simulating) return;
        EffectGameObject::animationTriggered();
    }
};

class $modify(BufGameObject, GameObject) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("GameObject::playShineEffect", HOOK_PRIORITY);
    }

    void playShineEffect() {
        if (buf.simulating) return;
        GameObject::playShineEffect();
    }

    void playDestroyObjectAnim(GJBaseGameLayer* layer) {
        if (buf.simulating) return;
        GameObject::playDestroyObjectAnim(layer);
    }
};

class $modify(BufRingObject, RingObject) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("RingObject::powerOnObject", HOOK_PRIORITY);
        (void)self.setHookPriority("RingObject::spawnCircle", HOOK_PRIORITY);
        (void)self.setHookPriority("RingObject::triggerActivated", HOOK_PRIORITY);
    }

    void powerOnObject(int state) {
        if (buf.simulating) return;
        RingObject::powerOnObject(state);
    }

    void spawnCircle() {
        if (buf.simulating) return;
        RingObject::spawnCircle();
    }

    void triggerActivated(float xPosition) {
        if (buf.simulating) return;
        RingObject::triggerActivated(xPosition);
    }
};

class $modify(BufPlayerObject, PlayerObject) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("PlayerObject::playSpiderDashEffect", HOOK_PRIORITY);
        (void)self.setHookPriority("PlayerObject::update", HOOK_PRIORITY);
        (void)self.setHookPriority("PlayerObject::incrementJumps", HOOK_PRIORITY);
        (void)self.setHookPriority("PlayerObject::ringJump", HOOK_PRIORITY);
    }

    void update(float dt) {
        if (buf.simulating) {
            PlayerObject::update(dt);
            return;
        }
        auto* layer = GameManager::get()->m_playLayer;
        if (!layer || buf.owner != layer) {
            PlayerObject::update(dt);
            return;
        }
        bool isP1 = (this == layer->m_player1);
        bool isP2 = (this == layer->m_player2);

        if (isP1 && dt > 0.f && !buf.resetting) {
#if CBF_REPLAY
            lab::step(layer);
#endif
            ++tickCount;
            if (observeUntil >= 0 && tickCount >= observeUntil) closeObservation();
            deliverPending(layer);
        }

        int pIdx = isP1 ? 0 : (isP2 ? 1 : -1);
        if (pIdx >= 0) {
            buf.tickStartCoord[pIdx] = travelCoord(this);
            buf.updatingPlayer = pIdx;
        }

        PlayerObject::update(dt);

        if (pIdx >= 0) {
            buf.updatingPlayer = -1;
            float delta = travelCoord(this) - buf.tickStartCoord[pIdx];
            if (std::abs(delta) > 0.01f) {
                buf.tickDeltaCoord[pIdx] = delta;
            }
            if (isP1 && dt >= 0.08f && dt <= 0.6f) {
                float avg = buf.tickLength;
                buf.tickLength = (avg > 0.05f) ? (avg * 0.9f + dt * 0.1f) : dt;
            }
        }
    }

    void incrementJumps() {
        if (buf.simulating) return;
        PlayerObject::incrementJumps();
    }

    bool ghostEffect() {
        return buf.simulating && isGhost(this);
    }

    void spawnCircle() { if (!ghostEffect()) PlayerObject::spawnCircle(); }
    void spawnDualCircle() { if (!ghostEffect()) PlayerObject::spawnDualCircle(); }
    void spawnPortalCircle(ccColor3B color, float startRadius) { if (!ghostEffect()) PlayerObject::spawnPortalCircle(color, startRadius); }
    void spawnScaleCircle() { if (!ghostEffect()) PlayerObject::spawnScaleCircle(); }
    void playBumpEffect(int objectType, GameObject* object) { if (!ghostEffect()) PlayerObject::playBumpEffect(objectType, object); }
    void playSpawnEffect() { if (!ghostEffect()) PlayerObject::playSpawnEffect(); }
    void createFadeOutDartStreak() { if (!ghostEffect()) PlayerObject::createFadeOutDartStreak(); }
    void fadeOutStreak2(float duration) { if (!ghostEffect()) PlayerObject::fadeOutStreak2(duration); }
    void playDynamicSpiderRun() { if (!ghostEffect()) PlayerObject::playDynamicSpiderRun(); }
    void animatePlatformerJump(float scale) { if (!ghostEffect()) PlayerObject::animatePlatformerJump(scale); }
    void runBallRotation(float speed) { if (!ghostEffect()) PlayerObject::runBallRotation(speed); }
    void runBallRotation2() { if (!ghostEffect()) PlayerObject::runBallRotation2(); }
    void runNormalRotation(bool notNormalMode, float speed) { if (!ghostEffect()) PlayerObject::runNormalRotation(notNormalMode, speed); }
    void toggleGhostEffect(GhostType type) { if (!ghostEffect()) PlayerObject::toggleGhostEffect(type); }
    void activateStreak() { if (!ghostEffect()) PlayerObject::activateStreak(); }

    void playSpiderDashEffect(CCPoint from, CCPoint to) {
        if (buf.simulating) return;
        PlayerObject::playSpiderDashEffect(from, to);
    }

    void ringJump(RingObject* ring, bool skipCheck) {
        if (buf.simulating) {
            if (!isGhost(this) || !ring || isOrbUsedByGhost(ring, this)) {
                return;
            }
            snapshotObject(ring);
            double vy = m_yVelocity;
            bool upsideDown = m_isUpsideDown;
            bool dashing = m_isDashing;
            CCPoint oldPos = getPosition();
            PlayerObject::ringJump(ring, skipCheck);
            if (m_yVelocity != vy || m_isUpsideDown != upsideDown || m_isDashing != dashing || getPosition() != oldPos) {
                markOrbUsedByGhost(ring, this);
                auto& used = buf.orb[this == buf.ghost1 ? 0 : 1];
                if (!used) used = ring;
            }
            return;
        }
        PlayerObject::ringJump(ring, skipCheck);
    }

    void startDashing(DashRingObject* ring) {
        if (buf.simulating && isGhost(this)) {
            if (!ring) { buf.incomplete = true; return; }
            snapshotObject(ring);
            if (isOrbUsedByGhost(ring, this)) {
                return;
            }
            markOrbUsedByGhost(ring, this);
            auto& used = buf.orb[this == buf.ghost1 ? 0 : 1];
            if (!used) used = ring;
        }
        PlayerObject::startDashing(ring);
    }
};

class $modify(BufBaseGameLayer, GJBaseGameLayer) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("GJBaseGameLayer::canBeActivatedByPlayer", HOOK_PRIORITY);
        (void)self.setHookPriority("GJBaseGameLayer::handleButton", HOOK_PRIORITY);
        (void)self.setHookPriority("GJBaseGameLayer::collisionCheckObjects", HOOK_PRIORITY);
        (void)self.setHookPriority("GJBaseGameLayer::playerTouchedRing", HOOK_PRIORITY);
        (void)self.setHookPriority("GJBaseGameLayer::flipGravity", HOOK_PRIORITY);
        (void)self.setHookPriority("GJBaseGameLayer::gameEventTriggered", HOOK_PRIORITY);
        (void)self.setHookPriority("GJBaseGameLayer::playerWillSwitchMode", HOOK_PRIORITY);
        (void)self.setHookPriority("GJBaseGameLayer::claimParticle", HOOK_PRIORITY);
        (void)self.setHookPriority("GJBaseGameLayer::spawnParticle", HOOK_PRIORITY);
    }

    cocos2d::CCParticleSystemQuad* claimParticle(std::string key, int zLayer) {
        if (buf.simulating) return nullptr;
        return GJBaseGameLayer::claimParticle(key, zLayer);
    }

    cocos2d::CCParticleSystemQuad* spawnParticle(char const* plist, int tag, cocos2d::tCCPositionType posType, cocos2d::CCPoint pos) {
        if (buf.simulating) return nullptr;
        return GJBaseGameLayer::spawnParticle(plist, tag, posType, pos);
    }

    bool canBeActivatedByPlayer(PlayerObject* player, EffectGameObject* object) {
        if (buf.simulating) {
            if (!isGhost(player) || !object) return false;
            if (typeinfo_cast<RingObject*>(object)) {
                if (isOrbUsedByGhost(object, player)) return false;
                auto& snap = snapshotObject(object);
                bool secondary = player == buf.ghost2 || buf.g1IsRealP2;
                if (!object->m_isMultiActivate && (secondary ? snap.byP2 : snap.byP1)) return false;
                return true;
            }
            if (isSimUsedByGhost(object, player) ||
                (player->m_lastActivatedPortal == object && (!object->m_isMultiActivate || buf.simTick == 0))) {
                return false;
            }
            auto& snap = snapshotObject(object);
            if (!object->m_isMultiActivate) {
                bool realAlreadyTriggered = (player == buf.ghost1)
                    ? (buf.g1IsRealP2 ? snap.byP2 : snap.byP1)
                    : snap.byP2;
                if (realAlreadyTriggered) {
                    markSimUsedByGhost(object, player);
                    return false;
                }
            }
            markSimUsedByGhost(object, player);
            return true;
        }
        return GJBaseGameLayer::canBeActivatedByPlayer(player, object);
    }

    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objects, int objectCount, float dt) {
        if (!buf.simulating) {
            GJBaseGameLayer::collisionCheckObjects(player, objects, objectCount, dt);
            return;
        }
        if (buf.redirected) return;
        if (!objects || objectCount < 0 || static_cast<size_t>(objectCount) > objects->size() || !isGhost(player)) {
            buf.incomplete = true;
            return;
        }
        static bool resolving = false;
        if (resolving) { buf.incomplete = true; return; }
        struct Release { bool& flag; ~Release() { flag = false; } } release{resolving};
        resolving = true;
        static std::vector<GameObject*> relevant;
        relevant.clear();
        size_t capacity = static_cast<size_t>(objectCount) + 32;
        if (relevant.capacity() < capacity)
            relevant.reserve(std::max(capacity, relevant.capacity()*2));

        // Deduplicate injected objects. A crowded bucket falls back to the current list.
        struct DedupSlot {
            GameObject* ptr = nullptr;
            uint32_t gen = 0;
        };
        static std::array<DedupSlot, 2048> dedupTable {};
        static uint32_t dedupGen = 0;
        bool const needDedup = (!movers.empty() || !scriptedObjects.empty() || !buf.simEnabled.empty());
        if (needDedup && ++dedupGen == 0) {
            dedupTable.fill({});
            dedupGen = 1;
        }

        auto dedupMark = [&](GameObject* obj) -> bool {
            if (!needDedup) return true;
            size_t idx = (reinterpret_cast<uintptr_t>(obj) >> 4) & (dedupTable.size() - 1);
            for (size_t probe = 0; probe < 16; ++probe) {
                auto& slot = dedupTable[(idx + probe) & (dedupTable.size() - 1)];
                if (slot.gen != dedupGen) {
                    slot.ptr = obj;
                    slot.gen = dedupGen;
                    return true;
                }
                if (slot.ptr == obj) {
                    return false;
                }
            }
            return std::find(relevant.begin(), relevant.end(), obj) == relevant.end();
        };

        constexpr uint64_t keep = COLLIDING_TYPES | INTERACT_TYPES;
        static std::vector<GameObject*> woke;
        woke.clear();
        struct RestoreGroups {
            std::vector<GameObject*>& objects;
            ~RestoreGroups() {
                for (auto* object : objects) object->m_isGroupDisabled = true;
                objects.clear();
            }
        } restore{woke};
        CCPoint pos = player->getPosition();
        bool haveRect = false;
        CCRect rect;
        auto visit = [&](GameObject* obj, bool injected) {
            if (buf.redirected || !obj || obj->m_isDisabled || obj->m_isDecoration || obj->m_isNoTouch) return;
            int state = overrides.get(obj);
            if (state < 0 || (obj->m_isGroupDisabled && state != 1)) return;
            if (!player->m_isSideways) {
                double range = 105.;
                if (injected || obj->m_width > 45 || obj->m_height > 45 ||
                    std::abs(obj->m_scaleX) > 2.5 || std::abs(obj->m_scaleY) > 2.5) {
                    range = 150. + std::max(std::abs(obj->m_width * obj->m_scaleX),
                                            std::abs(obj->m_height * obj->m_scaleY));
                }
                if (std::abs(obj->m_positionX-pos.x) > range ||
                    (!player->m_isSpider && std::abs(obj->m_positionY-pos.y) > range)) return;
            }
            uint64_t bit = typeBit(obj->m_objectType);
            if (!(keep & bit) || speedPortalValue(obj->m_objectID) > 0.f) {
                if (handleSimPortal(player,obj,bit,rect,haveRect)) {
                    if (!haveRect) pos = player->getPosition();
                }
                return;
            }
            if (!dedupMark(obj)) return;
            if (obj->m_isGroupDisabled) {
                woke.push_back(obj);
                obj->m_isGroupDisabled = false;
            }
            // A bounding-box overlap at the start isn't proof a hazard is safe.
            // Keep it in the native collision check, including on re-entry.
            relevant.push_back(obj);
        };
        if (!needDedup && overrides.count == 0) {
            // Most lists are static. Do the cheap position checks before scale
            // or shape tests. Keep unusually large objects in the native pass.
            for (int i = 0; i < objectCount; ++i) {
                if (buf.redirected) break;
                auto* obj = (*objects)[i];
                if (!obj || obj->m_isDisabled || obj->m_isGroupDisabled ||
                    obj->m_isDecoration || obj->m_isNoTouch) continue;
                if (!player->m_isSideways && (std::abs(obj->m_positionX-pos.x) > 105. ||
                    (!player->m_isSpider && std::abs(obj->m_positionY-pos.y) > 105.)) &&
                    obj->m_width <= 45 && obj->m_height <= 45 &&
                    std::abs(obj->m_scaleX) <= 2.5 && std::abs(obj->m_scaleY) <= 2.5) continue;
                uint64_t bit = typeBit(obj->m_objectType);
                if ((keep & bit) && ((bit & (HAZARD_TYPES | typeBit(GameObjectType::Solid) |
                    typeBit(GameObjectType::Slope))) || speedPortalValue(obj->m_objectID) <= 0.f)) {
                    relevant.push_back(obj);
                } else if (handleSimPortal(player,obj,bit,rect,haveRect) && !haveRect) {
                    pos = player->getPosition();
                }
            }
        } else {
            for (int i = 0; i < objectCount; ++i) visit((*objects)[i],false);
        }
        for (auto const& m : movers) visit(m.object,true);
        for (auto const& o : scriptedObjects) if (!o.mover) visit(o.object,true);
        for (auto* obj : buf.simEnabled) visit(obj,true);

        if (!buf.redirected && !relevant.empty()) {
            GJBaseGameLayer::collisionCheckObjects(player, &relevant, static_cast<int>(relevant.size()), dt);
        }

    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (buf.simulating && static_cast<GJBaseGameLayer*>(this) == buf.owner) return;
        if (button == 1 && !buf.resetting && !buf.injecting && buf.owner && buf.owner == static_cast<GJBaseGameLayer*>(this) &&
            GameManager::get()->m_playLayer == buf.owner && !buf.owner->m_isPlatformer) {
            auto& ch = buf.chan[isPlayer1 ? 0 : 1];
#if CBF_REPLAY
            if (lab::active) {
                geode::log::info("CBF2 X {} external",lab::run);
                lab::active=false;
            }
#endif
            if (ch.realInput == down && !ch.queue.empty()) return;
#if CBF_TRACE
            bool physical=!traceClosed && ch.realInput!=down;
            if (physical) geode::log::info("CBF2 I {} {} {} {} {} {}",attempt,tickCount-traceOrigin,
                ++eventId,int(!isPlayer1),int(down),int(buf.updatingPlayer>=0));
#endif
            if (ch.realInput != down) recordRealInput(down, isPlayer1, buf.owner);
            bool held = intercept(buf.owner, down, isPlayer1);
#if CBF_TRACE
            if (physical) {
                int index=int(!isPlayer1);
                if (held && ch.queue.count) {
                    ch.queue.entries[ch.queue.count-1].id=eventId;
                    for (int i=0;i<ch.queue.count;++i) {
                        auto const& e=ch.queue.entries[i];
                        geode::log::info("CBF2 Q {} {} {} {} {} {}",attempt,tickCount-traceOrigin,e.id,index,
                            int(e.down),tickCount-traceOrigin+e.ticksLeft);
                    }
                } else geode::log::info("CBF2 A {} {} {} {} {}",attempt,tickCount-traceOrigin,eventId,index,int(down));
            }
#endif
            if (held) return;
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void playerTouchedRing(PlayerObject* player, RingObject* ring) {
        if (buf.simulating) {
            if (!isGhost(player) || !ring) return;
            snapshotObject(ring);
        }
        GJBaseGameLayer::playerTouchedRing(player, ring);
    }

    void flipGravity(PlayerObject* player, bool flip, bool noEffects) {
        if (buf.simulating) {
            if (isGhost(player)) {
                if (player->m_isUpsideDown != flip) buf.transition = buf.simTick;
                player->flipGravity(flip, true);
            }
            return;
        }
        GJBaseGameLayer::flipGravity(player, flip, noEffects);
    }

    void gameEventTriggered(GJGameEvent event, int material, int playerID) {
        if (buf.simulating) return;
        GJBaseGameLayer::gameEventTriggered(event, material, playerID);
    }

    void toggleGroupTriggered(int group, bool activate, std::vector<int> const& remapKeys, int triggerID, int controlID) {
        if (buf.simulating) {
            if (!remapKeys.empty()) { buf.incomplete = true; return; }
            if (auto* objects = this->getGroup(group)) {
                simToggle(objects, activate);
            }
            return;
        }
        GJBaseGameLayer::toggleGroupTriggered(group, activate, remapKeys, triggerID, controlID);
    }

    void spawnGroup(int group, bool ordered, double delay, std::vector<int> const& remapKeys, int triggerID, int controlID) {
        if (buf.simulating) { buf.incomplete = true; return; }
        if (!buf.owner || static_cast<GJBaseGameLayer*>(this) != buf.owner) {
            GJBaseGameLayer::spawnGroup(group, ordered, delay, remapKeys, triggerID, controlID);
            return;
        }
        if (Buffer::predictTriggers && delay > 0.0 && !ordered && remapKeys.empty() && group > 0) {
            if (pendingSpawns.size() >= 48 && lastPruneTick != tickCount) {
                lastPruneTick = tickCount;
                pruneExpiredTriggers();
            }
            if (pendingSpawns.size() < 64) {
                float tickLength = (buf.tickLength > 0.05f && buf.tickLength < 1.f) ? buf.tickLength : TICK;
                pendingSpawns.push_back({ group, tickCount + static_cast<int>(std::lround(delay * 60.0 / tickLength)) });
            } else overflowUntil = std::max(overflowUntil,tickCount + st(120));
        }
        GJBaseGameLayer::spawnGroup(group, ordered, delay, remapKeys, triggerID, controlID);
    }

    void toggleGroup(int id, bool activate) {
        if (buf.simulating) { simToggle(this->getGroup(id),activate); return; }
        GJBaseGameLayer::toggleGroup(id, activate);
    }

    void pickupItem(EffectGameObject* object) {
        if (buf.simulating) { buf.incomplete = true; return; }
        GJBaseGameLayer::pickupItem(object);
    }

    void updateCounters(int itemId, int value) {
        if (buf.simulating) { buf.incomplete = true; return; }
        GJBaseGameLayer::updateCounters(itemId, value);
    }

    void activateItemEditTrigger(ItemTriggerGameObject* object) {
        if (buf.simulating) { buf.incomplete = true; return; }
        GJBaseGameLayer::activateItemEditTrigger(object);
    }

    void activateItemCompareTrigger(ItemTriggerGameObject* object, std::vector<int> const& remapKeys) {
        if (buf.simulating) { buf.incomplete = true; return; }
        GJBaseGameLayer::activateItemCompareTrigger(object, remapKeys);
    }

    void playerWillSwitchMode(PlayerObject* player, GameObject* object) {
        if (buf.simulating) {
            buf.ghostHitPortal = true;
            return;
        }
        GJBaseGameLayer::playerWillSwitchMode(player, object);
    }
};
