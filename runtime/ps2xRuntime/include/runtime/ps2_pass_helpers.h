#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class PS2Memory;

// STAR 2026-11-29: a frame's extra passes (ps2_async_vif.h, setFrameDoubler) on several threads.
//
// A pass runs the frame's VIF1 stream once more: UNPACKs into VU1's data memory, VU1 programs, GIF packets out. One
// thread did the game's own run and every pass, one after the other; in a heavy place a run takes 8 ms and five of
// them do not fit in a frame of 33. Here the passes of a frame run side by side, each on a helper thread with a VIF1
// and a VU1 of its own, and their GIF packets are handed on in the passes' order.
//
// What a helper has of its own: a PS2Memory object that holds only VIF1's registers and VU1's two memories
// (ps2xNewVif1State; no RAM), a VU1Interpreter, a GIF arbiter. Before a frame's passes the worker has the state they
// start from copied (`snapshot`: the VIF1 and VU1 as the game's own run of the frame left them); each helper takes
// that as its own before its pass (`load`), so the game's VIF1 and VU1 are not touched by a pass at all.
// (Not in ps2_async_vif.h: generated code includes that one.)
namespace ps2x::asyncvif
{
    // How many helper threads the passes may have on this PC: PS2X_PASS_THREADS=<n> (0: none, the passes one after
    // the other on the worker as before), else by the number of the PC's cores. 0 as well while one of the VU1
    // diagnostics that keep their notes in one place is on (PS2X_VU1_CAPTURE, _TRACE, _VERIFY, _FRAMESTATS).
    int wantedPassHelpers();

    // The snapshots: kPassSnapshots of them, by number. One frame's passes use one; while the passes of two frames
    // are at work at the same time (setPassesDetached) each frame has its own.
    constexpr int kPassSnapshots = 4;
    struct PassHelperSetup
    {
        PS2Memory *memory = nullptr;        // the helper's VIF1 and VU1 state; its GIF packets go to submitGif on the helper's thread
        std::function<void(int slot)> load; // (the helper's thread) that snapshot becomes this helper's state
    };
    // Once, before the game runs. `snapshot` is called on the worker.
    void setPassHelpers(std::function<void(int slot)> snapshot, std::vector<PassHelperSetup> helpers);
    int passHelpers(); // how many were set up

    // STAR 2026-11-30: a frame's passes on their own ("detached"). The frame doubler, while it plans a job (the
    // worker's thread), after it has filled the plan's passes: these passes are not the worker's business any more.
    //
    // As it was, the worker ran a job's own run and then saw its passes through, so every pass had to be done before
    // the game's next job came, and a frame's first picture had to be the own run's (there was no time for a run
    // nobody sees). Those two kinds of pictures could not choose when they are drawn, and with the mouse turning the
    // view (FramePlan::beforePass) the wait from a run's start to its picture's turn is delay: all pictures share
    // the longest wait of any (frame_double.cpp, lateCamera's lead).
    //
    // Detached: the worker takes the snapshot BEFORE the job's own run (what the own run itself starts from), hands
    // the passes with a copy of the job's items to a clock thread, and is free for the next job when the own run is
    // done. The clock starts each pass at its time on a helper (`startNs`, steady clock; FramePlan::beforePass is
    // called on the clock's thread right before, in the passes' order across frames), and each helper hands its
    // pass's GIF packets on itself, as one piece, in the order the passes were started. A frame's last passes so
    // run while the next job's own run does. A pass that could not be ready for its picture's turn any more
    // (`turnNs` less `leastNeedNs`) is left out, as is every pass not started yet when the game needs the worker at
    // rest (ps2_async_vif.h, sync).
    // The own run of a job is then gathered and handed on as one piece too (the pieces must not mix), and
    // the renderer is told with markers of its own (kinds 7 to 10; ps2_async_vif.h has 1 to 6): 7 a detached pass
    // begins, 8 it is over (the frame buffer it drew into gets the game's own picture back, if one is remembered),
    // 9 the own run of a job with detached passes is over (its picture is remembered for that), and 10 in place of
    // 5 where such an own run begins that is no picture itself: the renderer leaves its draws out (nobody sees
    // them; its texture uploads and register writes are done as ever) and remembers nothing at 9.
    // PS2X_PASS_OWN_DRAWN=1 (a test): 5 as ever, the own run drawn and remembered.
    // The own run should not be one of the frame's pictures here (FramePlan::shown empty, FramePlan::own without
    // patches); where it is (a frame in which nothing moved, a camera cut), the worker holds its own run's piece
    // back until the passes still out from earlier frames are handed on, and the job's own passes start after
    // that (the pictures must reach the renderer in the order of their turns).
    // For the game's waits (ps2_async_vif.h: sync, pipelineBusy) the worker is at rest once the own run is handed
    // on; of the GIF stage's work only an own run's piece counts as the game's while passes are out.
    // passesDetachable: false, and nothing is detached, without helpers or with PS2X_PASS_DETACH=0.
    // PS2X_PASS_LEFT_LOG=1 (a diagnostic): a line for every pass left out.
    // `restNs`: what a picture needs beyond its pass's own time on the helper, with the room it is to have (the
    // hand-over, the renderer's thread, a cushion). The clock knows what the last passes took (their upper edge, up
    // quickly and down slowly) sooner than the planner does, and starts a pass that long and `restNs` before its
    // turn when that is earlier than its `startNs`: where the view turns towards more of the scene, the passes
    // take longer from one to the next.
    bool passesDetachable();
    void setPassesDetached(const long long *startNs, const long long *turnNs, size_t count, long long leastNeedNs, long long restNs);
    // How many of the detached passes planned so far were run and how many left out (running counts), and a line
    // about the passes of jobs done since the last call (for a flight recorder; the worker's thread).
    void detachedPassCounts(uint64_t &run, uint64_t &left);
    std::string takeDetachedInfo();

