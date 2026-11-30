#pragma once

namespace vmec {

// Finds VoiceMeeter's mic resyncs: runs of whole blocks of exact zeros in every mic channel, with
// signal on both sides. VoiceMeeter inserts them block-aligned between two blocks of signal, so
// the block before the run must end, and the block after it must start, with at most
// kMaxEdgeZeros exact zeros (a quiet 16-bit mic hits an exact zero now and then). A run outside
// [min_blocks, max_blocks], or one at the start of the stream, is not a resync: a muted or
// disconnected mic, an engine restart or a gated source.
//
// Real-time safe: no allocation, lock or wait.
class ResyncDetector {
 public:
  static constexpr int kMaxEdgeZeros = 4;

  enum class Event {
    kNone,
    kRunStarted,   // this block starts a run that may turn out to be a resync
    kResync,       // the run that just ended is a resync of run_blocks() blocks
    kRunRejected,  // the run that kRunStarted announced is not a resync
  };

  ResyncDetector(int min_blocks, int max_blocks) : min_blocks_(min_blocks), max_blocks_(max_blocks) {}

  // One block of `samples` samples in each of `num_channels` planes per call.
  Event process(const float* const* channels, int num_channels, int samples);

  // The length in blocks of the run that just ended, for kResync and kRunRejected.
  int run_blocks() const { return ended_run_blocks_; }

 private:
  const int min_blocks_;
  const int max_blocks_;
  int run_blocks_ = 0;        // zero blocks so far in the current run
  bool candidate_ = false;    // the current run may still be a resync
  int trailing_zeros_ = -1;   // of the last block with signal; -1 before the first one
  int ended_run_blocks_ = 0;
};

}  // namespace vmec
