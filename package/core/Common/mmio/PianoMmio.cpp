/* PianoMmio.cpp — mapping state machine for the L0 MMIO window.
 *
 * No IOKit, no heap, no static constructors: the only file-scope objects are two
 * zero-initialised function pointers (mapper / unmapper), so a platform backend can install
 * them before any IOKit class exists.  The mapper callback is the entire backend seam: on
 * the host the tests use pianoMmioBindHostWindow(); in a kernel a Board/Qcom component
 * installs an IOMemoryDescriptor-backed mapper once.
 */
#include "types.h"
#include "PianoMmio.h"

namespace {

PianoMmioMapperFn   gMapper;
PianoMmioUnmapperFn gUnmapper;

/* How long a second caller waits for the thread that won the MAPPING CAS.  A real map is a
 * descriptor allocation plus a page-table walk -- microseconds.  The bound makes a wedged
 * mapper degrade to "FALSE, try again later" instead of spinning a probe thread forever. */
constexpr UINT32 kMapSpins = 0x100000u;

} /* namespace */

extern "C" VOID pianoMmioSetMapper(PianoMmioMapperFn mapper)
{
    __atomic_store_n(&gMapper, mapper, __ATOMIC_RELEASE);
}

extern "C" VOID pianoMmioSetUnmapper(PianoMmioUnmapperFn unmapper)
{
    __atomic_store_n(&gUnmapper, unmapper, __ATOMIC_RELEASE);
}

extern "C" BOOL pianoMmioMapOnce(PianoMmioWindow *win, UINT64 phys, UINT32 bytes, UINT32 cacheMode)
{
    UINT32 expected;
    UINT32 spins;
    UINT32 state;

    if (win == nullptr || bytes == 0u) {
        return FALSE;
    }

    for (spins = 0u;; ++spins) {
        state = __atomic_load_n(&win->state, __ATOMIC_ACQUIRE);

        if (state == PIANO_MMIO_STATE_READY) {
            /* Already mapped.  Same range is the idempotent success path; a different range
             * is refused: a window is one range for its lifetime, and silently remapping
             * would free the VA every existing user holds. */
            if (win->phys == phys && win->bytes == bytes) {
                return TRUE;
            }
            return FALSE;
        }

        if (state == PIANO_MMIO_STATE_MAPPING) {
            if (spins >= kMapSpins) {
                return FALSE;
            }
            pianoMmioSpinHint();
            continue;
        }

        expected = PIANO_MMIO_STATE_UNMAPPED;
        if (__atomic_compare_exchange_n(&win->state, &expected, PIANO_MMIO_STATE_MAPPING, FALSE,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) == FALSE) {
            continue;
        }

        /* We won the mapping race.  Clear the outputs first so a mapper that fails halfway
         * cannot leave a mixture of its own pointers behind for the next attempt. */
        win->va = nullptr;
        win->map = nullptr;
        win->desc = nullptr;

        PianoMmioMapperFn mapper = __atomic_load_n(&gMapper, __ATOMIC_ACQUIRE);
        if (mapper == nullptr ||
            mapper(win, phys, bytes, cacheMode) == FALSE || win->va == nullptr) {
            win->va = nullptr;
            win->map = nullptr;
            win->desc = nullptr;
            __atomic_store_n(&win->state, PIANO_MMIO_STATE_UNMAPPED, __ATOMIC_RELEASE);
            return FALSE;
        }

        /* Publish geometry before READY: a reader that observes READY must also observe the
         * fields it is about to use (the release store orders them). */
        win->phys = phys;
        win->bytes = bytes;
        win->flags = cacheMode;
        __atomic_store_n(&win->state, PIANO_MMIO_STATE_READY, __ATOMIC_RELEASE);
        return TRUE;
    }
}

extern "C" VOID pianoMmioUnmap(PianoMmioWindow *win)
{
    VOID *map;
    VOID *desc;
    UINT32 expected;
    PianoMmioUnmapperFn unmapper;

    if (win == nullptr) {
        return;
    }

    /* Transition first, then release: a racing pianoMmioMapOnce() sees UNMAPPED and creates
     * a fresh map rather than reusing the pointers this call is about to release. */
    expected = PIANO_MMIO_STATE_READY;
    if (__atomic_compare_exchange_n(&win->state, &expected, PIANO_MMIO_STATE_UNMAPPED, FALSE,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) == FALSE) {
        return;
    }

    map = win->map;
    desc = win->desc;

    win->va = nullptr;
    win->map = nullptr;
    win->desc = nullptr;
    win->phys = 0u;
    win->bytes = 0u;
    win->flags = PIANO_MMIO_CACHE_INHIBIT;

    unmapper = __atomic_load_n(&gUnmapper, __ATOMIC_ACQUIRE);
    if (unmapper != nullptr) {
        unmapper(desc, map);
    }
}

#if defined(PIANO_MMIO_HOST)
extern "C" BOOL pianoMmioBindHostWindow(PianoMmioWindow *win, UINT64 phys, VOID *buf, UINT32 bytes)
{
    UINT32 expected;

    if (win == nullptr || buf == nullptr || bytes == 0u) {
        return FALSE;
    }

    expected = PIANO_MMIO_STATE_UNMAPPED;
    if (__atomic_compare_exchange_n(&win->state, &expected, PIANO_MMIO_STATE_MAPPING, FALSE,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) == FALSE) {
        return FALSE;
    }

    win->phys = phys;
    win->bytes = bytes;
    win->flags = PIANO_MMIO_CACHE_INHIBIT;
    win->desc = nullptr;
    win->map = nullptr;
    win->va = reinterpret_cast<volatile UINT8 *>(buf);
    __atomic_store_n(&win->state, PIANO_MMIO_STATE_READY, __ATOMIC_RELEASE);
    return TRUE;
}
#endif /* PIANO_MMIO_HOST */
