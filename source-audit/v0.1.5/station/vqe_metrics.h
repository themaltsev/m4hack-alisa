/* Aggregate-only local diagnostic protocol, version 1. No PCM or pointers. */
#ifndef M4_VQE_METRICS_H
#define M4_VQE_METRICS_H
typedef __UINT32_TYPE__ m4_u32;
struct m4_vqe_metrics {
    m4_u32 revision, sequence, pid, start_sec, start_nsec, end_sec, end_nsec;
    m4_u32 calls, errors, invalid_blocks, samples, finite_samples, nonfinite_samples;
    m4_u32 datagrams, sent_samples, failed_samples, send_errors, eagain, enoent, other_errors;
    m4_u32 clipped, engine_changes, min_frames, max_frames, max_gap_us, gap_overflow;
    m4_u32 full_packets, partial_packets, reserved;
    double float_power, float_peak, pcm_power, pcm_peak;
};
#endif