    // The frame doubler, while it plans a job (the worker's thread): this job's passes on the helpers or one after
    // the other on the worker. On the helpers the first starts when the game's own run is done and each next one
    // `spacingMs` after the one before it (as many at a time as that makes): with a pass's own time as the spacing
    // they follow each other as they do on the worker; with less they overlap, and a frame's passes are done sooner
    // than one thread could do them. A pass that waits for its start is also a pass that takes the mouse later
    // (FramePlan::beforePass is called when it starts), so the spacing should be no shorter than it has to be.
    void setPassesSideBySide(bool on, double spacingMs);

    // And, after that (the same thread, the same job): when each of the job's passes is to start, in the plan's
    // order (steady clock, nanoseconds; 0 or none: a spacing after the one before, as above). A pass whose camera is
    // set at the last moment (FramePlan::beforePass: the mouse) should start as late as still leaves it done for its
    // picture's turn: every millisecond it waits after its start is a millisecond of delay on the mouse. No pass
    // starts before the game's own run is done, whatever its time says.
    void setPassStarts(const long long *startNs, size_t count);

    // The frame doubler, while it plans a job: when the game's thread handed the job over (steady clock, nanoseconds).
    // Earlier than "now" when the worker was still at the frame before; the next job comes a frame's time after
    // this, not after the moment the worker got to it.
    long long currentJobQueuedNs();

    // A number that changes whenever a new run over a frame's stream begins on the calling thread while helpers are
    // set up (0 for ever without them). For what a game layer remembers about "what the GS was told last" along a
    // stream (star/shadow_volumes.cpp): with helpers each run's packets must stand on their own, because the run
    // before it in the GIF's order was made on another thread.
    uint64_t passRunSerial();

    // How long one pass takes on its thread (the running average frameDoubleTimes gives as passMs), and how long a
    // frame's passes took together from the first one's start to the last one's end when they ran side by side (0
    // until measured).
    void passBatchTime(double &batchMs);

    // What a picture of a helper pass took, from the pass's start on its helper to the picture being ready in the
    // renderer (its marker gone through the renderer's thread: the pass itself, the hand-overs, the renderer's work
    // on its packets, which in a wide view is more than the pass). The worker notes the start, the renderer's thread
    // the end; the frame doubler asks a frame or two later and times the next passes by it. false: not known (yet).
    void notePictureStart(uint32_t id, long long startNs);
    void notePictureReady(uint32_t id, long long readyNs);
    bool pictureTimes(uint32_t id, long long &startNs, long long &readyNs);
    // (and, for a detached pass's picture: when the pass was done and its packets handed to the GIF stage; 0: not known)
    long long pictureHandedNs(uint32_t id);
}

// A PS2Memory that holds only a VIF1's and a VU1's state (ps2_memory.cpp). Never deleted.
PS2Memory *ps2xNewVif1State();

namespace ps2x::vifmark
{
    // The owner labels' state of the calling thread (ps2_vif1_interpreter.cpp), to hand it on to a thread that goes
    // on from where this one stands.
    void ownerState(uint32_t &pending, uint32_t &current);
    void setOwnerState(uint32_t pending, uint32_t current);
}
