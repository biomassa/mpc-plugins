// alsa_in.h - read a MIDI device (e.g. the LinnStrument) straight from the ALSA sequencer, loaded with dlopen.
//
// SPDX-License-Identifier: MIT
//
// Measured on the MPC One G2 (2026-12-05, mpeProbe): while the MPC app runs, a plugin can connect its own sequencer
// port from the LinnStrument's port and gets the same events as its track input, plus the real note-off (release)
// velocity, which the MPC replaces with 64 before a plugin gets it.
//
// The port is made WITHOUT the "subscribable by others" flag: the MPC app connected itself to the probe's subscribable
// input port and treated it as a MIDI output. Our own client connects the port (connectFrom), which ALSA allows for
// the port's owner.
//
// Not part of the official SDK host contract. Call only from a non-realtime thread: these are system calls.

#ifndef BLACKDINGUS_ALSA_IN_H
#define BLACKDINGUS_ALSA_IN_H

#include "alsa_out.h"

#include <chrono>
#include <thread>
#if MPC_HAVE_ALSA
  #include <poll.h>
#endif

namespace alsa {

class Input
{
public:
    ~Input() { close(); }

    // Opens a non-blocking input client with one port. false: no libasound (or the open failed).
    bool open(const char* clientName, const char* portName)
    {
#if MPC_HAVE_ALSA
        if (seq_) return true;
        lib_ = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!lib_) return false;
        open_     = reinterpret_cast<int (*)(void**, const char*, int, int)>(dlsym(lib_, "snd_seq_open"));
        close_    = reinterpret_cast<int (*)(void*)>(dlsym(lib_, "snd_seq_close"));
        setName_  = reinterpret_cast<int (*)(void*, const char*)>(dlsym(lib_, "snd_seq_set_client_name"));
        makePort_ = reinterpret_cast<int (*)(void*, const char*, unsigned, unsigned)>(dlsym(lib_, "snd_seq_create_simple_port"));
        connFrom_ = reinterpret_cast<int (*)(void*, int, int, int)>(dlsym(lib_, "snd_seq_connect_from"));
        discFrom_ = reinterpret_cast<int (*)(void*, int, int, int)>(dlsym(lib_, "snd_seq_disconnect_from"));
        input_    = reinterpret_cast<int (*)(void*, SeqEvent**)>(dlsym(lib_, "snd_seq_event_input"));
        // optional: wait() falls back to a sleep without them
        pollCount_ = reinterpret_cast<int (*)(void*, short)>(dlsym(lib_, "snd_seq_poll_descriptors_count"));
        pollDesc_  = reinterpret_cast<int (*)(void*, pollfd*, unsigned, short)>(dlsym(lib_, "snd_seq_poll_descriptors"));
        if (!open_ || !close_ || !setName_ || !makePort_ || !connFrom_ || !discFrom_ || !input_) { unload(); return false; }
        if (open_(&seq_, "default", kOpenInput, kNonBlock) < 0) { seq_ = nullptr; unload(); return false; }
        setName_(seq_, clientName);
        port_ = makePort_(seq_, portName, kCapWrite, kTypeMidiGeneric | kTypeApplication);
        if (port_ < 0) { close(); return false; }
        return true;
#else
        (void)clientName; (void)portName;
        return false;
#endif
    }

    bool isOpen() const { return seq_ != nullptr; }

    // Connects the device's port (client, port) to ours. Returns the ALSA result (0 = connected).
    int connectFrom(int client, int port)
    {
        if (!seq_ || client < 0) return -1;
        disconnect();
        const int rc = connFrom_(seq_, port_, client, port);
        if (rc >= 0) { srcClient_ = client; srcPort_ = port; }
        return rc;
    }
    void disconnect()
    {
        if (seq_ && srcClient_ >= 0) discFrom_(seq_, port_, srcClient_, srcPort_);
        srcClient_ = -1;
    }
    int connectedClient() const { return srcClient_; }

