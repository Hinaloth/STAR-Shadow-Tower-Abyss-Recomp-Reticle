#pragma once

#include <cstdint>
#include <functional>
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

    struct PassHelperSetup
    {
        PS2Memory *memory = nullptr; // the helper's VIF1 and VU1 state; its GIF packets go to submitGif on the helper's thread
        std::function<void()> load;  // (the helper's thread) the snapshot becomes this helper's state
    };
    // Once, before the game runs. `snapshot` is called on the worker.
    void setPassHelpers(std::function<void()> snapshot, std::vector<PassHelperSetup> helpers);
    int passHelpers(); // how many were set up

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
