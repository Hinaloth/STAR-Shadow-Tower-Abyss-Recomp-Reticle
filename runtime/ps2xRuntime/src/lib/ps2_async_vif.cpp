#include "runtime/ps2_async_vif.h"
#include "runtime/ps2_pass_helpers.h"
#include "runtime/ps2_memory.h"
#include "runtime/ee_scheduler.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "ThreadPriority.h"
#include "ThreadNaming.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <algorithm>
#include <xmmintrin.h>

void ps2xGsReleaseStall();
bool ps2xGsStallNeedsRelease();
extern thread_local int g_gsTracePath; // gs_frontend.cpp

namespace ps2x::asyncvif
{
    namespace
    {
        constexpr size_t kMaxQueuedJobs = 64u;
        constexpr size_t kMaxQueuedGifBytes = 8u * 1024u * 1024u;

        struct Job
        {
            std::vector<Item> items;
            uint32_t mxcsr = 0u;
            uint32_t fbrst = 0u;
            uint64_t tag = 0u; // STAR: setJobTag
            long long queuedNs = 0; // STAR: currentJobQueuedNs
            std::vector<uint8_t> note; // STAR: setJobNoteProvider
        };
        std::atomic<uint64_t> s_jobTag{0u};
        uint64_t s_currentJobTag = 0u; // the worker's
        long long s_currentJobQueuedNs = 0; // the worker's
        JobNoteProvider s_jobNoteProvider;       // set once, before the game runs
        std::vector<uint8_t> s_currentJobNote;   // the worker's

        struct GifPacketRef
        {
            uint32_t offset = 0u;
            uint32_t size = 0u;
            uint32_t mxcsr = 0u;
            int path = -1; // GIF path that produced it (g_gsTracePath), for PS2X_GS_TRACE and PS2X_MTVU_TRACE
        };

        struct GifChunk
        {
            std::vector<uint8_t> data;
            std::vector<GifPacketRef> packets;
            bool own = false; // STAR: a job's own run handed on as one piece (appendChunk): the game's work, see GifStage::ownQueued
        };

        struct GifStage
        {
            std::mutex mutex;
            std::condition_variable workCv;
            std::condition_variable idleCv;
            std::deque<GifChunk> chunks;
            std::vector<GifChunk> spare;
            size_t queuedBytes = 0u;
            size_t ownQueued = 0u; // STAR: chunks marked `own` that wait or are being processed
            bool busy = false;
            bool stop = false;
            GifChunk current;
            std::thread thread;
        };

        constexpr size_t kGifChunkBytes = 256u * 1024u;

        void publishGif(GifStage &stage)
        {
            if (stage.current.packets.empty())
                return;
            GifChunk next;
            {
                std::unique_lock<std::mutex> lock(stage.mutex);
                stage.idleCv.wait(lock, [&]
                                  { return stage.queuedBytes < kMaxQueuedGifBytes; });
                stage.queuedBytes += stage.current.data.size();
                stage.chunks.push_back(std::move(stage.current));
                if (!stage.spare.empty())
                {
                    next = std::move(stage.spare.back());
                    stage.spare.pop_back();
                }
            }
            stage.workCv.notify_one();
            stage.current = std::move(next);
            stage.current.data.clear();
            stage.current.packets.clear();
        }

        struct Worker
        {
            PS2Memory *memory = nullptr;
            std::mutex mutex;
            std::condition_variable workCv;
            std::condition_variable idleCv;
            std::deque<Job> jobs;
            std::vector<ps2x::ByteBuffer> spare;
            bool busy = false;
            bool background = false; // busy with extra passes (setFrameDoubler): not the game's work
            bool stop = false;
            std::thread thread;
            GifStage gif;
        };

        std::function<void(const uint8_t *, uint32_t)> s_gifProcessor;
        thread_local bool t_onGifStage = false;
        std::atomic<bool> s_stallReleaseRequested{false}; // postGifStallRelease -> runGif

        std::atomic<bool> s_defaultEnabled{false};
        std::atomic<bool> s_hostPacingDefault{false};
        std::mutex s_bindMutex;
        std::atomic<Worker *> s_worker{nullptr};
        std::function<uint32_t()> s_fbrstProvider;
        thread_local bool t_onWorker = false;
        std::function<uint64_t()> s_vu1CycleReader;
        std::atomic<bool> s_vu1ReaderReady{false};
        std::atomic<uint64_t> s_vu1Completed{0u};
        thread_local uint32_t t_fbrst = 0u;
        FrameDoublePrepare s_frameDouble; // set before the game starts (setFrameDoubler), read by the worker
        std::atomic<uint64_t> s_extraVuCycles{0u};  // VU1 cycles of the extra passes: not charged to the game (vu1Busy)
        std::atomic<double> s_ownMs{0.0}, s_passMs{0.0}; // frameDoubleTimes
        std::atomic<uint64_t> s_passFrames{0}, s_passFramesCut{0}; // frameDoubleLoss
        std::atomic<bool> s_cancelPasses{false};          // the game waits for the worker (sync): no more extra passes
        std::atomic<long long> s_jobStartNs{0};           // when the worker took the job it is at (a diagnostic's)

        // ---- STAR 2026-11-29: a frame's passes side by side (runtime/ps2_pass_helpers.h) ----
        struct PassBatch;
        struct PassHelperThread
        {
            PassHelperSetup setup;
            std::thread thread;
            std::mutex mutex;
            std::condition_variable cv;
            bool task = false, done = true, stop = false; // (under the mutex)
            // The task: the frame's items (the texture uploads blanked) and the passes; this helper runs the one at
            // passIndex, with the patches of the passes before it under its own, as they are when the passes run
            // one after the other on one copy of the items.
            const std::vector<Item> *base = nullptr;
            const std::vector<FramePass> *passes = nullptr;
            size_t passIndex = 0;
            bool plain = false;
            uint32_t mxcsr = 0u, fbrst = 0u;
            int slot = 0;                // the snapshot it starts from
            // (a detached pass: the helper hands its packets on itself, when its number comes up)
            PassBatch *batch = nullptr;
            uint64_t seq = 0u;
            long long startedNs = 0, dueNs = 0;
            int number = 0;
            // the helper's own
            std::vector<Item> work;
            GifChunk out;
            double ms = 0.0;
        };

        // ---- STAR 2026-11-30: detached passes (runtime/ps2_pass_helpers.h, setPassesDetached) ----
        // One job's passes, handed to the clock thread with all they need.
        struct PassBatch
        {
            std::vector<Item> work;           // the job's items, the plan's blanks zeroed
            std::vector<FramePass> passes;
            std::function<void(size_t, FramePass &)> beforePass;
            std::vector<long long> starts, turns;
            long long needNs = 0, restNs = 0, pushedNs = 0;
            int slot = 0;
            uint32_t mxcsr = 0u, fbrst = 0u;
            bool plain = false;
            uint64_t serial = 0u;
            // (under Detached::mutex)
            size_t next = 0;                  // the next pass to start
            int out = 0;                      // passes started and not handed on yet (their helpers read this batch)
            size_t run = 0, left = 0;
            std::string info;
        };
        struct Detached
        {
            std::mutex mutex;
            std::condition_variable cv;       // the clock's: a batch came, a helper is free again, cancel, stop
            std::condition_variable handCv;   // helpers waiting for their number; the worker waiting for none to be out
            std::deque<std::unique_ptr<PassBatch>> batches; // in the jobs' order
            std::vector<std::unique_ptr<PassBatch>> spare;
            std::vector<uint8_t> helperBusy;
            bool slotBusy[kPassSnapshots] = {};
            uint64_t nextSeq = 0u, handSeq = 0u; // started passes are numbered, and handed on in that order
            uint64_t serial = 0u;
            bool cancel = false, stop = false;
            const char *cancelWhy = "";
            std::string info;                 // lines of the batches done (takeDetachedInfo)
            std::thread thread;
        };
        Detached s_detached;
        std::atomic<int> s_detachedPending{0};            // passes handed to the clock and neither handed on nor left out
        std::atomic<uint64_t> s_detachedRun{0u}, s_detachedLeft{0u};
        // the worker's, for the job it plans (setPassesDetached)
        bool s_detachWanted = false;
        std::vector<long long> s_detachStarts, s_detachTurns;
        long long s_detachNeedNs = 0, s_detachRestNs = 0;
        std::atomic<double> s_livePassMs{0.0};            // the upper edge of what the last detached passes took on their helpers

        long long steadyNs()
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
        void handOnDetached(PassHelperThread &helper);

        // A marker (ps2_async_vif.h, kFrameDoubleMagic) written straight into a chunk that is being gathered.
        void sinkMarker(GifChunk &chunk, uint32_t kind, uint32_t id)
        {
            alignas(16) const uint64_t packet[4] = {0x1000000000008001ull, 0xEull, // one A+D register, EOP
                                                    (static_cast<uint64_t>(kFrameDoubleMagic) << 32) | kind | (static_cast<uint64_t>(id & 0xFFFFFFu) << 8),
                                                    0x0Full};
            GifPacketRef ref;
            ref.offset = static_cast<uint32_t>(chunk.data.size());
            ref.size = static_cast<uint32_t>(sizeof(packet));
            ref.mxcsr = _mm_getcsr();
            ref.path = static_cast<int>(GifPathId::Path3); // (as the worker's own markers go)
            const uint8_t *bytes = reinterpret_cast<const uint8_t *>(packet);
            chunk.data.insert(chunk.data.end(), bytes, bytes + sizeof(packet));
            chunk.packets.push_back(ref);
        }

        // A whole chunk gathered on any thread goes to the GIF stage as one piece. It does not touch the stage's open
        // chunk (the worker's own: publishGif), so the worker must have nothing open there while others hand on.
        void appendChunk(GifStage &stage, GifChunk &chunk, bool own)
        {
            if (chunk.packets.empty())
                return;
            GifChunk next;
            {
                std::unique_lock<std::mutex> lock(stage.mutex);
                stage.idleCv.wait(lock, [&]
                                  { return stage.queuedBytes < kMaxQueuedGifBytes; });
                stage.queuedBytes += chunk.data.size();
                chunk.own = own;
                if (own)
                    ++stage.ownQueued;
                stage.chunks.push_back(std::move(chunk));
                if (!stage.spare.empty())
                {
                    next = std::move(stage.spare.back());
                    stage.spare.pop_back();
                }
            }
            stage.workCv.notify_one();
            chunk = std::move(next);
            chunk.data.clear();
            chunk.packets.clear();
            chunk.own = false;
        }
        std::vector<std::unique_ptr<PassHelperThread>> s_helpers; // filled once (setPassHelpers), read after s_helperCount says so
        std::atomic<int> s_helperCount{0};
        std::function<void(int)> s_passSnapshot;
        thread_local GifChunk *t_passSink = nullptr; // where this thread's GIF packets are gathered instead of going to the GIF stage
        std::atomic<uint64_t> s_runSerial{0u};
        thread_local uint64_t t_runSerial = 0u;       // passRunSerial
        bool s_sideBySide = false;                    // the worker's (setPassesSideBySide)
        double s_sideSpacingMs = 0.0;
        std::vector<long long> s_passStarts;          // the worker's (setPassStarts)
        std::atomic<double> s_batchMs{0.0};
        // notePictureStart / notePictureReady / pictureTimes: the last pictures of helper passes, by id
        struct PictureTime
        {
            uint32_t id = 0;
            long long start = 0, ready = 0, handed = 0;
        };
        std::mutex s_pictureTimeMutex;
        PictureTime s_pictureTimes[128];

