// ssw_logic.h: what seqSwitch does with a Sequence change, per audio block (no MPC, no threads: testable).
//
// MIT licence, see LICENSE in the repository root.
//
// Rules (user decisions 2026-12-06):
// - A new Sequence value sends a command to every seq: NOW while the MPC is stopped or with Timing AT ONCE; with
//   NEXT BAR an AT command for the next bar line, and the sequence waits (blue) until the song position reaches it.
// - The value of the sequence that plays (no switch waiting): nothing is sent.
// - The playing sequence while another waits: CANCEL (the waiting switch is dropped).
// - Another sequence while one waits: it replaces the waiting one, for the same bar line.
// - The MPC stops while a switch waits: the switch happens at once (the seqs do the same: an AT command while
//   stopped switches at once).
// - Commands of another seqSwitch (read from the bus) are shown, not sent again (the last command wins).
#pragma once

#include "../../common/seq_bus.h"

#include <cmath>

namespace ssw {

enum Timing { kAtOnce = 0, kNextBar = 1 };

struct Logic
{
    int playing = 0;          // 0..31: the sequence the seqs play (as far as seqSwitch knows)
    int target = 0;           // 0..31: the waiting sequence (valid while waiting)
    bool waiting = false;
    double atPpq = 0;         // the bar line of the waiting switch
    int lastValue = 0;        // the Sequence value handled last (0..31)
    uint32_t id = 0;          // this instance (writer id on the bus)
    uint32_t seen = 0;        // serial of the last bus command handled
    bool havePost = false;    // a command that could not be posted yet (the bus was busy)
    seqbus::Cmd post;
    int showValue = -1;       // >= 0: the Sequence parameter must show this value (a command of another seqSwitch)
    int expectValue = -1;     // >= 0: that value is not shown yet
    bool skipOld = true;      // review SW-1: the next bus read only takes the serial (a command from before restore())

    // After a project load or a new instance: the Sequence value is the playing one; no command.
    void restore(int value)
    {
        playing = lastValue = target = value;
        waiting = false;
        havePost = false;
        skipOld = true;   // review SW-1: as the followers' Follow::start(): an older command does not count
    }

    // review SW-4: a command changes what seqSwitch shows only once it is on the bus (no bus, or the lock left odd: the
    // buttons do not show a switch that nobody was told about; the command is posted again on the next block)
    void send(int kind, int seq, double ppq)
    {
        post.kind = kind;
        post.seq = seq;
        post.ppq = ppq;
        post.writer = id;
        havePost = true;
    }
    void apply(const seqbus::Cmd& c)
    {
        if (c.kind == seqbus::kCancel) waiting = false;
        else if (c.kind == seqbus::kNow) { playing = c.seq; waiting = false; }
        else if (c.kind == seqbus::kAt) { target = c.seq; atPpq = c.ppq; waiting = true; }
    }

    // value: the Sequence parameter (0..31); timing: Timing; playingNow: the MPC plays; ppq0: song position of the
    // block start; barQ: quarter notes per bar; frames, qps: block length and quarter notes per sample.
    void block(seqbus::Bus* bus, int value, int timing, bool playingNow, double ppq0, double barQ, int frames, double qps,
               double wrapFrom = NAN)   // review SW-2: seqbus::BeatCounter::wrapFrom
    {
        // a command of another seqSwitch: show it
        if (bus)
        {
            seqbus::Cmd c;
            uint32_t s;
            const bool ok = seqbus::readCmd(bus, c, s);
            const bool old = ok && skipOld;
            if (ok) skipOld = false;
            if (ok && s != seen)
            {
                seen = s;
                if (!old && c.writer != id)
                {
                    if (c.kind == seqbus::kCancel) waiting = false;
                    else if (c.kind == seqbus::kNow && c.seq >= 0 && c.seq < seqbus::kSeqs)
                    {
                        playing = c.seq;
                        waiting = false;
                    }
                    else if (c.kind == seqbus::kAt && c.seq >= 0 && c.seq < seqbus::kSeqs)
                    {
                        target = c.seq;
                        atPpq = c.ppq;
                        waiting = true;
                    }
                    lastValue = waiting ? target : playing;
                    showValue = expectValue = lastValue;
                }
            }
        }
        // until the host shows the value of another seqSwitch's command, the old value is not a change
        if (expectValue >= 0)
        {
            if (value == expectValue) expectValue = -1;
            else value = lastValue;
        }
        // a change of the Sequence parameter (touch, automation)
        if (value != lastValue)
        {
            lastValue = value;
            if (value == playing)
            {
                if (waiting) send(seqbus::kCancel, value, 0);
                else havePost = false;   // back to the playing one before anything was posted: nothing to send
            }
            else if (!playingNow || timing == kAtOnce) send(seqbus::kNow, value, 0);
            else
            {
                // the next bar line after the block start (a waiting switch keeps its bar line)
                const double at = waiting ? atPpq : (std::floor(ppq0 / barQ + 1e-9) + 1) * barQ;
                send(seqbus::kAt, value, at);
            }
        }
        if (havePost && bus && seqbus::post(bus, post, &seen))   // our own command: not shown again
        {
            havePost = false;
            apply(post);   // review SW-4: shown once posted
        }
        // the waiting switch happens at its bar line, or at once when the MPC stops
        if (waiting && (!playingNow || ppq0 + frames * qps > atPpq || (wrapFrom == wrapFrom && atPpq <= wrapFrom + frames * qps)))
        {
            playing = target;
            waiting = false;
        }
    }
};

} // namespace ssw