    // The next channel message as MIDI bytes (status + 2 data bytes; a 2-byte message has m[2] = 0).
    // A note-off carries the device's release velocity. false: nothing waiting.
    bool read(uint8_t m[3])
    {
        if (!seq_) return false;
        for (;;)
        {
            SeqEvent* ev = nullptr;
            if (input_(seq_, &ev) < 0 || !ev) return false;
            const auto& d = ev->data;
            switch (ev->type)
            {
                case kNoteOn:       m[0] = (uint8_t)(0x90 | (d.note.channel & 15)); m[1] = d.note.note & 0x7F; m[2] = d.note.velocity & 0x7F; return true;
                case kNoteOff:      m[0] = (uint8_t)(0x80 | (d.note.channel & 15)); m[1] = d.note.note & 0x7F; m[2] = d.note.velocity & 0x7F; return true;
                case kKeyPressure:  m[0] = (uint8_t)(0xA0 | (d.note.channel & 15)); m[1] = d.note.note & 0x7F; m[2] = d.note.velocity & 0x7F; return true;
                case kController:   m[0] = (uint8_t)(0xB0 | (d.control.channel & 15)); m[1] = (uint8_t)(d.control.param & 0x7F); m[2] = (uint8_t)(d.control.value & 0x7F); return true;
                case kChanPressure: m[0] = (uint8_t)(0xD0 | (d.control.channel & 15)); m[1] = (uint8_t)(d.control.value & 0x7F); m[2] = 0; return true;
                case kPitchBend:
                {
                    int x = d.control.value + 8192;
                    x = x < 0 ? 0 : (x > 16383 ? 16383 : x);
                    m[0] = (uint8_t)(0xE0 | (d.control.channel & 15)); m[1] = (uint8_t)(x & 0x7F); m[2] = (uint8_t)(x >> 7); return true;
                }
                default: break;   // port announcements, clock, sysex ...: skipped
            }
        }
    }

    // Sleeps until an event arrives or ms milliseconds pass (poll() on the sequencer's file descriptors), so an event
    // is read at once instead of at the next poll tick. Call it after read() returned false. Without the poll
    // functions (or without ALSA) it sleeps ms.
    void wait(int ms)
    {
#if MPC_HAVE_ALSA
        if (seq_ && pollCount_ && pollDesc_)
        {
            pollfd fds[4];
            const int want = pollCount_(seq_, POLLIN);
            const int n = want > 0 ? pollDesc_(seq_, fds, (unsigned)(want < 4 ? want : 4), POLLIN) : 0;
            if (n > 0) { ::poll(fds, (nfds_t)n, ms); return; }
        }
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }

    void close()
    {
        disconnect();
        if (seq_ && close_) close_(seq_);
        seq_ = nullptr;
        port_ = -1;
        unload();
    }

private:
    enum : int { kOpenInput = 2 };        // SND_SEQ_OPEN_INPUT
    enum : unsigned { kCapWrite = 1u << 1 };   // SND_SEQ_PORT_CAP_WRITE (no SUBS_WRITE, see above)

    void unload()
    {
#if MPC_HAVE_ALSA
        if (lib_) dlclose(lib_);
#endif
        lib_ = nullptr;
    }

    void* lib_ = nullptr;
    void* seq_ = nullptr;
    int port_ = -1, srcClient_ = -1, srcPort_ = 0;
    [[maybe_unused]] int (*open_)(void**, const char*, int, int) = nullptr;
    int (*close_)(void*) = nullptr;
    [[maybe_unused]] int (*setName_)(void*, const char*) = nullptr;
    [[maybe_unused]] int (*makePort_)(void*, const char*, unsigned, unsigned) = nullptr;
    int (*connFrom_)(void*, int, int, int) = nullptr;
    int (*discFrom_)(void*, int, int, int) = nullptr;
    int (*input_)(void*, SeqEvent**) = nullptr;
#if MPC_HAVE_ALSA
    int (*pollCount_)(void*, short) = nullptr;
    int (*pollDesc_)(void*, pollfd*, unsigned, short) = nullptr;
#endif
};

} // namespace alsa

#endif
