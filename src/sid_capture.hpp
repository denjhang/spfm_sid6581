#pragma once
// Shared by the offline extractor and the real-time single-slot output.
#include "sid_lsfp.h"
#include "sidemu.h"
#include <sidplayfp/sidbuilder.h>
#include <residfp/residfp.h>
#include <cstdlib>
#include <new>

namespace {
/* libsidplayfp's scheduler counts PHI1/PHI2 half-cycles; getTime(PHI1) gives
 * the visible clock, which is the one the CPU and the SID run at. */
struct capture_t {
    sid_event_t *ev;
    size_t       n, cap;
    int          oom;
    /* Absolute cycle stamps are kept here and converted at the end, because
     * t=0 can only be decided once the init writes are recognisable. */
    double      *cyc;
};

class CaptureSid final : public libsidplayfp::sidemu
{
private:
    capture_t *m_cap;

    /* A real reSIDfp chip sits behind the capture. Tunes read $D41B/$D41C
     * (OSC3/ENV3 noise) and branch on the result; a recorder that answered 0
     * would make the 6502 take a different path and produce a different
     * register stream from the reference player. Only the digital state is
     * advanced here, so clockSilent() is enough. */
    reSIDfp::residfp m_chip;
    SidConfig::sid_model_t m_model = SidConfig::MOS6581;
    bool m_digiboost = false;

    void apply_model()
    {
        if (m_model == SidConfig::MOS8580) {
            m_chip.setChipModel(reSIDfp::CSG8580);
            m_chip.input(m_digiboost ? -32768 : 0);
        } else {
            m_chip.setChipModel(reSIDfp::MOS6581);
            m_chip.input(0);
        }
    }

    void advance()
    {
        const libsidplayfp::event_clock_t now =
            eventScheduler->getTime(libsidplayfp::EVENT_CLOCK_PHI1);
        const libsidplayfp::event_clock_t cycles = now - m_accessClk;
        if (cycles > 0) m_chip.clockSilent((unsigned)cycles);
        m_accessClk += cycles;
    }

    void push(uint_least8_t reg, uint8_t value)
    {
        if (m_cap->oom) return;
        if (m_cap->n == m_cap->cap) {
            size_t want = m_cap->cap ? m_cap->cap * 2 : 4096;
            sid_event_t *ne = (sid_event_t *)realloc(m_cap->ev, want * sizeof *ne);
            if (!ne) { m_cap->oom = 1; return; }
            m_cap->ev = ne;
            double *nc = (double *)realloc(m_cap->cyc, want * sizeof *nc);
            if (!nc) { m_cap->oom = 1; return; }
            m_cap->cyc = nc;
            m_cap->cap = want;
        }
        m_cap->cyc[m_cap->n]     = (double)m_accessClk;
        m_cap->ev[m_cap->n].t_ms = 0.0;
        m_cap->ev[m_cap->n].reg  = (uint8_t)(reg & 0x1f);
        m_cap->ev[m_cap->n].val  = value;
        m_cap->n++;
    }

public:
    CaptureSid(sidbuilder *builder, capture_t *cap)
        : libsidplayfp::sidemu(builder), m_cap(cap) {}

    uint8_t read(uint_least8_t addr) override
    {
        advance();
        return m_chip.read(addr);
    }

    void write(uint_least8_t addr, uint8_t data) override
    {
        advance();
        push(addr, data);
        m_chip.write(addr, data);
    }

    void reset(uint8_t volume) override
    {
        apply_model();
        m_chip.reset();
        m_chip.write(0x18, volume);
    }

    void clock() override { advance(); }

    void model(SidConfig::sid_model_t model, bool digiboost) override
    {
        /* libsidplayfp calls model() after lock() and before the clock starts.
         * Remember the choice and apply it now; reset() re-applies it. */
        m_model = model;
        m_digiboost = digiboost;
        apply_model();
    }

    void sampling(float, float, SidConfig::sampling_method_t) override {}
};

class CaptureBuilder final : public sidbuilder
{
private:
    capture_t *m_cap;

protected:
    libsidplayfp::sidemu *create() override
    {
        return new (std::nothrow) CaptureSid(this, m_cap);
    }

    const char *getCredits() const override { return "capture (no audio)"; }

public:
    CaptureBuilder(capture_t *cap) : sidbuilder("capture"), m_cap(cap) {}
};

}