        // A chunk made on another thread goes to the GIF stage after everything the worker has handed over so far.
        void appendGif(GifStage &stage, GifChunk &chunk)
        {
            publishGif(stage);
            if (chunk.packets.empty())
                return;
            GifChunk next;
            {
                std::unique_lock<std::mutex> lock(stage.mutex);
                stage.idleCv.wait(lock, [&]
                                  { return stage.queuedBytes < kMaxQueuedGifBytes; });
                stage.queuedBytes += chunk.data.size();
                stage.chunks.push_back(std::move(chunk));
                if (!stage.spare.empty())
                {
                    next = std::move(stage.spare.back());
                    stage.spare.pop_back();
                }
            }
            stage.workCv.notify_one();
            chunk = std::move(next);
            chunk.data.clear();
            chunk.packets.clear();
        }

        void writePatches(std::vector<Item> &items, const FramePass &pass)
        {
            for (const FramePatch &patch : pass.patches)
                if (patch.item < items.size() && static_cast<size_t>(patch.offset) + sizeof(patch.bytes) <= items[patch.item].data.size())
                    std::memcpy(items[patch.item].data.data() + patch.offset, patch.bytes, sizeof(patch.bytes));
        }

        void copyItems(std::vector<Item> &to, const std::vector<Item> &from)
        {
            to.resize(from.size());
            for (size_t i = 0; i < from.size(); ++i)
            {
                to[i].kind = from[i].kind;
                to[i].data.assign(from[i].data.begin(), from[i].data.end());
            }
        }

        void runPassHelper(PassHelperThread &helper, int number)
        {
            ThreadNaming::SetCurrentThreadName(("VUPass" + std::to_string(number)).c_str());
            ThreadPriority::RaiseCurrentThread(ThreadPriority::Level::AboveNormal);
            t_onWorker = true; // (everything that asks: this thread executes VIF1 data in place, as the worker does)
            for (;;)
            {
                {
                    std::unique_lock<std::mutex> lock(helper.mutex);
                    helper.cv.wait(lock, [&]
                                   { return helper.stop || helper.task; });
                    if (helper.stop)
                        return;
                    helper.task = false;
                }
                const auto t0 = std::chrono::steady_clock::now();
                _mm_setcsr(helper.mxcsr);
                t_fbrst = helper.fbrst;
                t_runSerial = s_runSerial.fetch_add(1u, std::memory_order_relaxed) + 1u;
                helper.setup.load(helper.slot);
                copyItems(helper.work, *helper.base);
                if (!helper.plain)
                    for (size_t index = 0; index <= helper.passIndex && index < helper.passes->size(); ++index)
                        writePatches(helper.work, (*helper.passes)[index]);
                helper.out.data.clear();
                helper.out.packets.clear();
                if (helper.batch)
                    sinkMarker(helper.out, 7u, 0u); // a detached pass begins
                t_passSink = &helper.out;
                PS2Memory &memory = *helper.setup.memory;
                for (Item &item : helper.work)
                {
                    if (item.data.empty())
                        continue;
                    if (item.kind == ItemKind::GifPath3)
                        memory.submitGifPacket(GifPathId::Path3, item.data.data(), static_cast<uint32_t>(item.data.size()), false);
                    else
                        memory.processVIF1Data(item.data.data(), static_cast<uint32_t>(item.data.size()));
                }
                if (memory.m_gifArbiter)
                    memory.m_gifArbiter->drain();
                t_passSink = nullptr;
                helper.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (helper.batch)
                    handOnDetached(helper);
                {
                    std::lock_guard<std::mutex> lock(helper.mutex);
                    helper.done = true;
                }
                helper.cv.notify_all();
            }
        }

        // A batch whose passes are all started or left out and handed on: its line is kept, its snapshot is free
        // again, and it goes back to the spares. (Detached::mutex held.)
        void retireDetached(Detached &d)
        {
            while (!d.batches.empty())
            {
                PassBatch &batch = *d.batches.front();
                if (batch.next < batch.passes.size() || batch.out != 0)
                    break;
                if (d.info.size() < 6000u)
                {
                    char text[96];
                    std::snprintf(text, sizeof(text), "job %llu, pictures from %u: %zu passes planned", static_cast<unsigned long long>(batch.serial),
                                  batch.passes.empty() || batch.passes[0].ids.empty() ? 0u : batch.passes[0].ids[0], batch.passes.size());
                    d.info += text;
                    d.info += batch.info;
                    std::snprintf(text, sizeof(text), "; %zu run, %zu left out%c", batch.run, batch.left, 10);
                    d.info += text;
                }
                s_passFrames.fetch_add(1u, std::memory_order_relaxed);
                if (batch.left != 0u)
                    s_passFramesCut.fetch_add(1u, std::memory_order_relaxed);
                d.slotBusy[batch.slot] = false;
                std::unique_ptr<PassBatch> done = std::move(d.batches.front());
                d.batches.pop_front();
                done->passes.clear();
                done->beforePass = nullptr;
                done->info.clear();
                if (d.spare.size() < 4u)
                    d.spare.push_back(std::move(done));
            }
        }

        // The passes not started yet are left out. (Detached::mutex held.)
        void leaveOutDetached(Detached &d, const char *why)
        {
            for (std::unique_ptr<PassBatch> &batch : d.batches)
            {
                const size_t rest = batch->passes.size() - batch->next;
                if (rest == 0u)
                    continue;
                batch->next = batch->passes.size();
                batch->left += rest;
                batch->info += why;
                s_detachedLeft.fetch_add(rest, std::memory_order_relaxed);
                s_detachedPending.fetch_sub(static_cast<int>(rest), std::memory_order_acq_rel);
            }
            retireDetached(d);
        }

        // Whoever waits for the worker (sync, the vblank) looks again.
        void wakeWorkerWaiters()
        {
            if (Worker *worker = s_worker.load())
            {
                {
                    std::lock_guard<std::mutex> lock(worker->mutex);
                }
                worker->idleCv.notify_all();
            }
        }

        // A helper, its detached pass run: the pictures' markers after the pass's packets, then the whole piece to
        // the GIF stage when every pass started before this one has been handed on.
        void handOnDetached(PassHelperThread &helper)
        {
            Detached &d = s_detached;
            PassBatch &batch = *helper.batch;
            const FramePass &pass = batch.passes[helper.passIndex];
            for (size_t i = 0; i < pass.ids.size(); ++i)
                sinkMarker(helper.out, i == 0 ? 1u : 2u, pass.ids[i]);
            sinkMarker(helper.out, 8u, 0u); // the pass is over
            Worker *worker = s_worker.load();
            {
                std::unique_lock<std::mutex> lock(d.mutex);
                d.handCv.wait(lock, [&]
                              { return d.handSeq == helper.seq; });
            }
            if (worker)
                appendChunk(worker->gif, helper.out, false);
            const long long now = steadyNs();
            {
                std::lock_guard<std::mutex> lock(s_pictureTimeMutex);
                for (const uint32_t id : pass.ids)
                    if (PictureTime &entry = s_pictureTimes[id & 127u]; entry.id == id && entry.start != 0)
                        entry.handed = now;
            }
            {
                std::lock_guard<std::mutex> lock(d.mutex);
                ++d.handSeq;
                --batch.out;
                ++batch.run;
                char text[112];
                std::snprintf(text, sizeof(text), "; pass %zu at +%.1f (%.1f late) took %.1f, on at +%.1f", helper.passIndex,
                              static_cast<double>(helper.startedNs - batch.pushedNs) / 1e6, static_cast<double>(helper.startedNs - helper.dueNs) / 1e6,
                              helper.ms, static_cast<double>(now - batch.pushedNs) / 1e6);
                batch.info += text;
                if (helper.ms < 50.0)
                {
                    const double before = s_passMs.load(std::memory_order_relaxed);
                    s_passMs.store(before == 0.0 ? helper.ms : before + 0.1 * (helper.ms - before), std::memory_order_relaxed);
                    const double edge = s_livePassMs.load(std::memory_order_relaxed);
                    s_livePassMs.store(edge <= 0.0 ? helper.ms : edge + (helper.ms > edge ? 0.6 : 0.02) * (helper.ms - edge), std::memory_order_relaxed);
                }
                d.helperBusy[static_cast<size_t>(helper.number)] = 0u;
                s_detachedRun.fetch_add(1u, std::memory_order_relaxed);
                s_detachedPending.fetch_sub(1, std::memory_order_acq_rel);
                retireDetached(d);
            }
            helper.batch = nullptr;
            d.handCv.notify_all();
            d.cv.notify_all();
            wakeWorkerWaiters();
        }

        // The clock: starts each detached pass at its time on a free helper, in the passes' order.
        void runPassClock()
        {
            ThreadNaming::SetCurrentThreadName("VUPassClock");
            ThreadPriority::RaiseCurrentThread(ThreadPriority::Level::Highest);
            Detached &d = s_detached;
            std::unique_lock<std::mutex> lock(d.mutex);
            for (;;)
            {
                if (d.stop)
                    return;
                if (d.cancel)
                {
                    leaveOutDetached(d, d.cancelWhy);
                    d.cancel = false;
                    lock.unlock();
                    d.handCv.notify_all();
                    wakeWorkerWaiters();
                    lock.lock();
                    continue;
                }
                PassBatch *batch = nullptr;
                for (std::unique_ptr<PassBatch> &one : d.batches)
                    if (one->next < one->passes.size())
                    {
                        batch = one.get();
                        break;
                    }
                if (!batch)
                {
                    d.cv.wait(lock);
                    continue;
                }
                const size_t index = batch->next;
                // (its planned start, or earlier by what the last passes took: see setPassesDetached)
                const long long due = std::min(batch->starts[index], batch->restNs > 0 ? batch->turns[index] - batch->restNs -
                                                                                              static_cast<long long>(s_livePassMs.load(std::memory_order_relaxed) * 1e6)
                                                                                        : batch->starts[index]);
                long long now = steadyNs();
                if (now < due)
                {
                    // To within half a millisecond asleep (a new batch, a cancel or a stop wakes it), the rest awake:
                    // a pass that starts late has that much less time to be ready for its picture's turn.
                    if (due - now > 600000ll)
                    {
                        d.cv.wait_for(lock, std::chrono::nanoseconds(due - now - 500000ll));
                        continue;
                    }
                    lock.unlock();
                    while (steadyNs() < due)
                        std::this_thread::yield();
                    lock.lock();
                    if (d.stop || d.cancel)
                        continue; // (only this thread moves `next` on: the batch is still there)
                    now = steadyNs();
                }
                if (now + batch->needNs > batch->turns[index])
                {
                    // it could not be ready for its picture's turn any more
                    ++batch->next;
                    ++batch->left;
                    char text[64];
                    std::snprintf(text, sizeof(text), "; pass %zu left out (%.1f ms late)", index, static_cast<double>(now - due) / 1e6);
                    batch->info += text;
                    // PS2X_PASS_LEFT_LOG=1 (a diagnostic): each one, with what made it late
                    static const bool leftLog = [] { const char *v = std::getenv("PS2X_PASS_LEFT_LOG"); return v && *v == '1'; }();
                    if (leftLog)
                    {
                        size_t busy = 0;
                        for (const uint8_t one : d.helperBusy)
                            busy += one;
                        std::fprintf(stderr, "[pass] job %llu pass %zu left out: %.1f ms after its start time, %.1f ms before its turn, %.1f ms after the job came; %zu of %zu helpers at work%c",
                                     static_cast<unsigned long long>(batch->serial), index, static_cast<double>(now - due) / 1e6,
                                     static_cast<double>(batch->turns[index] - now) / 1e6, static_cast<double>(now - batch->pushedNs) / 1e6, busy, d.helperBusy.size(), 10);
                    }
                    s_detachedLeft.fetch_add(1u, std::memory_order_relaxed);
                    s_detachedPending.fetch_sub(1, std::memory_order_acq_rel);
                    retireDetached(d);
                    lock.unlock();
                    d.handCv.notify_all();
                    wakeWorkerWaiters();
                    lock.lock();
                    continue;
                }
                int free = -1;
                for (size_t h = 0; h < d.helperBusy.size(); ++h)
                    if (!d.helperBusy[h])
                    {
                        free = static_cast<int>(h);
                        break;
                    }
                if (free < 0)
                {
                    d.cv.wait_for(lock, std::chrono::microseconds(300)); // (a helper says so when it is done)
                    continue;
                }
                ++batch->next;
                ++batch->out;
                const uint64_t seq = d.nextSeq++;
                d.helperBusy[static_cast<size_t>(free)] = 1u;
                lock.unlock();
                FramePass &pass = batch->passes[index];
                if (batch->beforePass)
                    batch->beforePass(index, pass); // the last-moment patches (the mouse)
                const long long started = steadyNs();
                for (const uint32_t id : pass.ids)
                    notePictureStart(id, started);
                PassHelperThread &helper = *s_helpers[static_cast<size_t>(free)];
                {
                    std::lock_guard<std::mutex> helperLock(helper.mutex);
                    helper.base = &batch->work;
                    helper.passes = &batch->passes;
                    helper.passIndex = index;
                    helper.plain = batch->plain;
                    helper.mxcsr = batch->mxcsr;
                    helper.fbrst = batch->fbrst;
                    helper.slot = batch->slot;
                    helper.batch = batch;
                    helper.seq = seq;
                    helper.startedNs = started;
                    helper.dueNs = due;
                    helper.done = false;
                    helper.task = true;
                }
                helper.cv.notify_all();
                lock.lock();
            }
        }

