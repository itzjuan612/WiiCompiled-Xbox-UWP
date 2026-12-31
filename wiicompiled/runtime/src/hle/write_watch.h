#pragma once

#include <cstdint>

// write_watch.cpp: debugging aid, a hardware write watch on one guest word (MKW100_WATCH_WRITE).
namespace WriteWatch {
// Every Raceinfo::Update (race_oracle.cpp); does nothing without the variable.
void RaceFrame(uint32_t raceinfo);
// Watches writes to the 24 bytes from `guest` (8-byte aligned) on every thread from now on.
void ArmRange(uint32_t guest);
// Logs up to `depth` frames of the calling host thread's stack, named like the watch's hits.
void LogHostStack(int depth);
// Debugging (MKW100_HEAP_TRAP, race_heap.cpp): makes the host pages of `words` guest words from
// `guest` (and their uncached and physical aliases) read-only, or releases them. A write into a
// trapped word logs the host stack (writes by the heap's own code are only counted); every write
// to such a page then goes through, one instruction stepped at a time.
void TrapWords(uint32_t guest, uint32_t words, bool on);
// The guest object being processed (ScnMdl::G3dProc, race_heap.cpp), named in trap reports.
void SetContext(uint32_t guest);
} // namespace WriteWatch