        bool enabled()
        {
            static const int fromEnvironment = []
            {
                const char *value = std::getenv("PS2X_MTVU");
                if (!value || !*value)
                    return -1;
                return *value != '0' ? 1 : 0;
            }();
            return fromEnvironment >= 0 ? fromEnvironment != 0 : s_defaultEnabled.load(std::memory_order_relaxed);
        }

        void runGif(GifStage &stage)
        {
            ThreadNaming::SetCurrentThreadName("GIFThread");
            ThreadPriority::RaiseCurrentThread(ThreadPriority::Level::AboveNormal);
            t_onGifStage = true;
            for (;;)
            {
                GifChunk chunk;
                {
                    std::unique_lock<std::mutex> lock(stage.mutex);
                    // Wake every 2 ms even without work: a SIGNAL stall whose release got lost between threads (the EE
                    // cleared CSR.SIGNAL while this thread was deferring the data) is replayed by the safety net below.
                    const bool woke = stage.workCv.wait_for(lock, std::chrono::milliseconds(2), [&]
                                                            { return stage.stop || !stage.chunks.empty() || s_stallReleaseRequested.load(std::memory_order_acquire); });
                    if (!woke)
                    {
                        lock.unlock();
                        const bool lost = ps2xGsStallNeedsRelease();
                        lock.lock();
                        if (lost)
                        {
                            static std::atomic<uint32_t> s_lostReleases{0u};
                            if (s_lostReleases.fetch_add(1u) < 20u)
                                std::fprintf(stderr, "[mtvu] lost SIGNAL stall release recovered\n");
                            stage.busy = true;
                            lock.unlock();
                            ps2xGsReleaseStall();
                            lock.lock();
                            stage.busy = false;
                            stage.idleCv.notify_all();
                        }
                        continue;
                    }
                    if (s_stallReleaseRequested.exchange(false, std::memory_order_acq_rel))
                    {
                        // Replay outside the lock, on this thread, before any chunk queued after the clear.
                        stage.busy = true;
                        lock.unlock();
                        ps2xGsReleaseStall();
                        lock.lock();
                        stage.busy = false;
                        stage.idleCv.notify_all();
                        continue;
                    }
                    if (stage.stop && stage.chunks.empty())
                        return;
                    chunk = std::move(stage.chunks.front());
                    stage.chunks.pop_front();
                    stage.queuedBytes -= chunk.data.size();
                    stage.busy = true;
                }
                stage.idleCv.notify_all();
                traceEvent('g', static_cast<uint32_t>(chunk.packets.size()));
                // PS2X_GIF_CHUNK_LOG=<ms> (a diagnostic): the chunks this thread took longer over than that.
                static const double chunkLog = [] { const char *v = std::getenv("PS2X_GIF_CHUNK_LOG"); return v && *v ? std::atof(v) : 0.0; }();
                const long long chunkStart = chunkLog > 0.0 ? steadyNs() : 0;
                for (const GifPacketRef &packet : chunk.packets)
                {
                    _mm_setcsr(packet.mxcsr);
                    g_gsTracePath = packet.path;
                    if (s_gifProcessor)
                        s_gifProcessor(chunk.data.data() + packet.offset, packet.size);
                }
                if (chunkLog > 0.0)
                {
                    const long long chunkEnd = steadyNs();
                    static double sum = 0.0, most = 0.0;
                    static uint64_t count = 0;
                    const double ms = static_cast<double>(chunkEnd - chunkStart) / 1e6;
                    if (chunk.data.size() > 100000u)
                    {
                        sum += ms;
                        most = std::max(most, ms);
                        if (++count % 2000u == 0u)
                        {
                            std::fprintf(stderr, "[gif] a large chunk takes %.2f ms on average, %.2f at most (of 2000)%c", sum / 2000.0, most, 10);
                            sum = most = 0.0;
                        }
                    }
                    if (ms > chunkLog)
                        std::fprintf(stderr, "[gif] a chunk of %zu bytes (%zu packets%s) took %.2f ms, done at %.1f ms of the clock%c", chunk.data.size(),
                                     chunk.packets.size(), chunk.own ? ", an own run" : "", ms, static_cast<double>(chunkEnd % 100000000000ll) / 1e6, 10);
                }
                g_gsTracePath = -1;
                traceEvent('G');
                {
                    std::lock_guard<std::mutex> lock(stage.mutex);
                    if (chunk.own && stage.ownQueued != 0u)
                        --stage.ownQueued;
                    chunk.own = false;
                    if (stage.spare.size() < 8u)
                        stage.spare.push_back(std::move(chunk));
                    stage.busy = false;
                }
                stage.idleCv.notify_all();
            }
        }

    namespace
    {
        std::string s_passInfo; // the worker thread only
        uint32_t vifDigest(const VIFRegisters &r)
        {
            uint32_t h = 2166136261u;
            const uint8_t *p = reinterpret_cast<const uint8_t *>(&r);
            for (size_t i = 0; i < sizeof(r); ++i)
                h = (h ^ p[i]) * 16777619u;
            return h;
        }
    }

        void run(Worker &worker)
        {
            ThreadNaming::SetCurrentThreadName("VUThread");
            ThreadPriority::RaiseCurrentThread(ThreadPriority::Level::Highest);
            t_onWorker = true;
            const char *statsValue = std::getenv("PS2X_MTVU_STATS");
            const bool stats = statsValue && *statsValue && *statsValue != '0';
            using Clock = std::chrono::steady_clock;
            Clock::duration busyTime{};
            Clock::time_point windowStart = Clock::now();
            uint64_t windowField = worker.memory->gs().vsyncTick.load();
            uint64_t windowCycles = 0u;
            for (;;)
            {
                Job job;
                {
                    std::unique_lock<std::mutex> lock(worker.mutex);
                    worker.workCv.wait(lock, [&]
                                       { return worker.stop || !worker.jobs.empty(); });
                    if (worker.stop && worker.jobs.empty())
                        return;
                    job = std::move(worker.jobs.front());
                    worker.jobs.pop_front();
                    worker.busy = true;
                }
                worker.idleCv.notify_all();
                const Clock::time_point jobStart = Clock::now();
                s_jobStartNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(jobStart.time_since_epoch()).count(), std::memory_order_relaxed);
                traceEvent('S');
                _mm_setcsr(job.mxcsr);
                t_fbrst = job.fbrst;
                PS2Memory &memory = *worker.memory;
                // STAR 2026-11-23: PS2X_VIF_DUMP=<tick>:<file> writes the items of that vsync tick as they are
                // executed (per item: kind u32, size u32, bytes), for studying a frame's VIF1 / GIF stream.
                static const struct VifDump
                {
                    uint64_t tick = ~0ull;
                    std::FILE *file = nullptr;
                    VifDump()
                    {
                        const char *v = std::getenv("PS2X_VIF_DUMP");
                        const char *colon = v ? std::strchr(v, ':') : nullptr;
                        if (colon)
                        {
                            tick = std::strtoull(v, nullptr, 10);
                            file = std::fopen(colon + 1, "wb");
                        }
                    }
                } vifDump;
                if (vifDump.file && memory.gs().vsyncTick.load() == vifDump.tick)
                {
                    for (Item &item : job.items)
                    {
                        const uint32_t header[2] = {static_cast<uint32_t>(item.kind), static_cast<uint32_t>(item.data.size())};
                        std::fwrite(header, sizeof(header), 1, vifDump.file);
                        std::fwrite(item.data.data(), 1, item.data.size(), vifDump.file);
                    }
                    std::fflush(vifDump.file);
                }
                const auto execute = [&memory](std::vector<Item> &items)
                {
                    for (Item &item : items)
                    {
                        if (item.data.empty())
                            continue;
                        if (item.kind == ItemKind::GifPath3)
                            memory.submitGifPacket(GifPathId::Path3, item.data.data(), static_cast<uint32_t>(item.data.size()), false);
                        else
                            memory.processVIF1Data(item.data.data(), static_cast<uint32_t>(item.data.size()));
                    }
                };
                // STAR 2026-11-23: extra passes over the frame (ps2_async_vif.h, setFrameDoubler).
                const auto marker = [&memory](uint32_t kind, uint32_t id)
                {
                    alignas(16) const uint64_t packet[4] = {0x1000000000008001ull, 0xEull, // one A+D register, EOP
                                                            (static_cast<uint64_t>(kFrameDoubleMagic) << 32) | kind | (static_cast<uint64_t>(id & 0xFFFFFFu) << 8),
                                                            0x0Full};
                    memory.submitGifPacket(GifPathId::Path3, reinterpret_cast<const uint8_t *>(packet), sizeof(packet), false);
                    if (memory.m_gifArbiter)
                        memory.m_gifArbiter->drain();
                };
                // PS2X_FRAME_JOB_LOG=<n>: the first n jobs after two seconds of 3D frames: when each came and what it holds.
                {
                    static int left = []
                    { const char *v = std::getenv("PS2X_FRAME_JOB_LOG"); return v ? std::atoi(v) : 0; }();
                    static uint64_t seen = 0;
                    static auto last = Clock::now();
                    if (left > 0 && ++seen > 600u)
                    {
                        --left;
                        const auto now = Clock::now();
                        std::string text;
                        for (const Item &item : job.items)
                            text += (item.kind == ItemKind::GifPath3 ? " gif:" : " vif:") + std::to_string(item.data.size());
                        std::fprintf(stderr, "[job] +%.2f ms, tick %llu:%s%c", std::chrono::duration<double, std::milli>(now - last).count(),
                                     static_cast<unsigned long long>(memory.gs().vsyncTick.load()), text.c_str(), 10);
                        std::fflush(stderr);
                        last = now;
                    }
                    else if (left > 0)
                        last = Clock::now();
                }
                static FramePlan plan;
                plan.shown.clear();
                plan.passes.clear();
                plan.blanks.clear();
                plan.beforePass = nullptr;
                plan.own.ids.clear();
                plan.own.patches.clear();
                plan.beforeOwn = nullptr;
                s_currentJobTag = job.tag;
                s_currentJobQueuedNs = job.queuedNs;
                s_currentJobNote = std::move(job.note);
                s_sideBySide = false;
                s_passStarts.clear();
                s_detachWanted = false;
                const bool haveHelpers = s_helperCount.load(std::memory_order_acquire) > 0;
                if (haveHelpers)
                    t_runSerial = s_runSerial.fetch_add(1u, std::memory_order_relaxed) + 1u; // (passRunSerial: the run before this one in the GIF's order may have been a helper's)
                if (s_frameDouble)
                {
                    const auto f0 = Clock::now();
                    s_frameDouble(job.items, plan);
                    static const bool prepareLog = std::getenv("PS2X_FRAME_DOUBLE_LOG") != nullptr;
                    if (prepareLog && !plan.passes.empty())
                    {
                        static double ms = 0.0;
                        static uint64_t n = 0;
                        ms += std::chrono::duration<double, std::milli>(Clock::now() - f0).count();
                        if (++n % 100u == 0u)
                        {
                            std::fprintf(stderr, "[fd] worker: planning a frame's passes takes %.2f ms%c", ms / 100.0, 10);
                            std::fflush(stderr);
                            ms = 0.0;
                        }
                    }
                }
                // PS2X_FRAME_DOUBLE_LOG: how long the game's own run of a job and each extra pass take on this thread.
                static const bool passLog = std::getenv("PS2X_FRAME_DOUBLE_LOG") != nullptr;
                static double ownMs = 0.0, passMs = 0.0, prepareMs = 0.0;
                static uint64_t ownCount = 0, passCount = 0;
                // STAR 2026-11-24: the renderer is told where a run over a frame begins and ends (markers 5 and 6, with 3
                // and 4 of the passes): a vsync that comes meanwhile waits for the end (pcsx2gs Bridge.cpp, Gif).
                const bool framed = !plan.shown.empty() || !plan.passes.empty();
                const bool hadPasses = !plan.passes.empty();
                // STAR 2026-11-30: detached passes (runtime/ps2_pass_helpers.h, setPassesDetached).
                Detached &detached = s_detached;
                const bool detach = haveHelpers && s_detachWanted && hadPasses && s_detachStarts.size() == plan.passes.size();
                const bool ownShown = !plan.shown.empty() || !plan.own.patches.empty();
                bool passesOut = s_detachedPending.load(std::memory_order_acquire) > 0;
                const auto waitNoneOut = [&](const char *leaveOutWhy)
                {
                    // The passes of earlier jobs are handed on first. With a reason: those not started are left out;
                    // without: they run at their times (the last of them is due before this job's first picture).
                    std::unique_lock<std::mutex> lock(detached.mutex);
                    if (leaveOutWhy)
                    {
                        detached.cancel = true;
                        detached.cancelWhy = leaveOutWhy;
                        detached.cv.notify_all();
                    }
                    detached.handCv.wait(lock, [&]
                                         { return s_detachedPending.load(std::memory_order_acquire) == 0 && !detached.cancel; });
                };
                if (passesOut && (hadPasses && !detach))
                {
                    waitNoneOut(" (passes of the worker's own followed)"); // (the two ways do not go together)
                    passesOut = false;
                }
                std::unique_ptr<PassBatch> batch;
                if (detach)
                {
                    int slot = -1;
                    {
                        std::lock_guard<std::mutex> lock(detached.mutex);
                        for (int i = 0; i < kPassSnapshots; ++i)
                            if (!detached.slotBusy[i])
                            {
                                slot = i;
                                break;
                            }
                        if (slot >= 0)
                        {
                            detached.slotBusy[slot] = true;
                            if (!detached.spare.empty())
                            {
                                batch = std::move(detached.spare.back());
                                detached.spare.pop_back();
                            }
                        }
                    }
                    if (slot < 0)
                    {
                        // every snapshot is in use (the passes are far behind): the oldest go, and theirs with them
                        waitNoneOut(" (no snapshot left)");
                        passesOut = false;
                        std::lock_guard<std::mutex> lock(detached.mutex);
                        slot = 0;
                        detached.slotBusy[0] = true;
                    }
                    if (!batch)
                        batch = std::make_unique<PassBatch>();
                    static const bool plain = std::getenv("PS2X_FRAME_DOUBLE_PLAIN") != nullptr;
                    batch->slot = slot;
                    batch->plain = plain;
                    batch->mxcsr = job.mxcsr;
                    batch->fbrst = job.fbrst;
                    batch->next = 0;
                    batch->out = 0;
                    batch->run = batch->left = 0;
                    batch->info.clear();
                    s_passSnapshot(slot); // what this job's own run starts from
                    copyItems(batch->work, job.items);
                    for (const FrameBlank &blank : plan.blanks)
                        if (blank.item < batch->work.size() && static_cast<size_t>(blank.offset) + blank.size <= batch->work[blank.item].data.size())
                            std::memset(batch->work[blank.item].data.data() + blank.offset, 0, blank.size);
                    batch->passes = std::move(plan.passes);
                    plan.passes.clear();
                    batch->beforePass = plan.beforePass;
                    batch->starts = s_detachStarts;
                    batch->turns = s_detachTurns;
                    batch->needNs = s_detachNeedNs;
                    batch->restNs = s_detachRestNs;
                }
                const auto pushBatch = [&]
                {
                    const int count = static_cast<int>(batch->passes.size());
                    {
                        std::lock_guard<std::mutex> lock(detached.mutex);
                        batch->serial = ++detached.serial;
                        batch->pushedNs = steadyNs();
                        s_detachedPending.fetch_add(count, std::memory_order_acq_rel);
                        detached.batches.push_back(std::move(batch));
                    }
                    detached.cv.notify_all();
                };
                // With passes out or coming, this job's own run is gathered and handed on as one piece: a pass's
                // packets may reach the GIF stage at any moment, and must not land in the middle of it.
                const bool sinkOwn = detach || passesOut;
                static GifChunk ownChunk;
                if (sinkOwn)
                {
                    publishGif(worker.gif); // (nothing of the worker's is left open there)
                    ownChunk.data.clear();
                    ownChunk.packets.clear();
                }
                if (detach && !ownShown)
                    pushBatch(); // its first passes may start while the own run is at work
                const auto t0 = Clock::now();
                const uint32_t vifAtOwnStart = vifDigest(memory.vif1_regs);
                if (sinkOwn)
                    t_passSink = &ownChunk;
                // (10: an own run that is no picture, its frame's pictures being all detached passes': the renderer
                // leaves its draws out. PS2X_PASS_OWN_DRAWN=1, a test: drawn, and remembered at marker 9.)
                static const bool ownDrawn = [] { const char *v = std::getenv("PS2X_PASS_OWN_DRAWN"); return v && *v == '1'; }();
                if (framed)
                    marker(detach && !ownShown && !ownDrawn ? 10u : 5u, 0u);
                if (!plan.own.patches.empty())
                {
                    // STAR: the own run with the frame doubler's patches (FramePlan::own)
                    if (plan.beforeOwn)
                        plan.beforeOwn(plan.own);
                    for (const FramePatch &patch : plan.own.patches)
                        if (patch.item < job.items.size() && static_cast<size_t>(patch.offset) + sizeof(patch.bytes) <= job.items[patch.item].data.size())
                            std::memcpy(job.items[patch.item].data.data() + patch.offset, patch.bytes, sizeof(patch.bytes));
                }
                execute(job.items);
                if (memory.m_gifArbiter)
                    memory.m_gifArbiter->drain();
                // STAR 2026-11-24: also when the own run is the frame's only picture (FramePlan::own and no pass: every
                // sixth refresh or fewer). Then no pass is run, and without this both times stood still at whatever
                // had sent the rate down: after an F1 catch (the GS busy for a second and more) the user's rate
                // "was reduced and did not seem to return". An own run with patches costs what a pass costs, so it
                // stands in for one. And a run of over 50 ms is a stall of the renderer, not the work's time.
                if (hadPasses || !plan.own.patches.empty())
                {
                    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                    if (ms < 50.0)
                    {
                        const double before = s_ownMs.load(std::memory_order_relaxed);
                        s_ownMs.store(before == 0.0 ? ms : before + 0.1 * (ms - before), std::memory_order_relaxed);
                        if (!hadPasses)
                        {
                            const double pass = s_passMs.load(std::memory_order_relaxed);
                            s_passMs.store(pass == 0.0 ? ms : pass + 0.1 * (ms - pass), std::memory_order_relaxed);
                        }
                    }
                }
                if (passLog && !plan.passes.empty())
                {
                    static double movingMs = 0.0;
                    static uint64_t movingCount = 0;
                    movingMs += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                    if (++movingCount % 100u == 0u)
                    {
                        std::fprintf(stderr, "[fd] worker: the game's own run of a frame that gets passes: %.2f ms%c", movingMs / 100.0, 10);
                        std::fflush(stderr);
                        movingMs = 0.0;
                    }
                }
                if (passLog && !plan.shown.empty() + !plan.passes.empty() != 0)
                {
                    ownMs += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                    if (++ownCount % 300u == 0u)
                    {
                        std::fprintf(stderr, "[fd] worker: the game's own run %.2f ms, an extra pass %.2f ms (%llu passes over %llu frames)\n",
                                     ownMs / 300.0, passCount ? passMs / static_cast<double>(passCount) : 0.0,
                                     static_cast<unsigned long long>(passCount), 300ull);
                        std::fflush(stderr);
                        ownMs = passMs = 0.0;
                        passCount = 0;
                    }
                }
                if (s_vu1ReaderReady.load(std::memory_order_acquire))
                    s_vu1Completed.store(s_vu1CycleReader() - s_extraVuCycles.load(std::memory_order_relaxed), std::memory_order_release);
                if (sinkOwn && ownShown && s_detachedPending.load(std::memory_order_acquire) > 0)
                    waitNoneOut(nullptr); // (this run is a picture: the pictures reach the renderer in their turns' order)
                for (size_t i = 0; i < plan.shown.size(); ++i)
                    marker(i == 0 ? 1u : 2u, plan.shown[i]);
                if (detach)
                    marker(9u, 0u); // the own run of a job with detached passes is over: its picture is remembered
                else if (framed && plan.passes.empty())
                    marker(6u, 0u);
                if (sinkOwn)
                {
                    if (memory.m_gifArbiter)
                        memory.m_gifArbiter->drain();
                    t_passSink = nullptr;
                    appendChunk(worker.gif, ownChunk, true);
                }
                if (detach && ownShown)
                    pushBatch();
                if (!plan.passes.empty())
                {
                    publishGif(worker.gif); // the game's own frame is on its way before the passes start
                    static const bool foreground = std::getenv("PS2X_FRAME_DOUBLE_FOREGROUND") != nullptr; // experiment
                    if (!foreground)
                    {
                        std::lock_guard<std::mutex> lock(worker.mutex);
                        worker.background = true;
                    }
                    worker.idleCv.notify_all();
                    const VIFRegisters vifBefore = memory.vif1_regs;
                    static std::vector<uint8_t> vuDataBefore;
                    if (memory.m_vu1Data)
                        vuDataBefore.assign(memory.m_vu1Data, memory.m_vu1Data + 0x4000u);
                    static std::vector<Item> work;
                    work.resize(job.items.size());
                    for (size_t i = 0; i < job.items.size(); ++i)
                    {
                        work[i].kind = job.items[i].kind;
                        work[i].data.assign(job.items[i].data.begin(), job.items[i].data.end());
                    }
                    for (const FrameBlank &blank : plan.blanks)
                        if (blank.item < work.size() && static_cast<size_t>(blank.offset) + blank.size <= work[blank.item].data.size())
                            std::memset(work[blank.item].data.data() + blank.offset, 0, blank.size);
                    marker(3u, 0u);
                    char info[128];
                    std::snprintf(info, sizeof(info), "vif at own start %08x, after it %08x; %zu passes planned", vifAtOwnStart,
                                  vifDigest(memory.vif1_regs), plan.passes.size());
                    s_passInfo = info;
                    size_t passesRun = 0;
                    const char *gaveUp = "";
                    // STAR 2026-11-29: the passes side by side on the helpers (runtime/ps2_pass_helpers.h) when the frame
                    // doubler asked for it. PS2X_PASS_SIDE=1 / 0 (tests): always / never. PS2X_PASS_VERIFY=1 (a test):
                    // each pass is run on this thread as well, one after the other as before, and the GIF packets of
                    // the two are compared.
                    static const int sideForced = []
                    { const char *v = std::getenv("PS2X_PASS_SIDE"); return v && *v ? (*v != '0' ? 1 : 0) : -1; }();
                    static const bool sideVerify = []
                    { const char *v = std::getenv("PS2X_PASS_VERIFY"); return v && *v == '1'; }();
                    size_t firstInTurn = 0; // the passes from here on run one after the other on this thread
                    if (haveHelpers && (sideForced >= 0 ? sideForced == 1 : s_sideBySide && plan.passes.size() >= 2u))
                    {
                        {
                            static const bool plain = std::getenv("PS2X_FRAME_DOUBLE_PLAIN") != nullptr;
                            const auto b0 = Clock::now();
                            bool snapshotTaken = false;
                            const auto verify = [&](size_t index, const GifChunk &theirs)
                            {
                                static std::vector<Item> again;
                                static GifChunk mine;
                                static uint64_t compared = 0, differ = 0;
                                copyItems(again, work);
                                if (!plain)
                                    for (size_t before = 0; before <= index; ++before)
                                        writePatches(again, plan.passes[before]);
                                mine.data.clear();
                                mine.packets.clear();
                                const uint64_t cyclesBefore = s_vu1ReaderReady.load(std::memory_order_acquire) ? s_vu1CycleReader() : 0u;
                                t_runSerial = s_runSerial.fetch_add(1u, std::memory_order_relaxed) + 1u;
                                t_passSink = &mine;
                                execute(again);
                                if (memory.m_gifArbiter)
                                    memory.m_gifArbiter->drain();
                                t_passSink = nullptr;
                                if (s_vu1ReaderReady.load(std::memory_order_acquire))
                                    s_extraVuCycles.fetch_add(s_vu1CycleReader() - cyclesBefore, std::memory_order_relaxed);
                                ++compared;
                                size_t k = 0;
                                uint32_t byte = 0;
                                for (; k < mine.packets.size() && k < theirs.packets.size(); ++k)
                                {
                                    const GifPacketRef &a = mine.packets[k], &b = theirs.packets[k];
                                    if (a.size != b.size || a.path != b.path)
                                        break;
                                    if (std::memcmp(mine.data.data() + a.offset, theirs.data.data() + b.offset, a.size) != 0)
                                    {
                                        while (byte < a.size && mine.data[a.offset + byte] == theirs.data[b.offset + byte])
                                            ++byte;
                                        break;
                                    }
                                }
                                if (k != mine.packets.size() || k != theirs.packets.size())
                                {
                                    if (++differ <= 30u)
                                    {
                                        const GifPacketRef none{};
                                        const GifPacketRef &a = k < mine.packets.size() ? mine.packets[k] : none, &b = k < theirs.packets.size() ? theirs.packets[k] : none;
                                        std::fprintf(stderr, "[pass-verify] pass %zu of %zu: %zu packets on the worker, %zu on the helper; number %zu differs (worker: path %d, %u bytes; helper: path %d, %u bytes; first different byte %u)%c",
                                                     index, plan.passes.size(), mine.packets.size(), theirs.packets.size(), k, a.path, a.size, b.path, b.size, byte, 10);
                                    }
                                }
                                if (compared % 500u == 0u)
                                {
                                    std::fprintf(stderr, "[pass-verify] %llu passes compared, %llu differ%c", static_cast<unsigned long long>(compared),
                                                 static_cast<unsigned long long>(differ), 10);
                                    std::fflush(stderr);
                                }
                            };
                            // Pass j goes to helper j (modulo their number: then when that helper's pass before is
                            // handed on), at the time the frame doubler gave it (setPassStarts), else no earlier than
                            // j spacings after the first. Each pass's packets are handed on when it is done and
                            // every pass before it has been, then its pictures' markers.
                            const auto spacing = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(std::clamp(s_sideSpacingMs, 0.0, 40.0)));
                            const auto dueOf = [&](size_t index) -> Clock::time_point
                            {
                                if (index < s_passStarts.size() && s_passStarts[index] != 0)
                                    return std::max(b0, Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(s_passStarts[index]))));
                                return b0 + spacing * static_cast<int>(index);
                            };
                            size_t wanted = plan.passes.size(), started = 0, handed = 0;
                            while (handed < wanted)
                            {
                                const auto now = Clock::now();
                                const auto due = dueOf(started);
                                if (started < wanted && now >= due && started - handed < s_helpers.size())
                                {
                                    bool next;
                                    {
                                        std::lock_guard<std::mutex> lock(worker.mutex);
                                        next = !worker.jobs.empty() || worker.stop;
                                    }
                                    if (next || s_cancelPasses.load(std::memory_order_acquire))
                                    {
                                        gaveUp = next ? " (the next job came)" : " (the game waited for the worker)";
                                        wanted = started; // the rest is given up; what runs is finished and handed on
                                        continue;
                                    }
                                    if (!snapshotTaken)
                                    {
                                        s_passSnapshot(0);
                                        snapshotTaken = true;
                                        s_passInfo += ", on the helpers";
                                    }
                                    if (plan.beforePass)
                                        plan.beforePass(started, plan.passes[started]); // STAR: last-moment patches
                                    PassHelperThread &helper = *s_helpers[started % s_helpers.size()];
                                    {
                                        std::lock_guard<std::mutex> lock(helper.mutex);
                                        helper.base = &work;
                                        helper.passes = &plan.passes;
                                        helper.passIndex = started;
                                        helper.plain = plain;
                                        helper.mxcsr = job.mxcsr;
                                        helper.fbrst = job.fbrst;
                                        helper.slot = 0;
                                        helper.batch = nullptr;
                                        helper.done = false;
                                        helper.task = true;
                                    }
                                    helper.cv.notify_all();
                                    for (const uint32_t id : plan.passes[started].ids)
                                        notePictureStart(id, std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());
                                    std::snprintf(info, sizeof(info), "; pass %zu at +%.1f (%.1f late)", started,
                                                  std::chrono::duration<double, std::milli>(now - b0).count(),
                                                  std::chrono::duration<double, std::milli>(now - due).count());
                                    s_passInfo += info;
                                    ++started;
                                    continue;
                                }
                                if (handed < started)
                                {
                                    // the oldest pass still out: until it is done, or until the next one is due
                                    PassHelperThread &helper = *s_helpers[handed % s_helpers.size()];
                                    bool done;
                                    {
                                        std::unique_lock<std::mutex> lock(helper.mutex);
                                        if (started < wanted && started - handed < s_helpers.size())
                                            done = helper.cv.wait_until(lock, due, [&]
                                                                        { return helper.done; });
                                        else
                                        {
                                            helper.cv.wait(lock, [&]
                                                           { return helper.done; });
                                            done = true;
                                        }
                                    }
                                    if (!done)
                                        continue;
                                    const FramePass &pass = plan.passes[handed];
                                    if (sideVerify)
                                        verify(handed, helper.out);
                                    appendGif(worker.gif, helper.out);
                                    for (size_t i = 0; i < pass.ids.size(); ++i)
                                        marker(i == 0 ? 1u : 2u, pass.ids[i]);
                                    publishGif(worker.gif);
                                    std::snprintf(info, sizeof(info), "; %zu took %.1f, on at +%.1f", handed, helper.ms,
                                                  std::chrono::duration<double, std::milli>(Clock::now() - b0).count());
                                    s_passInfo += info;
                                    ++handed;
                                    ++passesRun;
                                    passMs += helper.ms;
                                    ++passCount;
                                    const double before = s_passMs.load(std::memory_order_relaxed);
                                    if (helper.ms < 50.0)
                                        s_passMs.store(before == 0.0 ? helper.ms : before + 0.1 * (helper.ms - before), std::memory_order_relaxed);
                                    continue;
                                }
                                std::this_thread::sleep_until(due); // nothing out: the next one's start
                            }
                            const double batch = std::chrono::duration<double, std::milli>(Clock::now() - b0).count();
                            const double before = s_batchMs.load(std::memory_order_relaxed);
                            if (batch < 100.0)
                                s_batchMs.store(before == 0.0 ? batch : before + 0.1 * (batch - before), std::memory_order_relaxed);
                        }
                        firstInTurn = plan.passes.size();
                    }
                    for (size_t passIndex = firstInTurn; passIndex < plan.passes.size(); ++passIndex)
                    {
                        FramePass &pass = plan.passes[passIndex];
                        bool next;
                        {
                            std::lock_guard<std::mutex> lock(worker.mutex);
                            next = !worker.jobs.empty() || worker.stop;
                        }
                        if (next || s_cancelPasses.load(std::memory_order_acquire))
                        {
                            gaveUp = next ? " (the next job came)" : " (the game waited for the worker)";
                            break; // the game's next job is here, or the game waits for the worker: the rest is given up
                        }
                        ++passesRun;
                        std::snprintf(info, sizeof(info), ", pass %u at vif %08x", pass.ids.empty() ? 0u : pass.ids[0], vifDigest(memory.vif1_regs));
                        s_passInfo += info;
                        static const bool plainPasses = std::getenv("PS2X_FRAME_DOUBLE_PLAIN") != nullptr; // experiment: no patches
                        if (plan.beforePass)
                            plan.beforePass(passIndex, pass); // STAR: last-moment patches
                        if (!plainPasses)
                        for (const FramePatch &patch : pass.patches)
                            if (patch.item < work.size() && static_cast<size_t>(patch.offset) + sizeof(patch.bytes) <= work[patch.item].data.size())
                                std::memcpy(work[patch.item].data.data() + patch.offset, patch.bytes, sizeof(patch.bytes));
                        const uint64_t cyclesBefore = s_vu1ReaderReady.load(std::memory_order_acquire) ? s_vu1CycleReader() : 0u;
                        const auto p0 = Clock::now();
                        execute(work);
                        const auto p1 = Clock::now();
                        if (memory.m_gifArbiter)
                            memory.m_gifArbiter->drain();
                        passMs += std::chrono::duration<double, std::milli>(Clock::now() - p0).count();
                        ++passCount;
                        {
                            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - p0).count();
                            const double before = s_passMs.load(std::memory_order_relaxed);
                            if (ms < 50.0) // (a stall of the renderer is not the work's time)
                                s_passMs.store(before == 0.0 ? ms : before + 0.1 * (ms - before), std::memory_order_relaxed);
                        }
                        if (passLog)
                        {
                            static double execMs = 0.0, patchMs = 0.0;
                            static uint64_t n = 0;
                            execMs += std::chrono::duration<double, std::milli>(p1 - p0).count();
                            if (++n % 1000u == 0u)
                            {
                                std::fprintf(stderr, "[fd] worker: of an extra pass, executing the items takes %.2f ms%c", execMs / 1000.0, 10);
                                std::fflush(stderr);
                                execMs = 0.0;
                            }
                        }
                        if (s_vu1ReaderReady.load(std::memory_order_acquire))
                            s_extraVuCycles.fetch_add(s_vu1CycleReader() - cyclesBefore, std::memory_order_relaxed);
                        for (size_t i = 0; i < pass.ids.size(); ++i)
                            marker(i == 0 ? 1u : 2u, pass.ids[i]);
                        publishGif(worker.gif);
                    }
                    marker(4u, 0u);
                    s_passFrames.fetch_add(1u, std::memory_order_relaxed);
                    if (passesRun < plan.passes.size())
                        s_passFramesCut.fetch_add(1u, std::memory_order_relaxed);
                    std::snprintf(info, sizeof(info), "; %zu run%s", passesRun, gaveUp);
                    s_passInfo += info;
                    if (passLog)
                    {
                        static double ms = 0.0;
                        static uint64_t n = 0;
                        ms += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                        if (++n % 100u == 0u)
                        {
                            std::fprintf(stderr, "[fd] worker: a frame with passes, from the start of its own run to the end of the last pass: %.2f ms%c", ms / 100.0, 10);
                            std::fflush(stderr);
                            ms = 0.0;
                        }
                    }
                    memory.vif1_regs = vifBefore;
                    if (memory.m_vu1Data && vuDataBefore.size() == 0x4000u)
                        std::memcpy(memory.m_vu1Data, vuDataBefore.data(), 0x4000u);
                }
                publishGif(worker.gif);
                traceEvent('E');
                if (stats)
                {
                    const Clock::time_point now = Clock::now();
                    busyTime += now - jobStart;
                    if (now - windowStart >= std::chrono::seconds(2))
                    {
                        const uint64_t field = worker.memory->gs().vsyncTick.load();
                        const double window = std::chrono::duration<double>(now - windowStart).count();
                        const double busy = std::chrono::duration<double>(busyTime).count();
                        const uint64_t fields = field > windowField ? field - windowField : 1u;
                        const uint64_t cycles = s_vu1Completed.load(std::memory_order_acquire);
                        std::fprintf(stderr, "[mtvu] field %llu: %.1f fields/s, VU busy %.0f%%, %.2f ms VU work per field, %.2f M VU cycles per field\n",
                                     static_cast<unsigned long long>(field), fields / window, 100.0 * busy / window, 1000.0 * busy / fields,
                                     static_cast<double>(cycles >= windowCycles ? cycles - windowCycles : cycles) / fields / 1000000.0);
                        std::fflush(stderr);
                        busyTime = {};
                        windowStart = now;
                        windowField = field;
                        windowCycles = cycles;
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(worker.mutex);
                    for (Item &item : job.items)
                    {
                        if (worker.spare.size() < 32u && item.data.capacity() != 0u)
                        {
                            item.data.clear();
                            worker.spare.push_back(std::move(item.data));
                        }
                    }
                    worker.busy = false;
                    worker.background = false;
                    s_cancelPasses.store(false, std::memory_order_release);
                }
                worker.idleCv.notify_all();
            }
        }
    }

    void setJobTag(uint64_t tag)
    {
        s_jobTag.store(tag, std::memory_order_relaxed);
    }

    uint64_t currentJobTag()
    {
        return s_currentJobTag;
    }

    void setJobNoteProvider(JobNoteProvider provider)
    {
        s_jobNoteProvider = std::move(provider);
    }

    const std::vector<uint8_t> &currentJobNote()
    {
        return s_currentJobNote;
    }

    void setFrameDoubler(FrameDoublePrepare prepare)
    {
        s_frameDouble = std::move(prepare);
    }

    bool onlyExtraPasses(PS2Memory &memory)
    {
        Worker *worker = s_worker;
        if (!worker || worker->memory != &memory || t_onWorker)
            return false;
        std::lock_guard<std::mutex> lock(worker->mutex);
        if (!worker->busy && worker->jobs.empty() && s_detachedPending.load(std::memory_order_acquire) > 0)
            return true; // (detached passes: the worker itself is at rest)
        return worker->busy && worker->background && worker->jobs.empty();
    }

    std::string takePassInfo()
    {
        std::string out;
        out.swap(s_passInfo);
        return out;
    }

    // STAR 2026-11-29: how many frames with extra passes there were and in how many of them passes were given up
    // (the game's next frame came first): the host steps its rate of pictures down by what is really lost.
    void frameDoubleLoss(uint64_t &frames, uint64_t &cut)
    {
        frames = s_passFrames.load(std::memory_order_relaxed);
        cut = s_passFramesCut.load(std::memory_order_relaxed);
    }

    void frameDoubleTimes(double &ownMs, double &passMs)
    {
        ownMs = s_ownMs.load(std::memory_order_relaxed);
        passMs = s_passMs.load(std::memory_order_relaxed);
    }

    int wantedPassHelpers()
    {
        static const int wanted = []
        {
            for (const char *name : {"PS2X_VU1_CAPTURE", "PS2X_VU1_TRACE", "PS2X_VU1_VERIFY", "PS2X_VU1_FRAMESTATS"})
                if (const char *v = std::getenv(name); v && *v && std::strcmp(v, "0") != 0)
                    return 0;
            if (const char *v = std::getenv("PS2X_PASS_THREADS"); v && *v)
                return std::clamp(std::atoi(v), 0, 12);
            // The game's thread, the worker, the GIF thread, the renderer and the sound keep cores of their own.
            const unsigned cores = std::thread::hardware_concurrency();
            return cores >= 8u ? static_cast<int>(std::min(8u, cores / 2u - 1u)) : cores >= 6u ? 2 : 0;
        }();
        return wanted;
    }

    void setPassHelpers(std::function<void(int)> snapshot, std::vector<PassHelperSetup> helpers)
    {
        std::lock_guard<std::mutex> lock(s_bindMutex);
        if (!s_helpers.empty() || helpers.empty() || !snapshot)
            return;
        s_passSnapshot = std::move(snapshot);
        int number = 0;
        for (PassHelperSetup &setup : helpers)
        {
            auto helper = std::make_unique<PassHelperThread>();
            helper->setup = std::move(setup);
            helper->number = number;
            PassHelperThread *raw = helper.get();
            const int its = ++number;
            helper->thread = std::thread([raw, its]
                                         { runPassHelper(*raw, its); });
            s_helpers.push_back(std::move(helper));
        }
        {
            std::lock_guard<std::mutex> detachedLock(s_detached.mutex);
            s_detached.helperBusy.assign(s_helpers.size(), 0u);
        }
        s_detached.thread = std::thread([]
                                        { runPassClock(); });
        s_helperCount.store(static_cast<int>(s_helpers.size()), std::memory_order_release);
        std::fprintf(stderr, "[mtvu] %zu helper threads for a frame's extra passes%c", s_helpers.size(), 10);
    }

    bool passesDetachable()
    {
        static const bool on = [] { const char *v = std::getenv("PS2X_PASS_DETACH"); return !(v && *v == '0'); }();
        return on && s_helperCount.load(std::memory_order_acquire) > 0;
    }

    void setPassesDetached(const long long *startNs, const long long *turnNs, size_t count, long long leastNeedNs, long long restNs)
    {
        s_detachWanted = passesDetachable() && count != 0u;
        s_detachStarts.assign(startNs, startNs + count);
        s_detachTurns.assign(turnNs, turnNs + count);
        s_detachNeedNs = leastNeedNs;
        s_detachRestNs = restNs;
    }

    void detachedPassCounts(uint64_t &run, uint64_t &left)
    {
        run = s_detachedRun.load(std::memory_order_relaxed);
        left = s_detachedLeft.load(std::memory_order_relaxed);
    }

    std::string takeDetachedInfo()
    {
        std::string out;
        std::lock_guard<std::mutex> lock(s_detached.mutex);
        out.swap(s_detached.info);
        return out;
    }

    int passHelpers()
    {
        return s_helperCount.load(std::memory_order_acquire);
    }

    void setPassesSideBySide(bool on, double spacingMs)
    {
        s_sideBySide = on;
        s_sideSpacingMs = spacingMs;
    }

    long long currentJobQueuedNs()
    {
        return s_currentJobQueuedNs;
    }

    void setPassStarts(const long long *startNs, size_t count)
    {
        s_passStarts.assign(startNs, startNs + count);
    }

    uint64_t passRunSerial()
    {
        return t_runSerial;
    }

    void passBatchTime(double &batchMs)
    {
        batchMs = s_batchMs.load(std::memory_order_relaxed);
    }

    void notePictureStart(uint32_t id, long long startNs)
    {
        std::lock_guard<std::mutex> lock(s_pictureTimeMutex);
        s_pictureTimes[id & 127u] = {id, startNs, 0, 0};
    }

    void notePictureReady(uint32_t id, long long readyNs)
    {
        std::lock_guard<std::mutex> lock(s_pictureTimeMutex);
        PictureTime &entry = s_pictureTimes[id & 127u];
        if (entry.id == id && entry.start != 0 && entry.ready == 0)
            entry.ready = readyNs;
    }

    bool pictureTimes(uint32_t id, long long &startNs, long long &readyNs)
    {
        std::lock_guard<std::mutex> lock(s_pictureTimeMutex);
        const PictureTime &entry = s_pictureTimes[id & 127u];
        if (entry.id != id || entry.start == 0 || entry.ready == 0)
            return false;
        startNs = entry.start;
        readyNs = entry.ready;
        return true;
    }

    long long pictureHandedNs(uint32_t id)
    {
        std::lock_guard<std::mutex> lock(s_pictureTimeMutex);
        const PictureTime &entry = s_pictureTimes[id & 127u];
        return entry.id == id ? entry.handed : 0;
    }

    void setDefaultEnabled(bool value)
    {
        s_defaultEnabled.store(value, std::memory_order_relaxed);
    }

    void setHostPacingDefault(bool value)
    {
        s_hostPacingDefault.store(value, std::memory_order_relaxed);
    }

    void setFbrstProvider(std::function<uint32_t()> provider)
    {
        std::lock_guard<std::mutex> lock(s_bindMutex);
        s_fbrstProvider = std::move(provider);
    }

    bool onWorker()
    {
        return t_onWorker;
    }

    bool onAsyncThread()
    {
        return t_onWorker || t_onGifStage;
    }

    void traceEvent(char code, uint32_t arg) noexcept
    {
        struct Record
        {
            int64_t us;
            uint32_t arg;
            char code;
            char thread;
        };
        constexpr size_t kCapacity = 200000u;
        static const double delay = [] { const char *v = std::getenv("PS2X_MTVU_TRACE"); return v && *v ? std::atof(v) : -1.0; }();
        if (delay < 0.0)
            return;
        static const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        static Record *records = new Record[kCapacity];
        static std::atomic<size_t> next{0u};
        static std::atomic<size_t> written{0u};
        const auto now = std::chrono::steady_clock::now();
        const int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(now - start).count();
        if (us < static_cast<int64_t>(delay * 1e6))
            return;
        const size_t index = next.fetch_add(1u, std::memory_order_relaxed);
        if (index >= kCapacity)
            return;
        // Thread letters: v = VUThread, g = GIFThread, e = any other (in practice the game thread).
        const char thread = t_onWorker ? 'v' : t_onGifStage ? 'g' : 'e';
        records[index] = Record{us, arg, code, thread};
        if (written.fetch_add(1u, std::memory_order_acq_rel) + 1u != kCapacity)
            return;
        if (FILE *out = std::fopen("mtvu_trace.txt", "w"))
        {
            for (size_t i = 0; i < kCapacity; ++i)
                std::fprintf(out, "%lld %c %x %c\n", static_cast<long long>(records[i].us), records[i].code, records[i].arg,
                             records[i].thread);
            std::fclose(out);
            std::fprintf(stderr, "[mtvu] trace written to mtvu_trace.txt\n");
        }
    }

    void setGifProcessor(std::function<void(const uint8_t *, uint32_t)> processor)
    {
        std::lock_guard<std::mutex> lock(s_bindMutex);
        s_gifProcessor = std::move(processor);
    }

    bool postGifStallRelease()
    {
        Worker *worker = s_worker;
        if (!worker)
            return false;
        {
            std::lock_guard<std::mutex> lock(worker->gif.mutex);
            s_stallReleaseRequested.store(true, std::memory_order_release);
        }
        worker->gif.workCv.notify_one();
        return true;
    }

    bool submitGif(const uint8_t *data, uint32_t sizeBytes)
    {
        if (GifChunk *sink = t_passSink)
        {
            // STAR 2026-11-29: a pass on a helper's thread (or the worker's own check of one): gathered, and handed
            // on whole when its turn comes (appendGif)
            GifPacketRef packet;
            packet.offset = static_cast<uint32_t>(sink->data.size());
            packet.size = sizeBytes;
            packet.mxcsr = _mm_getcsr();
            packet.path = g_gsTracePath;
            sink->data.insert(sink->data.end(), data, data + sizeBytes);
            sink->packets.push_back(packet);
            return true;
        }
        if (!t_onWorker)
            return false;
        Worker *worker = s_worker;
        if (!worker)
            return false;
        GifStage &stage = worker->gif;
        GifChunk &chunk = stage.current;
        GifPacketRef packet;
        packet.offset = static_cast<uint32_t>(chunk.data.size());
        packet.size = sizeBytes;
        packet.mxcsr = _mm_getcsr();
        packet.path = g_gsTracePath;
        if (chunk.data.capacity() < kGifChunkBytes)
            chunk.data.reserve(kGifChunkBytes);
        chunk.data.insert(chunk.data.end(), data, data + sizeBytes);
        chunk.packets.push_back(packet);
        // PATH1 (XGKICK) output goes to the GIF thread while the VU1 job still runs, instead of after it: the GS front
        // end overlaps the microprogram. Order is unchanged (chunks are processed in sequence). PS2X_MTVU_STREAM=0 off.
        static const bool stream = [] { const char *v = std::getenv("PS2X_MTVU_STREAM"); return !(v && *v == '0'); }();
        if (chunk.data.size() >= kGifChunkBytes || (stream && packet.path == 1 && chunk.data.size() >= 32u * 1024u))
            publishGif(stage);
        return true;
    }

    uint32_t currentFbrst()
    {
        return t_fbrst;
    }

    bool active(PS2Memory &memory)
    {
        if (t_onWorker)
            return false;
        Worker *worker = s_worker;
        if (worker)
            return worker->memory == &memory;
        if (!enabled())
            return false;
        std::lock_guard<std::mutex> lock(s_bindMutex);
        if (!s_worker)
        {
            auto *created = new Worker();
            created->memory = &memory;
            created->gif.thread = std::thread([created]
                                              { runGif(created->gif); });
            created->thread = std::thread([created]
                                          { run(*created); });
            s_worker.store(created);
        }
        return s_worker.load()->memory == &memory;
    }

    ps2x::ByteBuffer takeBuffer()
    {
        Worker *worker = s_worker;
        if (!worker)
            return {};
        std::lock_guard<std::mutex> lock(worker->mutex);
        if (worker->spare.empty())
            return {};
        ps2x::ByteBuffer buffer = std::move(worker->spare.back());
        worker->spare.pop_back();
        return buffer;
    }

    void enqueue(PS2Memory &memory, std::vector<Item> &&items)
    {
        Worker *worker = s_worker;
        if (!worker || worker->memory != &memory || items.empty())
            return;
        Job job;
        job.items = std::move(items);
        job.mxcsr = _mm_getcsr();
        for (const Item &item : job.items)
            if (item.kind == ItemKind::Vif1 && item.data.size() >= 4096u)
            {
                job.tag = s_jobTag.exchange(0u, std::memory_order_relaxed); // STAR: the game thread's tag for this frame
                if (s_jobNoteProvider)
                    s_jobNoteProvider(job.note);
                if (static const bool when = std::getenv("STAR_VIEW_WHEN") != nullptr; when)
                    std::printf("[when] job sent, tag %llu%c", static_cast<unsigned long long>(job.tag), 10);
                break;
            }
        {
            std::lock_guard<std::mutex> lock(s_bindMutex);
            job.fbrst = s_fbrstProvider ? s_fbrstProvider() : 0u;
        }
        traceEvent('K', static_cast<uint32_t>(job.items.size()));
        const auto handStart = std::chrono::steady_clock::now();
        job.queuedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(handStart.time_since_epoch()).count();
        {
            std::unique_lock<std::mutex> lock(worker->mutex);
            worker->idleCv.wait(lock, [&]
                                { return worker->jobs.size() < kMaxQueuedJobs; });
            worker->jobs.push_back(std::move(job));
        }
        worker->workCv.notify_one();
        diagWaited(3, std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - handStart).count());
    }

    namespace
    {
        struct Vu1Timing
        {
            Vu1TimingHooks hooks;
            bool enabled = false;
            double scale = 1.0;
            bool primed = false;
            uint64_t accounted = 0;
            uint64_t busyUntil = 0;
            bool kickPending = false;
            uint64_t kickCycle = 0;
            bool blocking = false;
            bool hostPacing = false;
            uint64_t hostKickCycle = 0u;
            std::chrono::steady_clock::time_point hostKickTime{};
        };

        Vu1Timing &vu1Timing()
        {
            static Vu1Timing timing;
            return timing;
        }

        void syncVu(PS2Memory &memory)
        {
            if (t_onWorker)
                return;
            Worker *worker = s_worker;
            if (!worker || worker->memory != &memory)
                return;
            std::unique_lock<std::mutex> lock(worker->mutex);
            worker->idleCv.wait(lock, [&]
                                { return worker->jobs.empty() && !worker->busy; });
        }
    }

    std::atomic<double> s_vu1ScaleRequest{-1.0}; // setVu1TimingScale before or after setVu1Timing; < 0 = none

    void setVu1TimingScale(double scale)
    {
        if (std::getenv("PS2X_VU1_TIMING") || !(scale > 0.0))
            return;
        s_vu1ScaleRequest.store(scale, std::memory_order_relaxed);
        Vu1Timing &timing = vu1Timing();
        if (timing.enabled)
            timing.scale = scale;
    }

    void setVu1Timing(Vu1TimingHooks hooks)
    {
        Vu1Timing &timing = vu1Timing();
        timing = Vu1Timing{};
        timing.hooks = std::move(hooks);
        double scale = 1.0;
        if (const double requested = s_vu1ScaleRequest.load(std::memory_order_relaxed); requested > 0.0)
            scale = requested;
        if (const char *value = std::getenv("PS2X_VU1_TIMING"))
            scale = std::atof(value);
        timing.scale = scale;
        timing.enabled = scale > 0.0 && timing.hooks.eeCycle && timing.hooks.vu1Cycles && timing.hooks.consumeEeCycles;
        const char *blocking = std::getenv("PS2X_VU1_TIMING_SYNC");
        timing.blocking = blocking && *blocking && *blocking != '0';
        const char *hostPacing = std::getenv("PS2X_VU1_HOST_PACING");
        timing.hostPacing = hostPacing && *hostPacing ? *hostPacing != '0' : s_hostPacingDefault.load(std::memory_order_relaxed);
        if (timing.enabled && !s_vu1ReaderReady.load(std::memory_order_acquire))
        {
            s_vu1CycleReader = timing.hooks.vu1Cycles;
            s_vu1ReaderReady.store(true, std::memory_order_release);
        }
    }

    void vu1Kick()
    {
        Vu1Timing &timing = vu1Timing();
        if (!timing.enabled || t_onWorker)
            return;
        if (timing.hostPacing)
        {
            timing.hostKickCycle = timing.hooks.eeCycle();
            timing.hostKickTime = std::chrono::steady_clock::now();
        }
        if (timing.kickPending)
            return;
        timing.kickPending = true;
        timing.kickCycle = timing.hooks.eeCycle();
    }

    bool vblankWaitEnabled()
    {
        static const bool enabled = [] { const char *v = std::getenv("PS2X_MTVU_VBLANK_WAIT"); return !(v && *v == '0'); }();
        return enabled;
    }

    namespace
    {
        // Diagnostic: why pipelineBusy last said yes. 1 = the game's own job runs, 2 = it runs and another waits,
        // 3 = a job waits behind an extra pass, 4 = a job waits (worker not started), 5 = the GIF stage.
        std::atomic<int> s_busyReason{0};
    }

    bool pipelineBusy(PS2Memory &memory)
    {
        Worker *worker = s_worker;
        if (!worker || worker->memory != &memory)
            return false;
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            if ((worker->busy && !worker->background) || !worker->jobs.empty())
            {
                s_busyReason.store(worker->busy ? (worker->background ? 3 : (worker->jobs.empty() ? 1 : 2)) : 4, std::memory_order_relaxed);
                return true;
            }
            if (worker->background)
                return false; // only extra passes are in the pipeline
        }
        std::lock_guard<std::mutex> lock(worker->gif.mutex);
        // STAR 2026-11-30: with detached passes out, the GIF stage is the game's business only while it holds a
        // job's own run (handed on as one piece: GifStage::ownQueued); the passes' pieces are not.
        const bool busy = s_detachedPending.load(std::memory_order_acquire) > 0 ? worker->gif.ownQueued != 0u
                                                                                 : worker->gif.busy || !worker->gif.chunks.empty();
        if (busy)
            s_busyReason.store(5, std::memory_order_relaxed);
        return busy;
    }

    int lastBusyReason()
    {
        return s_busyReason.load(std::memory_order_relaxed);
    }

    namespace
    {
        std::atomic<long long> s_diagWaited[6];
    }

    void diagWaited(int slot, long long ns)
    {
        if (slot >= 0 && slot < 6)
            s_diagWaited[slot].fetch_add(ns, std::memory_order_relaxed);
    }

    void diagTake(long long out[6])
    {
        for (int i = 0; i < 6; ++i)
            out[i] = s_diagWaited[i].exchange(0, std::memory_order_relaxed);
    }

    bool waitPipelineIdle(PS2Memory &memory, std::chrono::microseconds timeout)
    {
        Worker *worker = s_worker;
        if (!worker || worker->memory != &memory)
            return false;
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        {
            std::unique_lock<std::mutex> lock(worker->mutex);
            if (!worker->idleCv.wait_until(lock, deadline, [&] { return worker->jobs.empty() && (!worker->busy || worker->background); }))
                return true;
            if (worker->background)
                return false; // only extra passes are in the pipeline
        }
        {
            GifStage &stage = worker->gif;
            std::unique_lock<std::mutex> lock(stage.mutex);
            if (!stage.idleCv.wait_until(lock, deadline, [&]
                                         { return s_detachedPending.load(std::memory_order_acquire) > 0 ? stage.ownQueued == 0u : stage.chunks.empty() && !stage.busy; }))
                return true;
        }
        return pipelineBusy(memory);
    }

    bool vu1Busy(PS2Memory &memory)
    {
        Vu1Timing &timing = vu1Timing();
        if (!timing.enabled || t_onWorker)
            return false;
        Worker *worker = s_worker;
        if (timing.hostPacing && !vblankWaitEnabled() && timing.primed && timing.hostKickTime != std::chrono::steady_clock::time_point{} &&
            worker && worker->memory == &memory)
        {
            bool pending;
            {
                std::lock_guard<std::mutex> lock(worker->mutex);
                pending = worker->busy || !worker->jobs.empty();
            }
            if (pending)
            {
                const auto elapsed = std::chrono::steady_clock::now() - timing.hostKickTime;
                const uint64_t elapsedCycles = static_cast<uint64_t>(std::chrono::duration<double>(elapsed).count() * EeScheduler::kEeClockHz);
                const uint64_t target = timing.hostKickCycle + elapsedCycles;
                const uint64_t now = timing.hooks.eeCycle();
                if (target > now)
                    timing.hooks.consumeEeCycles(std::min<uint64_t>(target - now, 65536u));
                else
                    std::this_thread::yield();
                return true;
            }
        }
        const bool async = !timing.blocking && timing.primed && worker && worker->memory == &memory;
        if (!async)
            syncVu(memory);
        const uint64_t total = async ? std::max(timing.accounted, s_vu1Completed.load(std::memory_order_acquire)) : timing.hooks.vu1Cycles();
        uint64_t now = timing.hooks.eeCycle();
        if (!timing.primed)
        {
            timing.primed = true;
            timing.accounted = total;
            timing.busyUntil = now;
            timing.kickPending = false;
            return false;
        }
        if (total > timing.accounted)
        {
            const uint64_t work = static_cast<uint64_t>(static_cast<double>(total - timing.accounted) * timing.scale);
            const uint64_t start = timing.kickPending ? std::max(timing.busyUntil, timing.kickCycle) : timing.busyUntil;
            timing.busyUntil = start + work;
            timing.accounted = total;
            timing.kickPending = false;
        }
        if (now >= timing.busyUntil)
            return false;
        timing.hooks.consumeEeCycles(timing.busyUntil - now);
        now = timing.hooks.eeCycle();
        return now < timing.busyUntil;
    }

    namespace
    {
        thread_local int t_syncSite = 0;
        thread_local bool t_syncOwnOnly = false;
    }

    void syncAt(PS2Memory &memory, int site, bool ownOnly)
    {
        t_syncSite = site;
        t_syncOwnOnly = ownOnly;
        sync(memory);
        t_syncSite = 0;
        t_syncOwnOnly = false;
    }

    void sync(PS2Memory &memory)
    {
        if (t_onWorker)
            return;
        Worker *worker = s_worker;
        if (!worker || worker->memory != &memory)
            return;
        traceEvent('W', vu1Timing().hooks.eeCycle ? static_cast<uint32_t>(vu1Timing().hooks.eeCycle() >> 10) : 0u); // EE cycle / 1024
        // PS2X_FRAME_DOUBLE_LOG: how often and how long the game's side waits here, every 300 waits over 0.2 ms.
        static const bool syncLog = std::getenv("PS2X_FRAME_DOUBLE_LOG") != nullptr;
        const auto syncStart = syncLog ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const auto diagStart = std::chrono::steady_clock::now();
        bool sawBackground = false;
        bool ownPieceOnly = false;
        {
            std::unique_lock<std::mutex> lock(worker->mutex);
            sawBackground = worker->background;
            if (t_syncOwnOnly)
            {
                // The game's own run of the job is what the caller waits for: the extra passes that follow it (the
                // worker says so before it starts them) go on meanwhile. Waiting for them too held the vblank up
                // 12-15 ms in every frame (STAR 2026-11-23: 58.5 fields a second while a scene was being smoothed).
                worker->idleCv.wait(lock, [&]
                                    { return worker->jobs.empty() && (!worker->busy || worker->background); });
                if (worker->background)
                {
                    diagWaited(2, std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - diagStart).count());
                    traceEvent('w');
                    return;
                }
                // (detached passes out: of the GIF stage's work only the own run's piece is waited for, below)
                ownPieceOnly = s_detachedPending.load(std::memory_order_acquire) > 0;
            }
            else
            {
                // The worker stops after the pass it is in: the caller needs it at rest. Checked again whenever the
                // worker's state changes, so a wait that began during the game's own run cancels the passes after it.
                // Detached passes: those not started are left out, the rest is waited for.
                worker->idleCv.wait(lock, [&]
                                    {
                                        if (worker->background)
                                        {
                                            sawBackground = true;
                                            s_cancelPasses.store(true, std::memory_order_release);
                                        }
                                        if (s_detachedPending.load(std::memory_order_acquire) > 0)
                                        {
                                            sawBackground = true;
                                            // (the worker's mutex, then the clock's: never the other way round)
                                            std::lock_guard<std::mutex> detachedLock(s_detached.mutex);
                                            s_detached.cancel = true;
                                            s_detached.cancelWhy = " (the game waited for the worker)";
                                            s_detached.cv.notify_all();
                                        }
                                        return worker->jobs.empty() && !worker->busy && s_detachedPending.load(std::memory_order_acquire) == 0; });
            }
        }
        {
            GifStage &stage = worker->gif;
            std::unique_lock<std::mutex> lock(stage.mutex);
            stage.idleCv.wait(lock, [&]
                              { return ownPieceOnly ? stage.ownQueued == 0u : stage.chunks.empty() && !stage.busy; });
        }
        diagWaited(2, std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - diagStart).count());
        {
            static const bool siteLog = std::getenv("PS2X_VBLANK_WAIT_LOG") != nullptr;
            static std::atomic<int> siteShown{0};
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - diagStart).count();
            if (siteLog && (ms > 3.0 || sawBackground) && siteShown.fetch_add(1) < 60)
            {
                std::fprintf(stderr, "[fd] sync from ps2_memory.cpp line %d waited %.2f ms (extra passes at its start: %d), begun %.1f ms after the job's start%c", t_syncSite, ms,
                             sawBackground ? 1 : 0,
                             static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(diagStart.time_since_epoch()).count() - s_jobStartNs.load(std::memory_order_relaxed)) / 1e6, 10);
                std::fflush(stderr);
            }
        }
        if (syncLog)
        {
            static std::atomic<uint64_t> waits{0}, longWaits{0}, backgroundWaits{0};
            static std::atomic<int64_t> totalUs{0};
            const int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - syncStart).count();
            waits.fetch_add(1);
            totalUs.fetch_add(us);
            if (sawBackground)
            {
                backgroundWaits.fetch_add(1);
                static std::atomic<int> shown{0};
                if (shown.fetch_add(1) < 12)
                {
                    std::fprintf(stderr, "[fd] sync met extra passes: called from ps2_memory.cpp line %d, waited %.2f ms%c", t_syncSite,
                                 static_cast<double>(us) / 1000.0, 10);
                    std::fflush(stderr);
                }
            }
            if (us > 200 && longWaits.fetch_add(1) % 300 == 299)
            {
                std::fprintf(stderr, "[fd] sync: %llu waits (%llu over 0.2 ms, %llu met extra passes), %.1f ms in all%c",
                             static_cast<unsigned long long>(waits.load()), static_cast<unsigned long long>(longWaits.load()),
                             static_cast<unsigned long long>(backgroundWaits.load()), static_cast<double>(totalUs.load()) / 1000.0, 10);
                std::fflush(stderr);
            }
        }
        traceEvent('w');
    }

    void stop(PS2Memory &memory)
    {
        Worker *worker = nullptr;
        {
            std::lock_guard<std::mutex> lock(s_bindMutex);
            if (!s_worker.load() || s_worker.load()->memory != &memory)
                return;
            worker = s_worker;
            s_worker.store(nullptr);
        }
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            worker->stop = true;
        }
        worker->workCv.notify_all();
        if (worker->thread.joinable())
            worker->thread.join();
        if (s_detached.thread.joinable()) // (the clock of the detached passes: what it has not started is dropped)
        {
            {
                std::lock_guard<std::mutex> lock(s_detached.mutex);
                s_detached.stop = true;
            }
            s_detached.cv.notify_all();
            s_detached.thread.join();
        }
        if (s_helperCount.exchange(0, std::memory_order_acq_rel) > 0)
            for (auto &helper : s_helpers) // (the worker, which gave them their tasks, is gone)
            {
                {
                    std::lock_guard<std::mutex> lock(helper->mutex);
                    helper->stop = true;
                }
                helper->cv.notify_all();
                if (helper->thread.joinable())
                    helper->thread.join();
            }
        {
            std::lock_guard<std::mutex> lock(worker->gif.mutex);
            worker->gif.stop = true;
        }
        worker->gif.workCv.notify_all();
        if (worker->gif.thread.joinable())
            worker->gif.thread.join();
        delete worker;
    }

    void saveTimingState(ps2x::state::Writer &out)
    {
        Vu1Timing &timing = vu1Timing();
        ps2x::state::fields(out, timing.primed, timing.accounted, timing.busyUntil, timing.kickPending, timing.kickCycle);
    }

    void loadTimingState(ps2x::state::Reader &in)
    {
        Vu1Timing &timing = vu1Timing();
        ps2x::state::fields(in, timing.primed, timing.accounted, timing.busyUntil, timing.kickPending, timing.kickCycle);
        timing.hostKickCycle = timing.hooks.eeCycle ? timing.hooks.eeCycle() : 0u;
        timing.hostKickTime = std::chrono::steady_clock::now();
        if (s_vu1ReaderReady.load(std::memory_order_acquire))
        {
            // STAR 2026-11-24. The VU1's cycle counter in the file counts the extra passes (in-between pictures) of the
            // session that saved it; s_extraVuCycles is THIS session's count of them. Their difference was charged to
            // the game as VU1 work still to be done: after F9 sceGsSyncPath saw VU1 busy for as long as the saving
            // session's passes had run (the user: the game froze, then a burst of sounds; a state saved after 7 s of
            // play ran at 15 frames a second for a while). The save waits for the worker, so nothing is pending in the
            // file: the extra count becomes whatever makes the game's completed cycles equal the accounted ones.
            const uint64_t counter = s_vu1CycleReader();
            const uint64_t extra = counter >= timing.accounted ? counter - timing.accounted : 0u;
            s_extraVuCycles.store(extra, std::memory_order_relaxed);
            s_vu1Completed.store(counter - extra, std::memory_order_release);
        }
    }
}
